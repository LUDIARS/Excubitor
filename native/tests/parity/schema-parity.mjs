#!/usr/bin/env node
// Stage 5a-1 parity: the tables C++ creates (db/excubitor_schema, `ex-native debug schema`) must be
// exactly the ones the Node backend creates (applyMigrations and the colab journal).
//
//   node native/tests/parity/schema-parity.mjs [--native <ex-native>]
//
// Each side builds two databases: an empty one, and one where the other side ran first (an existing
// database must take the other's schema unchanged). sqlite_master (type, name, tbl_name, sql) and
// every table's columns are compared, and the launch_profile row.
import { execFileSync } from 'node:child_process';
import { mkdtempSync, rmSync } from 'node:fs';
import { createRequire } from 'node:module';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { parseArgs } from 'node:util';
import { isDeepStrictEqual } from 'node:util';

const here = dirname(fileURLToPath(import.meta.url));
const repo = resolve(here, '..', '..', '..');
const require = createRequire(join(repo, 'package.json'));
const Database = require('better-sqlite3');

const { values } = parseArgs({
  options: {
    native: { type: 'string', default: join(repo, 'build-native', 'Release', process.platform === 'win32' ? 'ex-native.exe' : 'ex-native') },
  },
});
const exe = resolve(values.native);
const tsx = join(repo, 'node_modules', 'tsx', 'dist', 'cli.mjs');

function run(command, args) {
  execFileSync(command, args, { cwd: repo, stdio: ['ignore', 'pipe', 'inherit'], windowsHide: true });
}
const node = (file) => run(process.execPath, [tsx, join(here, 'schema-dump.ts'), file]);
const native = (file) => run(exe, ['debug', 'schema', file]);

function describe(file) {
  const db = new Database(file, { readonly: true });
  const master = db.prepare("SELECT type, name, tbl_name, sql FROM sqlite_master WHERE name NOT LIKE 'sqlite_%' ORDER BY type, name").all();
  const columns = {};
  for (const { name } of master.filter((row) => row.type === 'table')) {
    columns[name] = db.prepare(`PRAGMA table_info(${name})`).all();
  }
  const launchProfile = db.prepare('SELECT id, configured, auto_launch, selection FROM launch_profile').all();
  db.close();
  return { master, columns, launchProfile };
}

const dir = mkdtempSync(join(tmpdir(), 'excubitor-schema-parity-'));
let failures = 0;
try {
  const cases = [
    ['empty', (f) => node(f), (f) => native(f)],
    ['other side first', (f) => { native(f); node(f); }, (f) => { node(f); native(f); }],
  ];
  for (const [label, buildNode, buildNative] of cases) {
    const nodeFile = join(dir, `${label.replace(/ /g, '-')}-node.sqlite`);
    const nativeFile = join(dir, `${label.replace(/ /g, '-')}-native.sqlite`);
    buildNode(nodeFile);
    buildNative(nativeFile);
    const expected = describe(nodeFile);
    const actual = describe(nativeFile);
    if (isDeepStrictEqual(expected, actual)) {
      console.log(`ok   ${label}: ${expected.master.length} objects`);
      continue;
    }
    failures += 1;
    console.log(`FAIL ${label}`);
    const byName = (rows) => new Map(rows.map((row) => [`${row.type}:${row.name}`, row]));
    const e = byName(expected.master);
    const a = byName(actual.master);
    for (const key of new Set([...e.keys(), ...a.keys()])) {
      if (!isDeepStrictEqual(e.get(key), a.get(key))) console.log(`  ${key}\n    node:   ${e.get(key)?.sql}\n    native: ${a.get(key)?.sql}`);
    }
    for (const table of Object.keys(expected.columns)) {
      if (!isDeepStrictEqual(expected.columns[table], actual.columns[table])) console.log(`  columns of ${table} differ`);
    }
  }
} finally {
  rmSync(dir, { recursive: true, force: true });
}
process.exitCode = failures === 0 ? 0 : 1;
