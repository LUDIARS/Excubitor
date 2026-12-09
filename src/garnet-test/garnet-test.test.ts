import { join } from 'node:path';
import { describe, expect, it } from 'vitest';
import { hashesJson, parseHashes, passwordHash, renderAcl } from '../garnet-app/acl.js';
import { garnetAppPaths } from '../garnet-app/paths.js';
import { APP_INSTANCE } from '../garnet-app/server.js';
import { USER_PERMISSIONS } from '../garnet-app/users.js';
import { GARNET_TEST_CODE, garnetTestPaths, portFromEnv } from './paths.js';
import { TEST_HASHES_ENTRY, TEST_INSTANCE, TEST_KVS_USER } from './users.js';

describe('garnet-test paths', () => {
  it('runs the binaries installed for garnet-app with its own working folder', () => {
    const env = { LOCALAPPDATA: join('C:', 'L'), EXCUBITOR_GARNET_APP_ROOT: join('C:', 'app') };
    const app = garnetAppPaths(env);
    const test = garnetTestPaths(env);
    expect(test.executable).toBe(app.executable);
    expect(test.runtimeDir).toBe(app.runtimeDir);
    expect(test.workDir).toBe(join('C:', 'L', 'LUDIARS', 'garnet-test', 'work'));
    expect(test.workDir).not.toBe(app.workDir);
    expect(garnetTestPaths({ ...env, EXCUBITOR_GARNET_TEST_ROOT: join('C:', 't') }).workDir).toBe(join('C:', 't', 'work'));
  });

  it('reads the port only from the env Excubitor sets from the catalog', () => {
    expect(portFromEnv({ GARNET_TEST_PORT: '6382' })).toBe(6382);
    expect(() => portFromEnv({ GARNET_APP_PORT: '6381' })).toThrow(new RegExp(GARNET_TEST_CODE));
  });
});

describe('garnet-test instance', () => {
  it('differs from garnet-app in launcher name, hashes entry and users', () => {
    expect(TEST_INSTANCE.name).toBe('garnet-test');
    expect(TEST_INSTANCE.name).not.toBe(APP_INSTANCE.name);
    expect(TEST_INSTANCE.hashesEntry).toBe(TEST_HASHES_ENTRY);
    expect(TEST_INSTANCE.hashesEntry).not.toBe(APP_INSTANCE.hashesEntry);
    expect(TEST_INSTANCE.users.map((user) => user.name)).toEqual(['ludiars_test']);
  });

  it('renders an ACL with the test user by hash only and refuses the app users', () => {
    const json = hashesJson({ ludiars_test: 'a-test-password-0123456789' }, TEST_INSTANCE.users);
    const acl = renderAcl(parseHashes(json, TEST_INSTANCE.users), TEST_INSTANCE.users);
    expect(acl).toBe(`user default off\nuser ludiars_test on #${passwordHash('a-test-password-0123456789')} ${USER_PERMISSIONS}\n`);
    expect(acl).not.toContain('a-test-password');
    expect(() => parseHashes(json)).toThrow(/exactly/);
    expect(TEST_KVS_USER.boundTo).toEqual([]);
  });
});
