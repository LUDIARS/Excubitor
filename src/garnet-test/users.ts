import type { GarnetInstance } from '../garnet-app/server.js';
import type { KvsUserDef } from '../garnet-app/users.js';

/**
 * The one user of the test KVS. Same command permissions as the app users (no admin,
 * no dangerous commands). Garnet's ACL has no key patterns, so each test keeps to the
 * key prefix the shared test tool gives it and removes its keys afterwards.
 */
export const TEST_KVS_USER: KvsUserDef = Object.freeze({
  name: 'ludiars_test',
  purpose: 'tests started by Excubitor / Revisor; keys under test:<run>:',
  passwordEntry: 'GARNET_TEST_PASSWORD',
  urlEntry: 'TEST_KVS_URL',
  boundTo: [],
});

/** Vault secret bound to garnet-test: the test user's SHA-256 password hash as JSON. */
export const TEST_HASHES_ENTRY = 'GARNET_TEST_ACL_HASHES';

export const TEST_INSTANCE: GarnetInstance = Object.freeze({
  name: 'garnet-test',
  hashesEntry: TEST_HASHES_ENTRY,
  users: Object.freeze([TEST_KVS_USER]),
});
