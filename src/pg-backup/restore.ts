/**
 * Puts a generation back into a new database of pg-local: decrypt (each chunk
 * authenticated) → pg_restore from stdin (as the superuser, objects owned by the
 * application role, one transaction) → compare every table's row count with the
 * generation's manifest. Used by the restore drill and the restore procedure.
 */
import { createReadStream } from 'node:fs';
import { join } from 'node:path';
import { createDecryptStream } from './crypto.js';
import type { DatabaseManifest } from './generations.js';
import { ident } from './names.js';
import { countTables, type Connect, type SqlClient, type TableRows } from './sql.js';
import type { RunPgRestore } from './tools.js';

export interface RestoreContext {
  binDir: string;
  port: number;
  /** Superuser password (Vault); goes to pg_restore through the secret launcher only. */
  adminPassword: string;
  connect: Connect;
  pgRestore: RunPgRestore;
  env?: NodeJS.ProcessEnv;
  secretDir?: string;
}

export interface CountComparison {
  matched: boolean;
  tables: number;
  /** Table names and counts only. */
  mismatches: { table: string; expected: number | null; restored: number | null }[];
}

export async function asAdmin<T>(context: RestoreContext, database: string, run: (client: SqlClient) => Promise<T>): Promise<T> {
  const client = await context.connect({ port: context.port, role: 'postgres', password: context.adminPassword, database });
  try {
    return await run(client);
  } finally {
    await client.end().catch(() => {});
  }
}

/** Creates an empty database owned by `owner`; PUBLIC may not connect. */
export async function createTargetDatabase(context: RestoreContext, name: string, owner: string): Promise<void> {
  await asAdmin(context, 'postgres', async (client) => {
    await client.query(`CREATE DATABASE ${ident(name)} OWNER ${ident(owner)} TEMPLATE template0 ENCODING 'UTF8' LOCALE_PROVIDER builtin BUILTIN_LOCALE 'C.UTF-8' LOCALE 'C'`);
    await client.query(`REVOKE CONNECT, TEMPORARY ON DATABASE ${ident(name)} FROM PUBLIC`);
    await client.query(`GRANT CONNECT ON DATABASE ${ident(name)} TO ${ident(owner)}`);
  });
}

export async function dropDatabase(context: RestoreContext, name: string): Promise<void> {
  await asAdmin(context, 'postgres', (client) => client.query(`DROP DATABASE IF EXISTS ${ident(name)} WITH (FORCE)`));
}

/** Streams the encrypted dump into pg_restore. A failed authentication stops pg_restore (nothing is committed). */
export async function restoreInto(context: RestoreContext, options: { file: string; keys: readonly Buffer[]; database: string; owner: string }): Promise<void> {
  const source = createReadStream(options.file);
  const decrypt = createDecryptStream(options.keys);
  let streamError: Error | undefined;
  source.once('error', (error) => {
    streamError ??= new Error(`could not read the backup file (${(error as NodeJS.ErrnoException).code ?? 'error'})`);
    decrypt.destroy(streamError);
  });
  decrypt.once('error', (error) => { streamError ??= error; });
  source.pipe(decrypt);
  try {
    await context.pgRestore({
      binDir: context.binDir,
      port: context.port,
      password: context.adminPassword,
      env: context.env,
      secretDir: context.secretDir,
      database: options.database,
      owner: options.owner,
      input: decrypt,
    });
  } catch (error) {
    throw streamError ?? error;
  } finally {
    source.destroy();
  }
  if (streamError) throw streamError;
}

/** Excluded tables must come back empty; every other table must have the manifest's count. */
export function compareCounts(expected: readonly TableRows[], restored: readonly TableRows[]): CountComparison {
  const restoredByName = new Map(restored.map((item) => [item.table, item.rows]));
  const expectedNames = new Set(expected.map((item) => item.table));
  const mismatches: CountComparison['mismatches'] = [];
  for (const item of expected) {
    const got = restoredByName.has(item.table) ? restoredByName.get(item.table)! : null;
    const want = item.rows ?? 0;
    if (got !== want) mismatches.push({ table: item.table, expected: item.rows, restored: got });
  }
  for (const item of restored) {
    if (!expectedNames.has(item.table)) mismatches.push({ table: item.table, expected: null, restored: item.rows });
  }
  return { matched: mismatches.length === 0, tables: expected.length, mismatches };
}

/** Restores one database of a generation into `target` (created here) and compares the counts. */
export async function restoreGeneration(context: RestoreContext, options: {
  generationDir: string;
  manifest: DatabaseManifest;
  keys: readonly Buffer[];
  target: string;
  owner: string;
}): Promise<CountComparison> {
  await createTargetDatabase(context, options.target, options.owner);
  try {
    await restoreInto(context, { file: join(options.generationDir, options.manifest.file), keys: options.keys, database: options.target, owner: options.owner });
    // Count every table, excluded ones included (they must be empty).
    const restored = await asAdmin(context, options.target, (client) => countTables(client.query.bind(client), []));
    return compareCounts(options.manifest.tables, restored);
  } catch (error) {
    await dropDatabase(context, options.target).catch(() => {});
    throw error;
  }
}
