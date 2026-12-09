/**
 * Takes one generation: for each database, a read-only snapshot is exported, the row
 * counts are taken in it, and pg_dump (as backup_reader, from that snapshot, without
 * the rows of the excluded tables) streams through the encryption into the folder.
 * The manifest is written last; a run that fails leaves only `failed.json`.
 */
import { createHash } from 'node:crypto';
import { createWriteStream } from 'node:fs';
import { mkdir, readdir, rename, rm } from 'node:fs/promises';
import { join } from 'node:path';
import { PassThrough } from 'node:stream';
import { pipeline } from 'node:stream/promises';
import { ensurePrivateDir } from '../secret-launcher/private-dir.js';
import type { ReaderConnection } from './config.js';
import { backupKeyId, createEncryptStream } from './crypto.js';
import { FAILED_FILE, MANIFEST_FILE, dumpFileName, writeJsonAtomic, type DatabaseManifest, type Manifest } from './generations.js';
import { withLock } from './lock.js';
import { stampOf } from './names.js';
import type { PgBackupPaths } from './paths.js';
import { BACKUP_DATABASES, type BackupDatabase } from './policy.js';
import { withSnapshot as realWithSnapshot, type WithSnapshot } from './sql.js';
import { runPgDump, type RunPgDump } from './tools.js';

export interface BackupDeps {
  paths: PgBackupPaths;
  reader: ReaderConnection;
  keyMaterial: Buffer;
  retentionDays: number;
  databases?: readonly BackupDatabase[];
  now?: () => Date;
  withSnapshot?: WithSnapshot;
  pgDump?: RunPgDump;
  env?: NodeJS.ProcessEnv;
  /** Secret launcher folder override (tests). */
  secretDir?: string;
}

/** One-line reason for failed.json and the log: messages from this module are already value-free. */
function reasonOf(error: unknown): string {
  return (error instanceof Error ? error.message : String(error)).split(/\r?\n/)[0]!.slice(0, 300);
}

async function dumpDatabase(deps: BackupDeps, dir: string, database: BackupDatabase): Promise<DatabaseManifest> {
  const withSnapshot = deps.withSnapshot ?? realWithSnapshot;
  const pgDump = deps.pgDump ?? runPgDump;
  const excluded = database.excluded.map((item) => item.table);
  const file = dumpFileName(database.name);
  const partial = join(dir, `${file}.partial`);
  return withSnapshot({ ...deps.reader, database: database.name }, async (session) => {
    const tables = await session.countRows(excluded);
    const encrypt = createEncryptStream(deps.keyMaterial);
    const hash = createHash('sha256');
    let bytes = 0;
    const meter = new PassThrough();
    meter.on('data', (chunk: Buffer) => {
      hash.update(chunk);
      bytes += chunk.length;
    });
    const written = pipeline(encrypt, meter, createWriteStream(partial, { flags: 'wx' }));
    written.catch(() => {});
    try {
      await pgDump({
        binDir: deps.paths.binDir,
        port: deps.reader.port,
        password: deps.reader.password,
        env: deps.env,
        secretDir: deps.secretDir,
        database: database.name,
        snapshot: session.snapshot,
        excluded,
        output: encrypt,
      });
      await written;
    } catch (error) {
      encrypt.destroy();
      await written.catch(() => {});
      await rm(partial, { force: true });
      throw error;
    }
    await rename(partial, join(dir, file));
    return { name: database.name, file, bytes, sha256: hash.digest('hex'), excluded, tables };
  });
}

export interface BackupResult {
  stamp: string;
  databases: { name: string; bytes: number; tables: number }[];
}

/**
 * Takes a generation of every database in the policy. Throws on failure after
 * recording it; the generation folder then holds only `failed.json` and is removed by
 * age like any other.
 */
export async function takeBackup(deps: BackupDeps): Promise<BackupResult> {
  const now = deps.now ?? (() => new Date());
  await ensurePrivateDir(deps.paths.root);
  await mkdir(deps.paths.generationsDir, { recursive: true });
  return withLock(deps.paths.lockFile, async () => {
    const startedAt = now();
    const stamp = stampOf(startedAt);
    const dir = join(deps.paths.generationsDir, stamp);
    await mkdir(dir);
    const manifests: DatabaseManifest[] = [];
    try {
      for (const database of deps.databases ?? BACKUP_DATABASES) manifests.push(await dumpDatabase(deps, dir, database));
      const manifest: Manifest = {
        format: 1,
        stamp,
        createdAt: startedAt.toISOString(),
        keyId: backupKeyId(deps.keyMaterial),
        retentionDays: deps.retentionDays,
        databases: manifests,
      };
      await writeJsonAtomic(join(dir, MANIFEST_FILE), manifest);
    } catch (error) {
      for (const name of await readdir(dir).catch(() => [] as string[])) await rm(join(dir, name), { force: true });
      await writeJsonAtomic(join(dir, FAILED_FILE), { stamp, error: reasonOf(error) }).catch(() => {});
      throw error;
    }
    return { stamp, databases: manifests.map((item) => ({ name: item.name, bytes: item.bytes, tables: item.tables.length })) };
  });
}
