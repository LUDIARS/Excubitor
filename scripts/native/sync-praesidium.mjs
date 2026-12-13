#!/usr/bin/env node
// Regenerates praesidium.json (Revisor's native analysis settings) for every tracked C++ unit
// under native/, so it never drifts from the tree. Revisor's security preflight compiles each
// unit with clang --analyze using these includes, defines and host header packages.
//
//   node scripts/native/sync-praesidium.mjs [--check]
//
// The packages are names in the review host's praesidium.host.json (outside the repository),
// pinned to the versions native/ builds with: Lapilli = the lib/lapilli submodule commit, Lorica
// and nlohmann_json = what that Lapilli pins, SQLite and yaml-cpp = the FetchContent pins.
// Bumping one of them needs a new package on the host and a new name here.
// --check exits 1 when praesidium.json differs from what would be written.
import { execFileSync } from 'node:child_process';
import { readFileSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';

const ROOT = resolve(import.meta.dirname, '../..');
const OUTPUT = join(ROOT, 'praesidium.json');
const check = process.argv.includes('--check');

const CORE_PACKAGES = ['excubitor-lapilli-f4aa7d5', 'excubitor-lorica-cab4f12', 'excubitor-json-3-11-3'];
const CORE_DEPENDENT_PACKAGES = [...CORE_PACKAGES, 'excubitor-openssl', 'excubitor-yaml-cpp-0-8-0'];
const EX_NATIVE_PACKAGES = [...CORE_DEPENDENT_PACKAGES, 'excubitor-sqlite-3-47-2'];
// The definitions excubitor_configure_target() gives every target on MSVC.
const DEFINES = ['NOMINMAX', 'WIN32_LEAN_AND_MEAN', '_WIN32_WINNT=0x0A00', 'UNICODE', '_UNICODE'];

const tracked = execFileSync('git', ['ls-files', '--', 'native'], { cwd: ROOT, encoding: 'utf8' })
  .split('\n')
  .filter((file) => /\.(cpp|cc|cxx)$/.test(file))
  .sort();

// Units that see OpenSSL / yaml-cpp: ex-native, the sources of excubitor_native_core and the
// tests registered with excubitor_add_core_test() (which also include native/tests), all read
// from native/CMakeLists.txt so a new stage-2 file needs no edit here.
const cmake = readFileSync(join(ROOT, 'native/CMakeLists.txt'), 'utf8');
const coreBlock = /add_library\(excubitor_native_core STATIC([^)]*)\)/.exec(cmake);
if (!coreBlock) throw new Error('native/CMakeLists.txt: add_library(excubitor_native_core ...) not found');
const coreSources = new Set(coreBlock[1].split(/\s+/).filter(Boolean).map((source) => `native/${source}`));
const coreTests = new Set(
  [...cmake.matchAll(/^\s*excubitor_add_core_test\((\w+)\)/gm)].map((match) => `native/tests/${match[1]}_test.cpp`),
);

const native = tracked.map((file) => {
  const exNative = file === 'native/src/tools/ex_native_main.cpp';
  const coreTest = coreTests.has(file);
  const core = exNative || coreTest || coreSources.has(file);
  // Units that include SQLite's header (ex-native and the db/ wrapper) also need the SQLite package.
  const sqlite = exNative || /#include\s*<sqlite3\.h>/.test(readFileSync(join(ROOT, file), 'utf8'));
  return {
    file,
    standard: 'c++20',
    includes: coreTest ? ['native/src', 'native/tests'] : ['native/src'],
    defines: core ? [...DEFINES, 'OPENSSL_SUPPRESS_DEPRECATED'] : DEFINES,
    packages: sqlite ? EX_NATIVE_PACKAGES : core ? CORE_DEPENDENT_PACKAGES : CORE_PACKAGES,
  };
});
const text = `${JSON.stringify({ version: 1, native }, null, 2)}\n`;

if (check) {
  let current = '';
  try {
    current = readFileSync(OUTPUT, 'utf8').replace(/\r\n/g, '\n');
  } catch {
    // missing counts as different
  }
  if (current !== text) {
    process.stderr.write('praesidium.json is out of date: run node scripts/native/sync-praesidium.mjs\n');
    process.exit(1);
  }
} else {
  writeFileSync(OUTPUT, text, 'utf8');
  process.stdout.write(`wrote ${OUTPUT} (${native.length} units)\n`);
}
