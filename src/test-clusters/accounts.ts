import { TEST_KVS_USER, TEST_HASHES_ENTRY } from '../garnet-test/users.js';
import { GARNET_TEST_CODE } from '../garnet-test/paths.js';
import { PG_TEST_CODE } from '../pg-test/paths.js';
import { MAINTENANCE_DATABASE, PASSWORD_ENTRY, TEST_ROLE, URL_ENTRY, VERIFIER_ENTRY } from '../pg-test/role.js';

/**
 * Services that get TEST_DATABASE_URL / TEST_KVS_URL (D11 (a): Vault secrets, handed
 * only to tests that Excubitor or Revisor start). Revisor's worker passes them on to the
 * registered tests marked as needing a DB, and to nothing else.
 */
export const TEST_URL_SERVICES: readonly string[] = Object.freeze(['revisor']);

/** Shared (non-secret) Vault entry listing the test accounts and entry names; no passwords. */
export const ACCOUNT_LIST_ENTRY = 'TEST_CLUSTERS_ACCOUNTS';

export const PG_TEST_ACCOUNT = Object.freeze({
  cluster: PG_TEST_CODE,
  account: TEST_ROLE,
  database: MAINTENANCE_DATABASE,
  passwordEntry: PASSWORD_ENTRY,
  serverEntry: VERIFIER_ENTRY,
  urlEntry: URL_ENTRY,
  rights: 'LOGIN CREATEDB; not superuser, no CREATEROLE / REPLICATION / BYPASSRLS, no server file or program roles',
});

export const GARNET_TEST_ACCOUNT = Object.freeze({
  cluster: GARNET_TEST_CODE,
  account: TEST_KVS_USER.name,
  passwordEntry: TEST_KVS_USER.passwordEntry,
  serverEntry: TEST_HASHES_ENTRY,
  urlEntry: TEST_KVS_USER.urlEntry,
  rights: '+@all -@admin -@dangerous; keys under test:<run>:',
});

export const CLUSTER_CODES = [PG_TEST_CODE, GARNET_TEST_CODE] as const;
export type ClusterCode = (typeof CLUSTER_CODES)[number];

export function accountListJson(): string {
  return JSON.stringify([PG_TEST_ACCOUNT, GARNET_TEST_ACCOUNT].map((item) => ({
    cluster: item.cluster,
    account: item.account,
    rights: item.rights,
    password_entry: item.passwordEntry,
    server_entry: item.serverEntry,
    url_entry: item.urlEntry,
    bound_to: { [item.serverEntry]: [item.cluster], [item.urlEntry]: TEST_URL_SERVICES },
  })));
}
