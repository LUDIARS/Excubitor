import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { readFileSync } from 'node:fs';
import test from 'node:test';
import { verifyViteLock } from './verify.mjs';

const root = new URL('../../../', import.meta.url);
const logWeaver = 'lib/lapilli/packages/log-weaver';
const vite = `${logWeaver}/node_modules/vite`;
const before = JSON.parse(execFileSync('git', ['show', '7430bc5a9e08e2d002f6d4fb3b977a9e33b85da6:package-lock.json'], {
  cwd: root, encoding: 'utf8', windowsHide: true,
}));
const after = JSON.parse(readFileSync(new URL('package-lock.json', root), 'utf8'));

async function readRelease(name, version) {
  const response = await fetch(`https://registry.npmjs.org/${name}/${version}`, {
    redirect: 'error', signal: AbortSignal.timeout(10_000),
  });
  assert.equal(response.status, 200, `${name}@${version}`);
  return response.json();
}

let releases;
test.before(async () => {
  const rolldown = await readRelease('rolldown', '1.2.18');
  const bindings = await Promise.all(Object.entries(rolldown.optionalDependencies).map(async ([name, version]) => [
    `node_modules/${name}`, await readRelease(name, version),
  ]));
  releases = {
    [vite]: await readRelease('vite', '8.3.7'),
    'node_modules/rolldown': rolldown,
    'node_modules/postcss': await readRelease('postcss', '8.5.32'),
    'node_modules/@oxc-project/types': await readRelease('@oxc-project/types', '0.156.0'),
    ...Object.fromEntries(bindings),
  };
});

test('accepts the patched lockfile with registry metadata', () => {
  assert.equal(verifyViteLock(before, after, releases), true);
});

const invalidChanges = {
  'an old Vite release': (lock) => { lock.packages[vite] = before.packages[vite]; },
  'an altered integrity': (lock) => { lock.packages['node_modules/rolldown'].integrity = 'sha512-invalid'; },
  'a changed parent range': (lock) => { lock.packages[logWeaver].devDependencies.vite = '^9.0.0'; },
  'a change to Vite 5': (lock) => { lock.packages['node_modules/vite'].version = '5.4.20'; },
};

for (const [description, mutate] of Object.entries(invalidChanges)) {
  test(`rejects ${description}`, () => {
    const invalid = structuredClone(after);
    mutate(invalid);
    assert.throws(() => verifyViteLock(before, invalid, releases));
  });
}
