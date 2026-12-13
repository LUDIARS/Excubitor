#!/usr/bin/env node
// Stage-2 parity: the C++ port must read this machine's catalog, config.enc and Vault exactly as
// the Node version does (spec/plan/native-migration.md, stage 2).
//
//   node native/tests/parity/common-parity.mjs [--native <ex-native>] [--cwd <Excubitor checkout>] [--skip-env]
//
// It compares, key order included:
//   yaml     js-yaml load() of every discovered excubitor.catalog.yaml and excubitor.config.yaml
//            with `ex-native debug yaml <file>`
//   catalog  scripts/native/dump.ts catalog with `ex-native dump catalog`
//   env      scripts/native/dump.ts env with `ex-native dump env` (names and value sha256 only)
// Both sides only read. The env dump refuses to run where a key would have to be created or the
// Vault comes from a source peer, and then both sides must say so.
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { createRequire } from 'node:module';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { parseArgs } from 'node:util';

const here = dirname(fileURLToPath(import.meta.url));
const repo = resolve(here, '..', '..', '..');
const require = createRequire(join(repo, 'package.json'));
const { load } = require('js-yaml');

const { values } = parseArgs({
  options: {
    native: { type: 'string', default: join(repo, 'build-native', 'Release', process.platform === 'win32' ? 'ex-native.exe' : 'ex-native') },
    cwd: { type: 'string', default: process.cwd() },
    'skip-env': { type: 'boolean', default: false },
  },
});
const cwd = resolve(values.cwd);
const exe = resolve(values.native);
const tsx = join(repo, 'node_modules', 'tsx', 'dist', 'cli.mjs');

function run(command, args) {
  return execFileSync(command, args, { cwd, encoding: 'utf8', maxBuffer: 256 << 20, stdio: ['ignore', 'pipe', 'pipe'], windowsHide: true });
}

/** The first place two JSON values differ (key order counts), or null. */
function firstDifference(a, b, path = '$') {
  if (typeof a !== typeof b || Array.isArray(a) !== Array.isArray(b) || (a === null) !== (b === null)) {
    return `${path}: ${JSON.stringify(a)?.slice(0, 200)} != ${JSON.stringify(b)?.slice(0, 200)}`;
  }
  if (Array.isArray(a)) {
    if (a.length !== b.length) return `${path}: length ${a.length} != ${b.length}`;
    for (let i = 0; i < a.length; i += 1) {
      const diff = firstDifference(a[i], b[i], `${path}[${i}]`);
      if (diff) return diff;
    }
    return null;
  }
  if (a !== null && typeof a === 'object') {
    const ka = Object.keys(a);
    const kb = Object.keys(b);
    if (ka.join('\0') !== kb.join('\0')) return `${path}: keys ${JSON.stringify(ka).slice(0, 300)} != ${JSON.stringify(kb).slice(0, 300)}`;
    for (const key of ka) {
      const diff = firstDifference(a[key], b[key], `${path}.${key}`);
      if (diff) return diff;
    }
    return null;
  }
  return Object.is(a, b) ? null : `${path}: ${JSON.stringify(a)} != ${JSON.stringify(b)}`;
}

let failures = 0;
function check(label, expected, actual) {
  const diff = firstDifference(expected, actual);
  if (diff) {
    failures += 1;
    console.log(`FAIL ${label}\n  ${diff}`);
  } else {
    console.log(`ok   ${label}`);
  }
}

const out = mkdtempSync(join(tmpdir(), 'ex-native-parity-'));
try {
  const kinds = values['skip-env'] ? ['catalog'] : ['catalog', 'env'];
  run(process.execPath, [tsx, join(repo, 'scripts', 'native', 'dump.ts'), ...kinds, '--out', out]);
  const nodeCatalog = JSON.parse(readFileSync(join(out, 'catalog.json'), 'utf8'));

  for (const file of [...nodeCatalog.fragment_files, join(cwd, 'excubitor.config.yaml')]) {
    const expected = JSON.parse(JSON.stringify(load(readFileSync(file, 'utf8')) ?? null));
    const text = run(exe, ['debug', 'yaml', file]).trim();
    check(`yaml ${file}`, expected, text === 'undefined' ? null : JSON.parse(text));
  }

  check('catalog', nodeCatalog, JSON.parse(run(exe, ['dump', 'catalog'])));

  if (!values['skip-env']) {
    const nodeEnv = JSON.parse(readFileSync(join(out, 'env.json'), 'utf8'));
    const nativeEnv = JSON.parse(run(exe, ['dump', 'env']));
    if (nodeEnv.skipped || nativeEnv.skipped) {
      check('env (skipped)', nodeEnv, nativeEnv);
    } else {
      const codes = new Set([...Object.keys(nodeEnv.services), ...Object.keys(nativeEnv.services)]);
      for (const code of codes) check(`env ${code}`, nodeEnv.services[code], nativeEnv.services[code]);
      check('env (service order)', Object.keys(nodeEnv.services), Object.keys(nativeEnv.services));
    }
  }
} finally {
  rmSync(out, { recursive: true, force: true });
}

console.log(failures === 0 ? 'parity: all equal' : `parity: ${failures} difference(s)`);
process.exit(failures === 0 ? 0 : 1);
