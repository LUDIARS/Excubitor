import { createHash } from 'node:crypto';
import { KVS_USERS, USER_PERMISSIONS, type KvsUserDef } from './users.js';
import { contract } from '@ludiars/log-weaver'; /* augur-inject:import:4d594e47 */
import augurContract_8b581e35 from './contracts/c-65.contract.js'; /* augur-inject:contract-predicate:de71f2ee */

const HEX64 = /^[0-9a-f]{64}$/;

/** SHA-256 of the password, as Garnet's ACL `#<hash>` rule expects. */
export function passwordHash(password: string): string {
  return createHash('sha256').update(password, 'utf8').digest('hex');
}

/** The Vault value bound to garnet-app: user → password hash, in the users' order. */
export function hashesJson(passwords: Record<string, string>, users: readonly KvsUserDef[] = KVS_USERS): string {
  return JSON.stringify(Object.fromEntries(users.map((user) => {
    const password = passwords[user.name];
    if (!password) throw new Error(`no password for KVS user ${user.name}`);
    return [user.name, passwordHash(password)];
  })));
}

/**
 * Parses the hashes handed to garnet-app. Exactly the known users, each a lowercase
 * SHA-256 hex; anything else is refused so a Vault value cannot add a user or a rule.
 * Errors never quote the value.
 */
export function parseHashes(json: string, users: readonly KvsUserDef[] = KVS_USERS): Record<string, string> {
  let parsed: unknown;
  try {
    parsed = JSON.parse(json);
  } catch {
    throw new Error('the KVS password hashes are not valid JSON');
  }
  if (!parsed || typeof parsed !== 'object' || Array.isArray(parsed)) throw new Error('the KVS password hashes must be an object');
  const record = parsed as Record<string, unknown>;
  const expected = users.map((user) => user.name).sort();
  const actual = Object.keys(record).sort();
  if (JSON.stringify(expected) !== JSON.stringify(actual)) throw new Error(`the KVS password hashes must list exactly: ${expected.join(', ')}`);
  for (const name of expected) {
    if (typeof record[name] !== 'string' || !HEX64.test(record[name] as string)) throw new Error(`the KVS password hash for ${name} is not a SHA-256 hex`);
  }
  return record as Record<string, string>;
}

/**
 * Garnet ACL file: the default (no password) user is off, and each service user is
 * on with its password hash only (`#<sha256>`, never `>plaintext`) and the shared
 * command permissions.
 *
 * @implements SPEC-EX-GARNET-APP
 */
export function renderAcl(hashes: Record<string, string>, users: readonly KvsUserDef[] = KVS_USERS): string {
  const lines = ['user default off'];
  for (const user of users) {
    const hash = hashes[user.name];
    if (!hash || !HEX64.test(hash)) throw new Error(`no password hash for KVS user ${user.name}`);
    lines.push(`user ${user.name} on #${hash} ${USER_PERMISSIONS}`);
  }
  return `${lines.join('\n')}\n`;
}
// @ts-expect-error augur-inject
renderAcl = contract(renderAcl, { ...augurContract_8b581e35, contractId: 'C-65', mode: 'observe', sample: 1, where: 'src/garnet-app/acl.ts:50', rule: 'contract-wrap', id: '8b581e35' }); /* augur-inject:contract-wrap:8b581e35 */

/** `redis://<user>:<password>@127.0.0.1:<port>` (ioredis); the port is the catalog's. */
export function kvsUrl(user: string, password: string, port: number): string {
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error('the port must come from the catalog (garnet-app)');
  return `redis://${encodeURIComponent(user)}:${encodeURIComponent(password)}@127.0.0.1:${port}`;
}
