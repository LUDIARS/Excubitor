/**
 * The one login role of the test cluster. It may create databases and nothing else:
 * not a superuser, cannot create roles, no replication, no RLS bypass, and none of
 * the predefined roles that read server files or run server programs.
 */
export const TEST_ROLE = 'ludiars_test';

/** Database the role connects to for CREATE / DROP DATABASE. */
export const MAINTENANCE_DATABASE = 'postgres';

/** Vault secret with the role's password (Excubitor setup only). */
export const PASSWORD_ENTRY = 'PG_TEST_PASSWORD';

/**
 * Vault secret bound to pg-test: the role's SCRAM-SHA-256 verifier. pg-test never
 * holds the plain password; it sets the verifier as is.
 */
export const VERIFIER_ENTRY = 'PG_TEST_ROLE_VERIFIER';

/** Vault secret bound to the services that run DB tests (D11 (a)). */
export const URL_ENTRY = 'TEST_DATABASE_URL';

/** Predefined roles the test role must never be a member of. */
export const FORBIDDEN_MEMBERSHIPS: readonly string[] = Object.freeze([
  'pg_read_server_files', 'pg_write_server_files', 'pg_execute_server_program',
]);

const VERIFIER = /^SCRAM-SHA-256\$[0-9]{4,7}:[A-Za-z0-9+/]{22}==\$[A-Za-z0-9+/]{43}=:[A-Za-z0-9+/]{43}=$/;

/**
 * Checks the verifier handed to pg-test before it goes into SQL. Only the exact
 * SCRAM-SHA-256 shape passes, so a Vault value cannot carry SQL. Errors never quote it.
 */
export function assertVerifier(value: string | undefined): string {
  if (!value || !VERIFIER.test(value)) throw new Error(`${VERIFIER_ENTRY} is missing or is not a SCRAM-SHA-256 verifier; run \`npm run test-clusters -- credentials\``);
  return value;
}

/**
 * SQL run once as the throwaway superuser right after initdb: the test role with
 * CREATEDB only, and PUBLIC loses CONNECT / TEMPORARY on the maintenance database.
 *
 * @implements SPEC-EX-TEST-CLUSTERS
 */
export function testRoleScript(verifier: string): string {
  const checked = assertVerifier(verifier);
  return [
    `CREATE ROLE ${TEST_ROLE} LOGIN CREATEDB NOSUPERUSER NOCREATEROLE NOREPLICATION NOBYPASSRLS INHERIT PASSWORD '${checked}';`,
    `REVOKE CONNECT, TEMPORARY ON DATABASE ${MAINTENANCE_DATABASE} FROM PUBLIC;`,
    `REVOKE CONNECT, TEMPORARY ON DATABASE template1 FROM PUBLIC;`,
    `GRANT CONNECT ON DATABASE ${MAINTENANCE_DATABASE} TO ${TEST_ROLE};`,
    '',
  ].join('\n');
}
