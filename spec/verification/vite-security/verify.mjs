import assert from 'node:assert/strict';
import { contract } from '@ludiars/log-weaver'; /* augur-inject:import:771bc9a2 */
import augurContract_6cbd0fa5 from './verify.contract.mjs'; /* augur-inject:contract-predicate:39e31604 */

const logWeaver = 'lib/lapilli/packages/log-weaver';
const vite = `${logWeaver}/node_modules/vite`;
const vitest = `${logWeaver}/node_modules/vitest`;
const rolldown = 'node_modules/rolldown';
const postcss = 'node_modules/postcss';
const oxcTypes = 'node_modules/@oxc-project/types';
const packageFields = [
  'license', 'dependencies', 'optionalDependencies', 'peerDependencies',
  'peerDependenciesMeta', 'bin', 'engines', 'funding', 'cpu', 'os', 'libc',
];

/** @spec SPEC-EX-VITE-SECURITY-LOCK */
export function verifyViteLock(before, after, releases) {
  const targets = {
    [vite]: '8.3.7',
    [rolldown]: '1.2.18',
    [postcss]: '8.5.32',
    [oxcTypes]: '0.156.0',
  };
  assert.equal(before.packages[vite].version, '8.3.4');
  assert.equal(before.packages[logWeaver].devDependencies.vite, '^8.0.0');
  assert.equal(before.packages[vitest].dependencies.vite, '^6.0.0 || ^7.0.0 || ^8.0.0');
  assert.equal(before.packages[vitest].peerDependencies.vite, '^6.0.0 || ^7.0.0 || ^8.0.0');
  assert.equal(before.packages[`${vitest}/node_modules/@vitest/mocker`].peerDependencies.vite,
    '^6.0.0 || ^7.0.0 || ^8.0.0');
  assert.equal(releases[vite].dependencies.rolldown, '~1.2.18');
  assert.equal(releases[vite].dependencies.postcss, '^8.5.32');
  assert.equal(releases[rolldown].dependencies['@oxc-project/types'], '=0.156.0');

  for (const [name, version] of Object.entries(releases[rolldown].optionalDependencies)) {
    assert.match(name, /^@rolldown\/binding-[\w-]+$/);
    assert.equal(version, targets[rolldown]);
    targets[`node_modules/${name}`] = version;
  }
  assert.deepEqual(Object.keys(releases).sort(), Object.keys(targets).sort());

  const expected = structuredClone(before);
  for (const [path, version] of Object.entries(targets)) {
    const release = releases[path];
    const previous = before.packages[path];
    assert.equal(previous.version.split('.')[0], version.split('.')[0], path);
    assert.equal(release.version, version, path);
    assert.equal(release.name, path.split('node_modules/').at(-1), path);
    assert.equal(release.license, previous.license, path);
    for (const name of ['preinstall', 'install', 'postinstall', 'prepare']) {
      assert.equal(release.scripts?.[name], undefined, `${path} has an install hook`);
    }
    const archive = `${release.name.split('/').at(-1)}-${version}.tgz`;
    assert.equal(release.dist.tarball, `https://registry.npmjs.org/${release.name}/-/${archive}`);
    assert.match(release.dist.integrity, /^sha512-[A-Za-z0-9+/]{86}==$/);
    const entry = expected.packages[path];
    Object.assign(entry, { version, resolved: release.dist.tarball, integrity: release.dist.integrity });
    for (const field of packageFields) {
      if (release[field] === undefined) delete entry[field];
      else entry[field] = release[field];
    }
    // npm records funding URLs as objects and bin paths relative to the package root.
    if (typeof entry.funding === 'string') entry.funding = { url: entry.funding };
    if (entry.bin) {
      entry.bin = Object.fromEntries(Object.entries(entry.bin).map(([name, path]) => [
        name, path.replace(/^\.\//, ''),
      ]));
    }
  }

  assert.deepEqual(after, expected);
  return true;
}
// @ts-expect-error augur-inject
verifyViteLock = contract(verifyViteLock, { ...augurContract_6cbd0fa5, contractId: 'C-59', mode: 'enforce', sample: 1, where: 'spec/verification/vite-security/verify.mjs:15', rule: 'contract-wrap', id: '6cbd0fa5' }); /* augur-inject:contract-wrap:6cbd0fa5 */
