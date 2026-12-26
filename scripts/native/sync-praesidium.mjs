#!/usr/bin/env node
// Regenerates praesidium.json (Revisor's native analysis settings) for every tracked C++ unit
// under native/, so it never drifts from the tree. Revisor's security preflight compiles each
// unit with clang --analyze using these includes, defines and host header packages.
//
//   node scripts/native/sync-praesidium.mjs [--check]
//
// The packages are pinned to the versions native/ builds with: Lapilli = the lib/lapilli
// submodule commit, nlohmann_json = what that Lapilli pins, Lorica, Portus, Celeritas, SQLite and
// yaml-cpp = the FetchContent pins. Lapilli (lp-<commit>) and Lorica (lr-<commit>) are Structor header
// packages (structor headers fetch --project Lp|Lr --rev <commit>; Lapilli with --include
// native/include), and so is Portus (pt-<commit>);
// the others are names in the review host's praesidium.host.json (outside the repository).
// Bumping one of them needs a new package on the host and a new name here.
// --check exits 1 when praesidium.json differs from what would be written.
import { execFileSync } from 'node:child_process';
import { existsSync, readFileSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';

const ROOT = resolve(import.meta.dirname, '../..');
const OUTPUT = join(ROOT, 'praesidium.json');
const check = process.argv.includes('--check');

const CORE_PACKAGES = ['lp-ddb3a35b0099', 'lr-bf6e494bb709', 'excubitor-json-3-11-3'];
const CORE_DEPENDENT_PACKAGES = [...CORE_PACKAGES, 'excubitor-openssl', 'excubitor-yaml-cpp-0-8-0'];
// A unit outside excubitor_native_core that includes OpenSSL, itself or through Boost.Asio's TLS headers.
const OPENSSL_PACKAGES = [...CORE_PACKAGES, 'excubitor-openssl'];
const EX_NATIVE_PACKAGES = [...CORE_DEPENDENT_PACKAGES, 'excubitor-sqlite-3-47-2'];
// Boost 1.87.0 headers (what Lapilli::net fetches, pinned by SHA-256) for the units that include
// Boost, themselves or through a header of ours (the stage-4 HTTP front). The host already carries this exact version under
// Odeum's name, so Excubitor reuses it instead of adding a second copy.
const BOOST_PACKAGE = 'odeum-boost-1-87-0';
// What a unit needs because it, or a header of ours that it includes, includes <portus/...> or
// <celeritas/...>. Celeritas' own headers include Portus'.
const PORTUS_PACKAGE = 'pt-032c778e004f';
const CELERITAS_PACKAGE = 'celeritas-e59ac62f2c16';
// libssh2 at the commit that ExcubitorNativeDependencies.cmake pins (the terminal page).
const LIBSSH2_PACKAGE = 'excubitor-libssh2-42e3e67ecf64';
const BOOST_DEFINES = ['BOOST_ERROR_CODE_HEADER_ONLY', 'BOOST_ASIO_NO_DEPRECATED'];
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

const INCLUDE_ROOTS = ['native/src', 'native/tests'];
/** The <...> headers a file reaches through the headers of this repository. */
const reached = new Map();
function headersOf(file) {
  const known = reached.get(file);
  if (known) return known;
  const out = new Set();
  // Before the walk: headers that include each other end here.
  reached.set(file, out);
  for (const [, system, own] of readFileSync(join(ROOT, file), 'utf8').matchAll(/^\s*#include\s*(?:<([^>]+)>|"([^"]+)")/gm)) {
    if (system) out.add(system);
    const at = own && INCLUDE_ROOTS.map((root) => `${root}/${own}`).find((path) => existsSync(join(ROOT, path)));
    if (at) for (const header of headersOf(at)) out.add(header);
  }
  return out;
}

const native = tracked.map((file) => {
  const exNative = file === 'native/src/tools/ex_native_main.cpp';
  const coreTest = coreTests.has(file);
  const core = exNative || coreTest || coreSources.has(file);
  // Units that include SQLite's header (ex-native and the db/ wrapper) also need the SQLite package.
  const source = readFileSync(join(ROOT, file), 'utf8');
  const sqlite = exNative || /#include\s*<sqlite3\.h>/.test(source);
  const headers = [...headersOf(file)];
  const boost = headers.some((header) => header.startsWith('boost/'));
  const openssl = core || headers.some((header) => header.startsWith('openssl/') || header.startsWith('boost/asio/ssl'));
  const defines = openssl ? [...DEFINES, 'OPENSSL_SUPPRESS_DEPRECATED'] : DEFINES;
  const celeritas = headers.some((header) => header.startsWith('celeritas/'));
  const portus = celeritas || headers.some((header) => header.startsWith('portus/'));
  const ssh = headers.some((header) => header.startsWith('libssh2'));
  const services = [...(ssh ? [LIBSSH2_PACKAGE] : []), ...(portus ? [PORTUS_PACKAGE] : []), ...(celeritas ? [CELERITAS_PACKAGE] : [])];
  const packages = sqlite ? EX_NATIVE_PACKAGES : core ? CORE_DEPENDENT_PACKAGES : openssl ? OPENSSL_PACKAGES : CORE_PACKAGES;
  return {
    file,
    standard: 'c++23',
    includes: coreTest || /#include\s*"support\//.test(source) ? ['native/src', 'native/tests'] : ['native/src'],
    defines: boost ? [...defines, ...BOOST_DEFINES] : defines,
    packages: [...packages, ...(boost ? [BOOST_PACKAGE] : []), ...services],
  };
});
// The review compiles a changed header with the first unit of this list that sees it, so those units also need what our
// headers include: Boost.Regex (log/error_detector.hpp), Portus and Celeritas (native/src/chain, native/tests/support).
for (const root of INCLUDE_ROOTS) {
  const first = native.find((unit) => unit.includes.includes(root));
  first.defines = [...new Set([...first.defines, ...BOOST_DEFINES])];
  first.packages = [...new Set([...first.packages, BOOST_PACKAGE, PORTUS_PACKAGE, CELERITAS_PACKAGE])];
}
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
