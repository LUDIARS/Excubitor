/**
 * Backs up, drills and restores with the real pg_dump / pg_restore / postgres on a
 * throwaway cluster (no administrator rights). Set PG_TEST_BIN_DIR to an extracted
 * `pgsql/bin` of the pinned release; skipped otherwise.
 */
import { execFile, spawn } from 'node:child_process';
import { mkdtemp, readdir, readFile, rm } from 'node:fs/promises';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { promisify } from 'node:util';
import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import { LocalPostgresSetup } from '../local-postgres/setup.js';
import { createKeyStore } from '../vault/keystore.js';
import { Vault } from '../vault/vault.js';
import { PgBackupAdmin } from './admin.js';
import { takeBackup } from './backup.js';
import { parseReaderUrl } from './config.js';
import { parseBackupKey } from './crypto.js';
import { readManifest } from './generations.js';
import { KEY_ENTRY, READER_URL_ENTRY } from './names.js';
import type { PgBackupPaths } from './paths.js';

const run = promisify(execFile);
const BIN = process.env.PG_TEST_BIN_DIR;
const CANARY = 'backup-canary-5c1e';

function freePort(): Promise<number> {
  return new Promise((resolve, reject) => {
    const server = createServer();
    server.once('error', reject);
    server.listen(0, '127.0.0.1', () => {
      const { port } = server.address() as { port: number };
      server.close(() => resolve(port));
    });
  });
}

function pgCtl(args: string[]): Promise<number | null> {
  return new Promise((resolve, reject) => {
    const child = spawn(join(BIN!, 'pg_ctl.exe'), args, { stdio: 'ignore', windowsHide: true });
    child.once('error', reject);
    child.once('exit', resolve);
  });
}

describe.skipIf(!BIN)('pg-backup with the real binaries', () => {
  let root: string;
  let port: number;
  let vault: Vault;
  let paths: PgBackupPaths;
  let admin: PgBackupAdmin;
  const dataDir = () => join(root, 'data');
  const secretDir = () => join(root, 'secret');

  async function psqlAs(role: string, database: string, sql: string): Promise<string> {
    const entry = role === 'postgres' ? 'PG_LOCAL_POSTGRES_PASSWORD' : `PG_LOCAL_${role.toUpperCase()}_PASSWORD`;
    const value = (await vault.valuesOf([entry]))[entry]!;
    const { stdout } = await run(join(BIN!, 'psql.exe'), ['-h', '127.0.0.1', '-p', String(port), '-U', role, '-d', database, '-X', '-A', '-t', '-w', '-v', 'ON_ERROR_STOP=1', '-c', sql], {
      env: { ...process.env, PGPASSWORD: value, PGCONNECT_TIMEOUT: '5' },
      windowsHide: true,
    });
    return stdout.trim();
  }

  beforeAll(async () => {
    root = await mkdtemp(join(tmpdir(), 'ex-pg-backup-it-'));
    port = await freePort();
    vault = new Vault({ dir: join(root, 'vault'), keyStore: createKeyStore(join(root, 'vault'), 'linux') });
    const setup = new LocalPostgresSetup({
      vault: () => vault,
      port: () => port,
      paths: { root, installDir: join(BIN!, '..', '..'), binDir: BIN!, dataDir: dataDir() },
      secretDir: secretDir(),
    });
    await setup.initialize();
    expect(await pgCtl(['start', '-D', dataDir(), '-w', '-t', '60'])).toBe(0);
    await setup.applyRoles();
    paths = {
      root: join(root, 'backup'),
      generationsDir: join(root, 'backup', 'generations'),
      restoresDir: join(root, 'backup', 'restores'),
      drillFile: join(root, 'backup', 'last-drill.json'),
      lockFile: join(root, 'backup', 'backup.lock'),
      binDir: BIN!,
    };
    admin = new PgBackupAdmin({ vault: () => vault, port: () => port, jobEnv: () => ({}), paths, secretDir: secretDir() });
    await admin.applyKey();

    await psqlAs('concordia_app', 'concordia', [
      `CREATE TABLE chat_messages (id int PRIMARY KEY, body text); INSERT INTO chat_messages SELECT g, '${CANARY}' FROM generate_series(1, 25) g;`,
      `CREATE TABLE transcript_logs (id int, body text); INSERT INTO transcript_logs SELECT g, '${CANARY}' FROM generate_series(1, 40) g;`,
      'CREATE TABLE session_stats (id int, ts date) PARTITION BY RANGE (ts);',
      "CREATE TABLE session_stats_2026 PARTITION OF session_stats FOR VALUES FROM ('2026-01-01') TO ('2027-01-01'); INSERT INTO session_stats VALUES (1, '2026-12-09');",
    ].join(' '));
    await psqlAs('revisor_app', 'revisor', 'CREATE TABLE jobs (id int); INSERT INTO jobs SELECT generate_series(1, 7);');
  }, 240_000);

  afterAll(async () => {
    if (!root) return;
    await pgCtl(['stop', '-D', dataDir(), '-m', 'fast', '-w', '-t', '60']);
    await rm(root, { recursive: true, force: true });
  }, 120_000);

  it('dumps as backup_reader without the excluded rows, encrypted, and drills it back', async () => {
    const values = await vault.valuesOf([KEY_ENTRY, READER_URL_ENTRY]);
    const result = await takeBackup({
      paths, reader: parseReaderUrl(values[READER_URL_ENTRY]), keyMaterial: parseBackupKey(values[KEY_ENTRY]),
      retentionDays: 3, secretDir: join(secretDir(), 'dump'),
    });
    const manifest = (await readManifest(paths.generationsDir, result.stamp))!;
    const concordia = manifest.databases.find((db) => db.name === 'concordia')!;
    expect(concordia.tables).toEqual(expect.arrayContaining([
      { table: 'public.chat_messages', rows: 25 },
      { table: 'public.transcript_logs', rows: null },
      { table: 'public.session_stats', rows: null },
      { table: 'public.session_stats_2026', rows: null },
    ]));
    const sealed = await readFile(join(paths.generationsDir, result.stamp, concordia.file));
    expect(sealed.includes(Buffer.from(CANARY))).toBe(false);
    expect(await readdir(join(secretDir(), 'dump'))).toEqual([]);

    const drill = await admin.drill();
    expect(drill.ok).toBe(true);
    const databases = await psqlAs('postgres', 'postgres', "SELECT string_agg(datname, ',' ORDER BY datname) FROM pg_database WHERE datname LIKE '%drill%'");
    expect(databases).toBe('');
  }, 240_000);

  it('restores into a new database, waits for the steps, then publishes it in place of the one in use', async () => {
    await psqlAs('concordia_app', 'concordia', 'INSERT INTO chat_messages VALUES (100, \'after the backup\')');
    const restored = await admin.restore({ database: 'concordia' });
    expect(restored.comparison.matched).toBe(true);
    expect(await psqlAs('concordia_app', restored.id, "SELECT count(*) FROM chat_messages")).toBe('25');
    expect(await psqlAs('concordia_app', restored.id, 'SELECT count(*) FROM transcript_logs')).toBe('0');
    expect(await psqlAs('postgres', restored.id, `SELECT tableowner FROM pg_tables WHERE tablename = 'chat_messages'`)).toBe('concordia_app');

    await expect(admin.publish(restored.id)).rejects.toThrow(/not done/);
    await admin.markStep(restored.id, 'retention-sweep');
    await admin.markStep(restored.id, 're-erasure');
    const published = await admin.publish(restored.id);
    expect(published.restart).toEqual(['concordia']);
    expect(await psqlAs('concordia_app', 'concordia', 'SELECT count(*) FROM chat_messages')).toBe('25');
    expect(await psqlAs('backup_reader', 'concordia', 'SELECT count(*) FROM chat_messages')).toBe('25');
    expect(await psqlAs('postgres', published.replaced!, 'SELECT count(*) FROM chat_messages')).toBe('26');
    expect(await admin.discard(restored.id)).toEqual({ dropped: published.replaced });
    expect(await readdir(secretDir())).toEqual(expect.not.arrayContaining([expect.stringMatching(/\.conf$/)]));
  }, 240_000);
});
