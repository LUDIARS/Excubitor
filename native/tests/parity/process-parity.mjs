#!/usr/bin/env node
/**
 * Stage-3b parity on a real machine: the TCP listeners and process creation times that the C++
 * port reads (`ex-native debug listeners|identity`) against what the Node version reads
 * (process-dump.ts: listListeners / readProcessIdentity). Reads only.
 *
 *   node native/tests/parity/process-parity.mjs --native build-native/Release/ex-native.exe
 *
 * Listeners come and go between two listings, so the C++ listing is taken between two Node
 * listings and must equal one of them. Creation times, names and command lines are compared
 * for every listening pid.
 */
import { execFileSync } from 'node:child_process';
import { resolve } from 'node:path';
import { parseArgs } from 'node:util';

const { values } = parseArgs({ options: { native: { type: 'string' }, attempts: { type: 'string', default: '3' } } });
if (!values.native) {
  process.stderr.write('usage: process-parity.mjs --native <ex-native>\n');
  process.exit(2);
}
const native = resolve(values.native);
const tsx = resolve('node_modules/tsx/dist/cli.mjs');
const dumpScript = resolve('native/tests/parity/process-dump.ts');

const json = (file, args) => JSON.parse(execFileSync(file, args, { encoding: 'utf8', windowsHide: true, maxBuffer: 64 << 20 }));
const nodeDump = (...args) => json(process.execPath, [tsx, dumpScript, ...args]);
const nativeDump = (...args) => json(native, ['debug', ...args]);
const same = (a, b) => JSON.stringify(a) === JSON.stringify(b);

// Windows: both read the same FILETIME (Get-Process / GetProcessTimes), so the milliseconds match.
// POSIX: Node reads `ps -o lstart=` (whole seconds), C++ the kernel's start time (finer), so the
// C++ value is compared truncated to the second. Identity checks allow 5 s either way.
const sameStart = (node, cpp) =>
  node === cpp
  || (process.platform !== 'win32' && typeof node === 'number' && typeof cpp === 'number'
    && Math.floor(cpp / 1000) * 1000 === node);

let failures = 0;

function compareListeners() {
  for (let attempt = 1; attempt <= Number(values.attempts); attempt += 1) {
    const before = nodeDump('listeners');
    const cpp = nativeDump('listeners');
    const after = nodeDump('listeners');
    if (same(cpp, before) || same(cpp, after)) {
      process.stdout.write(`ok   listeners (${cpp.length} ports)\n`);
      return cpp;
    }
    if (attempt === Number(values.attempts)) {
      failures += 1;
      process.stdout.write('FAIL listeners\n');
      process.stdout.write(`  node:   ${JSON.stringify(after)}\n  native: ${JSON.stringify(cpp)}\n`);
      return cpp;
    }
  }
  return [];
}

function compareIdentities(listeners) {
  const pids = [...new Set(listeners.flatMap((listener) => listener.pids))].map(String);
  pids.push(String(process.pid), '2147483632');
  const node = nodeDump('identity', ...pids);
  const cpp = nativeDump('identity', ...pids);
  let ok = 0;
  for (const pid of pids) {
    if (sameStart(node[pid], cpp[pid])) {
      ok += 1;
      continue;
    }
    failures += 1;
    process.stdout.write(`FAIL identity ${pid}: node=${node[pid]} native=${cpp[pid]}\n`);
  }
  process.stdout.write(`ok   identity ${ok}/${pids.length} pids\n`);
}

function compareDescriptions(listeners) {
  const pids = [...new Set(listeners.flatMap((listener) => listener.pids))].map(String);
  pids.push(String(process.pid), '2147483632');
  const node = nodeDump('describe', ...pids);
  const cpp = nativeDump('describe', ...pids);
  let ok = 0;
  for (const pid of pids) {
    if (same(node[pid], cpp[pid])) {
      ok += 1;
      continue;
    }
    failures += 1;
    process.stdout.write(`FAIL describe ${pid}: node=${JSON.stringify(node[pid])} native=${JSON.stringify(cpp[pid])}\n`);
  }
  process.stdout.write(`ok   describe ${ok}/${pids.length} pids\n`);
}

const listeners = compareListeners();
compareIdentities(listeners);
compareDescriptions(listeners);
process.stdout.write(failures === 0 ? 'all equal\n' : `${failures} difference(s)\n`);
process.exit(failures === 0 ? 0 : 1);
