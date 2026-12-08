import { DATABASES, ROLES, type DatabaseDef, type RoleDef } from './roles.js';
import { scramVerifier } from './scram.js';
import { contract } from '@ludiars/log-weaver'; /* augur-inject:import:07265de5 */
import augurContract_af429ad8 from './contracts/c-62.contract.js'; /* augur-inject:contract-predicate:a217f170 */

const IDENT = /^[a-z_][a-z0-9_]{0,62}$/;

function ident(name: string): string {
  if (!IDENT.test(name)) throw new Error(`unexpected identifier: ${name}`);
  return name;
}

function literal(text: string): string {
  return `'${text.replace(/'/g, "''")}'`;
}

/** Creates the role if missing and pins its attributes and memberships. */
export function roleStatements(role: RoleDef): string[] {
  const name = ident(role.name);
  if (role.superuser) return [];
  return [
    `DO $$ BEGIN IF NOT EXISTS (SELECT 1 FROM pg_roles WHERE rolname = ${literal(name)}) THEN CREATE ROLE ${name} LOGIN; END IF; END $$;`,
    `ALTER ROLE ${name} LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE NOREPLICATION NOBYPASSRLS INHERIT;`,
    ...role.memberOf.map((group) => `GRANT ${ident(group)} TO ${name};`),
  ];
}

/** CREATE DATABASE (only when missing, via psql's \gexec) with the builtin C.UTF-8 provider. */
export function createDatabaseStatement(database: DatabaseDef): string {
  if (!database.owner) return '';
  const name = ident(database.name);
  const create = `CREATE DATABASE ${name} OWNER ${ident(database.owner)} TEMPLATE template0 ENCODING 'UTF8' LOCALE_PROVIDER builtin BUILTIN_LOCALE 'C.UTF-8' LOCALE 'C'`;
  return `SELECT ${literal(create)} WHERE NOT EXISTS (SELECT 1 FROM pg_database WHERE datname = ${literal(name)})\n\\gexec`;
}

/** PUBLIC loses CONNECT / TEMPORARY; the owner and listed roles get CONNECT. */
export function databaseAccessStatements(database: DatabaseDef): string[] {
  const name = ident(database.name);
  const allowed = [...(database.owner ? [database.owner] : []), ...database.connect].map(ident);
  return [
    `REVOKE CONNECT, TEMPORARY ON DATABASE ${name} FROM PUBLIC;`,
    ...(database.owner ? [`ALTER DATABASE ${name} OWNER TO ${ident(database.owner)};`] : []),
    ...allowed.map((role) => `GRANT CONNECT ON DATABASE ${name} TO ${role};`),
  ];
}

/**
 * psql script for roles and databases. Idempotent; holds no password.
 * CREATE DATABASE cannot run in a transaction, so this runs without `-1`.
 */
export function structureScript(roles: readonly RoleDef[] = ROLES, databases: readonly DatabaseDef[] = DATABASES): string {
  return [
    ...roles.flatMap(roleStatements),
    ...databases.map(createDatabaseStatement).filter(Boolean),
    ...databases.flatMap(databaseAccessStatements),
    '',
  ].join('\n');
}

/**
 * psql script (run with `-1`, one transaction) that sets passwords as client-side
 * SCRAM verifiers. Holds no plain password, but still goes only through the
 * secret launcher's temporary file: a verifier can be attacked offline.
 */
export function passwordScript(passwords: ReadonlyMap<string, string>): string {
  return [
    ...[...passwords].map(([role, password]) => `ALTER ROLE ${ident(role)} PASSWORD ${literal(scramVerifier(password))};`),
    '',
  ].join('\n');
}
// @ts-expect-error augur-inject
passwordScript = contract(passwordScript, { ...augurContract_af429ad8, contractId: 'C-62', mode: 'observe', sample: 1, where: 'src/local-postgres/role-sql.ts:63', rule: 'contract-wrap', id: 'af429ad8' }); /* augur-inject:contract-wrap:af429ad8 */
