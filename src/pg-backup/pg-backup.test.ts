import { mkdir, mkdtemp, readdir, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { PassThrough, Readable } from 'node:stream';
import { buffer as collect } from 'node:stream/consumers';
import { afterEach, beforeEach, describe, expect, it } from 'vitest';
import { createKeyStore } from '../vault/keystore.js';
import { Vault } from '../vault/vault.js';
import { PgBackupAdmin } from './admin.js';
import { takeBackup } from './backup.js';
import { DEFAULT_RETENTION_DAYS, parseReaderUrl, retentionDays, scheduleMinute } from './config.js';
import { backupKeyId, createDecryptStream, createEncryptStream, generateBackupKey, parseBackupKey } from './crypto.js';
import { FAILED_FILE, MANIFEST_FILE, listGenerations, pruneGenerations, readManifest } from './generations.js';
import { createBackupJob, jobSettings } from './job.js';
import { withLock } from './lock.js';
import { KEY_ENTRY, PREVIOUS_KEY_ENTRY, READER_URL_ENTRY, parseStamp, restoredDatabaseName, stampOf } from './names.js';
import { PG_BACKUP_CODE, pgBackupPaths, type PgBackupPaths } from './paths.js';
import { BACKUP_DATABASES, checkRetention } from './policy.js';
import { publishBlockers, type RestoreRecord } from './records.js';
import { compareCounts } from './restore.js';
import { buildPgBackupRouter } from './router.js';
import { backupDue, inSweepWindow, latestSlot } from './schedule.js';
import { safeDbError, type Connect, type SqlClient, type TableRows, type WithSnapshot } from './sql.js';
import { dumpArgs, restoreArgs, type RunPgDump, type RunPgRestore } from './tools.js';

let dir: string;

beforeEach(async () => {
  dir = await mkdtemp(join(tmpdir(), 'ex-pg-backup-'));
});

afterEach(async () => {
  await rm(dir, { recursive: true, force: true });
});

async function encrypt(material: Buffer, data: Buffer, chunkBytes?: number): Promise<Buffer> {
  return collect(Readable.from(data.length ? [data] : []).pipe(createEncryptStream(material, chunkBytes)));
}

async function decrypt(keys: Buffer[], data: Buffer): Promise<Buffer> {
  return collect(Readable.from([data]).pipe(createDecryptStream(keys)));
}

/** Frames of an encrypted file (after the 32-byte header). */
function frames(data: Buffer): Buffer[] {
  const result: Buffer[] = [];
  let offset = 32;
  while (offset < data.length) {
    const length = data.readUInt32BE(offset);
    result.push(data.subarray(offset, offset + 4 + length + 16));
    offset += 4 + length + 16;
  }
  return result;
}

describe('encryption', () => {
  const material = parseBackupKey(generateBackupKey());
  const data = Buffer.from(Array.from({ length: 1000 }, (_, i) => i % 251));

  it('round-trips across many chunks, and an empty input', async () => {
    const sealed = await encrypt(material, data, 64);
    expect(sealed.includes(data.subarray(0, 64))).toBe(false);
    expect(frames(sealed).length).toBe(Math.ceil(1000 / 64));
    expect(await decrypt([material], sealed)).toEqual(data);
    expect(await decrypt([material], await encrypt(material, Buffer.alloc(0), 64))).toEqual(Buffer.alloc(0));
  });

  it('refuses an altered byte, a dropped chunk, reordered chunks, a cut file and trailing bytes', async () => {
    const sealed = await encrypt(material, data, 64);
    const flipped = Buffer.from(sealed);
    flipped[100] = flipped[100]! ^ 1;
    await expect(decrypt([material], flipped)).rejects.toThrow(/authentication/);

    const parts = frames(sealed);
    const header = sealed.subarray(0, 32);
    await expect(decrypt([material], Buffer.concat([header, ...parts.slice(0, 3), ...parts.slice(4)]))).rejects.toThrow(/authentication/);
    await expect(decrypt([material], Buffer.concat([header, parts[1]!, parts[0]!, ...parts.slice(2)]))).rejects.toThrow(/authentication/);
    await expect(decrypt([material], Buffer.concat([header, ...parts.slice(0, -1)]))).rejects.toThrow(/truncated/);
    await expect(decrypt([material], Buffer.concat([sealed, parts[0]!]))).rejects.toThrow(/after its last chunk/);
    const altered = Buffer.from(sealed);
    altered[20] = altered[20]! ^ 1; // the header is authenticated by every chunk
    await expect(decrypt([material], altered)).rejects.toThrow(/authentication/);
  });

  it('picks the key by the id in the header and refuses when none matches', async () => {
    const older = parseBackupKey(generateBackupKey());
    const sealed = await encrypt(older, data);
    expect(await decrypt([material, older], sealed)).toEqual(data);
    await expect(decrypt([material], sealed)).rejects.toThrow(/no key in Vault matches/);
    expect(backupKeyId(older)).toMatch(/^[0-9a-f]{16}$/);
    expect(backupKeyId(older)).not.toBe(backupKeyId(material));
  });

  it('accepts only a 32-byte base64url key and never quotes it', () => {
    expect(() => parseBackupKey(undefined)).toThrow(/missing or malformed/);
    const short = 'abc';
    expect(() => parseBackupKey(short)).toThrow(/missing or malformed/);
    try {
      parseBackupKey(`${generateBackupKey()}x`);
    } catch (error) {
      expect((error as Error).message).not.toMatch(/[A-Za-z0-9_-]{40}/);
    }
  });
});

describe('policy and settings', () => {
  it('leaves out the 7-day tables and conversation_inputs, and accepts the default generation days', () => {
    const concordia = BACKUP_DATABASES.find((db) => db.name === 'concordia')!;
    expect(concordia.excluded.map((item) => item.table).sort()).toEqual(['conversation_inputs', 'rules_log', 'session_messages', 'session_stats', 'transcript_logs']);
    const check = checkRetention(DEFAULT_RETENTION_DAYS, {});
    expect(check.ok).toBe(true);
    expect(check.shortest.days).toBe(30);
  });

  it('fails when a generation outlives the shortest retention in the backup, honouring service env', () => {
    const long = checkRetention(31, {});
    expect(long.ok).toBe(false);
    expect(long.violations.map((item) => item.database).sort()).toEqual(['concordia', 'concordia', 'concordia', 'revisor', 'revisor']);
    const shortened = checkRetention(3, { CONCORDIA_PURGE_AFTER_DAYS: '2' });
    expect(shortened.ok).toBe(false);
    expect(shortened.violations).toEqual([{ database: 'concordia', what: 'session_events', days: 2 }]);
    expect(() => checkRetention(3, { CONCORDIA_PURGE_AFTER_DAYS: '0' })).toThrow(/positive whole number/);
  });

  it('job settings refuse to start on a too-long generation, a bad schedule, or a missing key / URL', () => {
    const readerLocation = `postgres://backup_reader:${'r'.repeat(20)}@127.0.0.1:5999/postgres`;
    const base = { [KEY_ENTRY]: generateBackupKey(), [READER_URL_ENTRY]: readerLocation };
    expect(jobSettings(base).retentionDays).toBe(3);
    expect(() => jobSettings({ ...base, PG_BACKUP_RETENTION_DAYS: '45' })).toThrow(/longer than the retention/);
    expect(() => jobSettings({ ...base, PG_BACKUP_AT: '01:30' })).toThrow(/sweep window/);
    expect(() => jobSettings({ ...base, [KEY_ENTRY]: '' })).toThrow(/key is missing/);
    expect(() => jobSettings({ ...base, [READER_URL_ENTRY]: undefined })).toThrow(/is not set/);
    expect(() => retentionDays({ PG_BACKUP_RETENTION_DAYS: '1.5' })).toThrow();
    expect(scheduleMinute({})).toBe(3 * 60 + 30);
    expect(() => scheduleMinute({ PG_BACKUP_AT: '3:30' })).toThrow(/HH:MM/);
  });

  it('accepts only the loopback backup_reader URL and never quotes it', () => {
    const word = 'q'.repeat(24);
    expect(parseReaderUrl(`postgres://backup_reader:${word}@127.0.0.1:5999/postgres`)).toEqual({ role: 'backup_reader', password: word, port: 5999 });
    for (const bad of [
      `postgres://backup_reader:${word}@db.example:5999/postgres`,
      `postgres://concordia_app:${word}@127.0.0.1:5999/concordia`,
      `postgres://postgres:${word}@127.0.0.1:5999/postgres`,
      `postgres://backup_reader@127.0.0.1:5999/postgres`,
      `http://backup_reader:${word}@127.0.0.1:5999/`,
    ]) {
      let message = '';
      try {
        parseReaderUrl(bad);
      } catch (error) {
        message = (error as Error).message;
      }
      expect(message).not.toBe('');
      expect(message).not.toContain(word);
    }
  });

  it('builds pg_dump and pg_restore arguments without a password', () => {
    const args = dumpArgs({ port: 5999, database: 'concordia', snapshot: '00000003-0000001B-1', excluded: ['transcript_logs', 'rules_log'] });
    expect(args).toEqual(expect.arrayContaining(['-U', 'backup_reader', '-h', '127.0.0.1', '--format=custom', '--snapshot=00000003-0000001B-1',
      '--exclude-table-data-and-children=*.transcript_logs', '--exclude-table-data-and-children=*.rules_log', '-w']));
    expect(() => dumpArgs({ port: 5999, database: 'concordia', snapshot: "x'; --", excluded: [] })).toThrow(/snapshot/);
    expect(() => dumpArgs({ port: 5999, database: 'Concordia; drop', snapshot: '1-1-1', excluded: [] })).toThrow(/identifier/);
    expect(restoreArgs({ port: 5999, database: 'concordia_restore_20261209010203', owner: 'concordia_app' }))
      .toEqual(expect.arrayContaining(['--no-owner', '--role=concordia_app', '--exit-on-error', '--single-transaction', '-U', 'postgres']));
  });

  it('reduces driver errors to SQLSTATE or a connection class', () => {
    expect(safeDbError({ code: '22P02', message: 'invalid input syntax for type integer: "leak"' }).message).toBe('SQLSTATE 22P02');
    expect(safeDbError({ code: '28P01' }).message).toBe('password authentication failed');
    expect(safeDbError({ code: 'ECONNREFUSED', message: 'connect 127.0.0.1:5999' }).message).toBe('could not connect');
    expect(safeDbError(new Error('postgres://u:p@h/db')).message).toBe('database operation failed');
  });

  it('names stamps and restored databases', () => {
    const at = new Date('2026-12-09T18:30:05.123Z');
    expect(stampOf(at)).toBe('20261209T183005Z');
    expect(parseStamp('20261209T183005Z')?.toISOString()).toBe('2026-12-09T18:30:05.000Z');
    expect(parseStamp('nope')).toBeUndefined();
    expect(restoredDatabaseName('revisor', 'drill', at)).toBe('revisor_drill_20261209183005');
  });

  it('defaults the folder under local app data and honours the override', () => {
    expect(pgBackupPaths({ LOCALAPPDATA: 'C:\\LA' }).root).toBe(join('C:\\LA', 'LUDIARS', 'pg-backup'));
    expect(pgBackupPaths({ EXCUBITOR_PG_BACKUP_ROOT: dir }).generationsDir).toBe(join(dir, 'generations'));
  });
});

describe('schedule', () => {
  const minute = 3 * 60 + 30;
  const local = (day: number, hour: number, min = 0) => new Date(2026, 11, day, hour, min);

  it('runs once a night after the slot and never in the sweep window', () => {
    expect(latestSlot(local(9, 4), minute)).toEqual(local(9, 3, 30));
    expect(latestSlot(local(9, 2), minute)).toEqual(local(8, 3, 30));
    expect(backupDue(local(9, 4), minute, local(8, 3, 31))).toBe(true);
    expect(backupDue(local(9, 4), minute, local(9, 3, 31))).toBe(false);
    expect(backupDue(local(9, 12), minute, undefined)).toBe(true);
    expect(inSweepWindow(local(9, 1, 30))).toBe(true);
    expect(backupDue(local(9, 1, 30), minute, local(6, 3, 30))).toBe(false);
  });
});

/** A fake pg-local: databases hold tables with row counts; the "dump" is their JSON. */
class FakeCluster {
  databases = new Map<string, Map<string, number>>();
  connections = new Map<string, number>();
  statements: string[] = [];
  /** The connection breaks at the statement that has this in it. */
  breaksAt = '';
  failRestore = false;

  rows(database: string, excluded: readonly string[]): TableRows[] {
    return [...(this.databases.get(database) ?? new Map()).entries()].sort().map(([table, rows]) => ({
      table: `public.${table}`,
      rows: excluded.includes(table) ? null : rows,
    }));
  }

  withSnapshot: WithSnapshot = async (connection, run) => {
    expect(connection.role).toBe('backup_reader');
    return run({ snapshot: '00000003-0000001B-1', countRows: async (excluded) => this.rows(connection.database, excluded) });
  };

  pgDump: RunPgDump = async (context) => {
    expect(context.snapshot).toBe('00000003-0000001B-1');
    const tables = Object.fromEntries([...(this.databases.get(context.database) ?? new Map()).entries()]
      .map(([table, rows]) => [table, context.excluded.includes(table) ? 0 : rows]));
    context.output.end(Buffer.from(JSON.stringify(tables)));
  };

  pgRestore: RunPgRestore = async (context) => {
    const text = (await collect(context.input)).toString('utf8');
    if (this.failRestore) throw new Error('pg_restore failed (exit 1): SQLSTATE 23505');
    const tables = JSON.parse(text) as Record<string, number>;
    this.databases.set(context.database, new Map(Object.entries(tables)));
  };

  connect: Connect = async (connection) => {
    expect(connection.role).toBe('postgres');
    const database = connection.database;
    const client: SqlClient = {
      query: async <T extends Record<string, unknown>>(text: string, params: readonly (string | number)[] = []) => {
        if (this.breaksAt && text.includes(this.breaksAt)) throw new Error('the connection broke');
        this.statements.push(text);
        let match: RegExpExecArray | null;
        const rows = (value: unknown[]) => value as T[];
        if ((match = /^CREATE DATABASE (\w+)/.exec(text))) {
          if (this.databases.has(match[1]!)) throw new Error('SQLSTATE 42P04');
          this.databases.set(match[1]!, new Map());
          return [];
        }
        if ((match = /^DROP DATABASE IF EXISTS (\w+)/.exec(text))) {
          this.databases.delete(match[1]!);
          return [];
        }
        if ((match = /^ALTER DATABASE (\w+) RENAME TO (\w+)/.exec(text))) {
          this.databases.set(match[2]!, this.databases.get(match[1]!)!);
          this.databases.delete(match[1]!);
          return [];
        }
        if (text === 'SELECT datname FROM pg_database') return rows([...this.databases.keys(), 'postgres'].map((datname) => ({ datname })));
        if (text.startsWith('SELECT 1 FROM pg_database')) return rows(this.databases.has(String(params[0])) ? [{ '?column?': 1 }] : []);
        if (text.includes('pg_stat_activity')) {
          const names = String(params[0]).replace(/[{}]/g, '').split(',');
          return rows(names.filter((name) => (this.connections.get(name) ?? 0) > 0).map((datname) => ({ datname })));
        }
        if (text.includes('WITH RECURSIVE')) {
          return rows(this.rows(database, []).map((item) => ({ schema: 'public', name: item.table.slice(7), excluded: false })));
        }
        if ((match = /FROM ONLY "public"\."(\w+)"/.exec(text))) return rows([{ count: String(this.databases.get(database)?.get(match[1]!) ?? 0) }]);
        return [];
      },
      end: async () => {},
    };
    return client;
  };
}

describe('takeBackup', () => {
  let paths: PgBackupPaths;
  let cluster: FakeCluster;
  const material = parseBackupKey(generateBackupKey());
  const reader = { role: 'backup_reader', password: 'r'.repeat(20), port: 5999 };

  beforeEach(() => {
    paths = pgBackupPaths({ EXCUBITOR_PG_BACKUP_ROOT: join(dir, 'root') });
    cluster = new FakeCluster();
    cluster.databases.set('concordia', new Map([['chat_messages', 5], ['transcript_logs', 40], ['conversation_inputs', 3]]));
    cluster.databases.set('revisor', new Map([['pull_requests', 7], ['jobs', 2]]));
  });

  const deps = (overrides: Partial<Parameters<typeof takeBackup>[0]> = {}) => ({
    paths, reader, keyMaterial: material, retentionDays: 3,
    withSnapshot: cluster.withSnapshot, pgDump: cluster.pgDump,
    now: () => new Date('2026-12-09T18:30:00Z'),
    ...overrides,
  });

  it('writes encrypted dumps and a manifest with table names and counts only', async () => {
    const result = await takeBackup(deps());
    expect(result.stamp).toBe('20261209T183000Z');
    const manifest = (await readManifest(paths.generationsDir, result.stamp))!;
    expect(manifest.keyId).toBe(backupKeyId(material));
    const concordia = manifest.databases.find((db) => db.name === 'concordia')!;
    expect(concordia.tables).toEqual([
      { table: 'public.chat_messages', rows: 5 },
      { table: 'public.conversation_inputs', rows: null },
      { table: 'public.transcript_logs', rows: null },
    ]);
    const sealed = await readFile(join(paths.generationsDir, result.stamp, concordia.file));
    expect(sealed.toString('latin1')).not.toContain('chat_messages');
    const plain = JSON.parse((await decrypt([material], sealed)).toString('utf8'));
    expect(plain).toEqual({ chat_messages: 5, transcript_logs: 0, conversation_inputs: 0 });
    expect((await readdir(join(paths.generationsDir, result.stamp))).sort()).toEqual(['concordia.dump.enc', MANIFEST_FILE, 'revisor.dump.enc']);
  });

  it('leaves only failed.json when a dump fails', async () => {
    const failing: RunPgDump = async (context) => {
      if (context.database === 'revisor') throw new Error('pg_dump failed (exit 1): SQLSTATE 42501');
      await cluster.pgDump(context);
    };
    await expect(takeBackup(deps({ pgDump: failing }))).rejects.toThrow(/42501/);
    const stamp = '20261209T183000Z';
    expect(await readdir(join(paths.generationsDir, stamp))).toEqual([FAILED_FILE]);
    expect((await listGenerations(paths.generationsDir))[0]).toMatchObject({ stamp, state: 'failed', error: 'pg_dump failed (exit 1): SQLSTATE 42501' });
  });

  it('runs one backup at a time', async () => {
    await mkdir(paths.root, { recursive: true });
    let release!: () => void;
    const held = withLock(paths.lockFile, () => new Promise<void>((resolve) => { release = resolve; }));
    await new Promise((resolve) => setTimeout(resolve, 20));
    await expect(takeBackup(deps())).rejects.toThrow(/another backup is running/);
    release();
    await held;
    await expect(takeBackup(deps())).resolves.toBeTruthy();
  });

  it('takes over a lock left by a process that is gone', async () => {
    await mkdir(paths.root, { recursive: true });
    await writeFile(paths.lockFile, JSON.stringify({ pid: 2 ** 22 + 12345, at: Date.now() }));
    await expect(takeBackup(deps())).resolves.toBeTruthy();
  });
});

describe('pruning by age', () => {
  it('removes generations older than the days, complete or failed, and leaves other folders', async () => {
    const generations = join(dir, 'generations');
    for (const name of ['20261201T183000Z', '20261205T183000Z', '20261206T183000Z', '20261208T183000Z', 'notes']) await mkdir(join(generations, name), { recursive: true });
    await writeFile(join(generations, '20261205T183000Z', FAILED_FILE), '{}');
    const result = await pruneGenerations(generations, 3, new Date('2026-12-09T18:30:00Z'));
    expect(result.removed.sort()).toEqual(['20261201T183000Z', '20261205T183000Z', '20261206T183000Z']);
    expect((await readdir(generations)).sort()).toEqual(['20261208T183000Z', 'notes']);
  });
});

describe('backup job', () => {
  it('prunes and takes the night backup once', async () => {
    const paths = pgBackupPaths({ EXCUBITOR_PG_BACKUP_ROOT: join(dir, 'root') });
    await mkdir(join(paths.generationsDir, '20261201T183000Z'), { recursive: true });
    const readerLocation = `postgres://backup_reader:${'r'.repeat(20)}@127.0.0.1:5999/postgres`;
    const settings = jobSettings({ [KEY_ENTRY]: generateBackupKey(), [READER_URL_ENTRY]: readerLocation });
    let clock = new Date(2026, 11, 9, 4, 0);
    const taken: string[] = [];
    const lines: string[] = [];
    const job = await createBackupJob({
      settings, paths, now: () => clock, log: (line) => lines.push(line),
      takeBackup: async (deps) => {
        const stamp = stampOf(deps.now!());
        await mkdir(join(paths.generationsDir, stamp), { recursive: true });
        taken.push(stamp);
        return { stamp, databases: [] };
      },
    });
    await job.tick();
    await job.tick();
    expect(taken.length).toBe(1);
    expect(await readdir(paths.generationsDir)).not.toContain('20261201T183000Z');
    clock = new Date(2026, 11, 10, 2, 0); // in the sweep window: wait
    await job.tick();
    expect(taken.length).toBe(1);
    clock = new Date(2026, 11, 10, 3, 31);
    await job.tick();
    expect(taken.length).toBe(2);
    expect(lines.join('\n')).not.toContain('r'.repeat(20));
  });

  it('logs a failure and counts it as the night run', async () => {
    const paths = pgBackupPaths({ EXCUBITOR_PG_BACKUP_ROOT: join(dir, 'root') });
    const readerLocation = `postgres://backup_reader:${'r'.repeat(20)}@127.0.0.1:5999/postgres`;
    const settings = jobSettings({ [KEY_ENTRY]: generateBackupKey(), [READER_URL_ENTRY]: readerLocation });
    let attempts = 0;
    const lines: string[] = [];
    const job = await createBackupJob({
      settings, paths, now: () => new Date(2026, 11, 9, 4, 0), log: (line) => lines.push(line),
      takeBackup: async () => { attempts += 1; throw new Error('pg_dump failed (exit 1): could not connect'); },
    });
    await job.tick();
    await job.tick();
    expect(attempts).toBe(1);
    expect(lines).toContain('backup failed: pg_dump failed (exit 1): could not connect');
  });
});

describe('compareCounts and publishBlockers', () => {
  it('needs equal counts, empty excluded tables, and no extra table', () => {
    const expected: TableRows[] = [{ table: 'public.a', rows: 2 }, { table: 'public.b', rows: null }];
    expect(compareCounts(expected, [{ table: 'public.a', rows: 2 }, { table: 'public.b', rows: 0 }]).matched).toBe(true);
    expect(compareCounts(expected, [{ table: 'public.a', rows: 1 }, { table: 'public.b', rows: 0 }]).mismatches).toEqual([{ table: 'public.a', expected: 2, restored: 1 }]);
    expect(compareCounts(expected, [{ table: 'public.a', rows: 2 }, { table: 'public.b', rows: 4 }]).matched).toBe(false);
    expect(compareCounts(expected, [{ table: 'public.a', rows: 2 }, { table: 'public.b', rows: 0 }, { table: 'public.c', rows: 0 }]).matched).toBe(false);
    expect(compareCounts(expected, [{ table: 'public.a', rows: 2 }]).matched).toBe(false);
  });

  it('blocks publishing until the counts matched and every step is done', () => {
    const record: RestoreRecord = {
      id: 'revisor_restore_20261209183000', database: 'revisor', generation: '20261209T183000Z', createdAt: '', state: 'restored',
      steps: [{ id: 'retention-sweep', description: '', doneAt: null }], countsMatched: true,
    };
    expect(publishBlockers(record)).toEqual(['step retention-sweep is not done']);
    record.steps[0]!.doneAt = 'now';
    expect(publishBlockers(record)).toEqual([]);
    expect(publishBlockers({ ...record, countsMatched: false })).toEqual(['the row counts did not match the backup']);
    expect(publishBlockers({ ...record, state: 'published' })).toEqual(['the restore is published']);
  });
});

describe('PgBackupAdmin', () => {
  let vault: Vault;
  let paths: PgBackupPaths;
  let cluster: FakeCluster;
  let admin: PgBackupAdmin;
  let clock: Date;
  let jobEnv: NodeJS.ProcessEnv;
  const reader = { role: 'backup_reader', password: 'r'.repeat(20), port: 5999 };

  beforeEach(async () => {
    vault = new Vault({ dir: join(dir, 'vault'), keyStore: createKeyStore(join(dir, 'vault'), 'linux') });
    paths = pgBackupPaths({ EXCUBITOR_PG_BACKUP_ROOT: join(dir, 'root') });
    cluster = new FakeCluster();
    cluster.databases.set('concordia', new Map([['chat_messages', 5], ['transcript_logs', 40]]));
    cluster.databases.set('revisor', new Map([['pull_requests', 7]]));
    clock = new Date('2026-12-09T18:30:00Z');
    jobEnv = {};
    await vault.setEntry('PG_LOCAL_POSTGRES_PASSWORD', 's'.repeat(43));
    await vault.setEntry(READER_URL_ENTRY, `postgres://backup_reader:${reader.password}@127.0.0.1:5999/postgres`);
    admin = new PgBackupAdmin({
      vault: () => vault, port: () => 5999, jobEnv: () => jobEnv, paths,
      connect: cluster.connect, pgRestore: cluster.pgRestore, now: () => clock,
    });
  });

  const backup = async () => {
    const material = parseBackupKey((await vault.valuesOf([KEY_ENTRY]))[KEY_ENTRY]);
    return takeBackup({ paths, reader, keyMaterial: material, retentionDays: 3, withSnapshot: cluster.withSnapshot, pgDump: cluster.pgDump, now: () => clock });
  };

  it('generates the key into Vault, binds it and the reader URL to pg-backup, and rotates safely', async () => {
    const first = await admin.applyKey();
    expect(first).toMatchObject({ generated: true, reader_url: true, restart: [PG_BACKUP_CODE] });
    expect(vault.bindingsFor(PG_BACKUP_CODE).sort()).toEqual([KEY_ENTRY, READER_URL_ENTRY].sort());
    expect(JSON.stringify(first)).not.toContain((await vault.valuesOf([KEY_ENTRY]))[KEY_ENTRY]);
    expect(await admin.applyKey()).toMatchObject({ generated: false, restart: [] });

    const before = (await vault.valuesOf([KEY_ENTRY]))[KEY_ENTRY];
    await backup();
    const rotated = await admin.applyKey({ rotate: true });
    expect(rotated.key_id).not.toBe(first.key_id);
    expect((await vault.valuesOf([PREVIOUS_KEY_ENTRY]))[PREVIOUS_KEY_ENTRY]).toBe(before);
    await expect(admin.applyKey({ rotate: true })).rejects.toThrow(/still needed/);
    // The generation written with the previous key still restores.
    expect((await admin.drill({ database: 'revisor' })).ok).toBe(true);

    // Once that generation ages out, the previous key goes.
    clock = new Date('2026-12-13T18:30:00Z');
    const pruned = await admin.prune();
    expect(pruned.removed).toEqual(['20261209T183000Z']);
    expect(pruned.previousKeyRemoved).toBe(true);
    expect((await vault.valuesOf([PREVIOUS_KEY_ENTRY]))[PREVIOUS_KEY_ENTRY]).toBeUndefined();
  });

  it('drills: restores into a throwaway database, compares counts, drops it and records the result', async () => {
    await admin.applyKey();
    await backup();
    const result = await admin.drill();
    expect(result.ok).toBe(true);
    expect(result.databases.map((db) => db.name)).toEqual(['concordia', 'revisor']);
    expect([...cluster.databases.keys()].sort()).toEqual(['concordia', 'revisor']);
    expect(cluster.statements.some((text) => /^DROP DATABASE IF EXISTS concordia_drill_\d{14} WITH \(FORCE\)$/.test(text))).toBe(true);
    expect((await admin.status()).lastDrill?.ok).toBe(true);
  });

  it('drill reports a mismatch and refuses a generation it cannot decrypt', async () => {
    await admin.applyKey();
    const { stamp } = await backup();
    const manifestPath = join(paths.generationsDir, stamp, MANIFEST_FILE);
    const manifest = JSON.parse(await readFile(manifestPath, 'utf8'));
    manifest.databases[1].tables[0].rows = 8;
    await writeFile(manifestPath, JSON.stringify(manifest));
    const result = await admin.drill({ database: 'revisor' });
    expect(result.ok).toBe(false);
    expect(result.databases[0]!.mismatches).toEqual([{ table: 'public.pull_requests', expected: 8, restored: 7 }]);

    vault.deleteEntry(KEY_ENTRY);
    await vault.setEntry(KEY_ENTRY, generateBackupKey());
    await expect(admin.drill({ database: 'revisor' })).rejects.toThrow(/no key in Vault matches/);
    expect([...cluster.databases.keys()].sort()).toEqual(['concordia', 'revisor']);
  });

  it('restores, requires every step, refuses while the service is connected, then publishes and discards the replaced copy', async () => {
    await admin.applyKey();
    await backup();
    cluster.databases.get('revisor')!.set('pull_requests', 99); // changed after the backup
    clock = new Date('2026-12-10T08:00:00Z');
    const restored = await admin.restore({ database: 'revisor' });
    expect(restored.id).toBe('revisor_restore_20261210080000');
    expect(restored.comparison.matched).toBe(true);
    expect(restored.steps.map((step) => step.id)).toEqual(['retention-sweep']);
    expect(cluster.statements).toContain('REVOKE CONNECT, TEMPORARY ON DATABASE revisor_restore_20261210080000 FROM PUBLIC');

    await expect(admin.publish(restored.id)).rejects.toThrow(/step retention-sweep is not done/);
    await expect(admin.markStep(restored.id, 'nope')).rejects.toThrow(/unknown step/);
    await admin.markStep(restored.id, 'retention-sweep');

    cluster.connections.set('revisor', 1);
    await expect(admin.publish(restored.id)).rejects.toThrow(/stop the service first/);
    cluster.connections.set('revisor', 0);

    const published = await admin.publish(restored.id);
    expect(published).toEqual({ database: 'revisor', replaced: 'revisor_replaced_20261210080000', restart: ['revisor'] });
    expect(cluster.databases.get('revisor')!.get('pull_requests')).toBe(7);
    expect(cluster.databases.get('revisor_replaced_20261210080000')!.get('pull_requests')).toBe(99);
    expect(cluster.statements).toContain('GRANT CONNECT ON DATABASE revisor TO backup_reader');
    await expect(admin.publish(restored.id)).rejects.toThrow(/the restore is published/);

    expect(await admin.discard(restored.id)).toEqual({ dropped: 'revisor_replaced_20261210080000' });
    expect(cluster.databases.has('revisor_replaced_20261210080000')).toBe(false);
  });

  it('finishes a publish that broke off after the swap, and does not discard it before', async () => {
    await admin.applyKey();
    await backup();
    cluster.databases.get('revisor')!.set('pull_requests', 99);
    const restored = await admin.restore({ database: 'revisor' });
    await admin.markStep(restored.id, 'retention-sweep');

    cluster.breaksAt = 'REVOKE CONNECT, TEMPORARY';
    await expect(admin.publish(restored.id)).rejects.toThrow('the connection broke');
    await expect(admin.discard(restored.id)).rejects.toThrow(/run publish again/);

    cluster.breaksAt = '';
    cluster.connections.set('revisor', 1);
    const published = await admin.publish(restored.id);
    expect(cluster.databases.get('revisor')!.get('pull_requests')).toBe(7);
    expect(cluster.databases.get(published.replaced!)!.get('pull_requests')).toBe(99);
    expect(await admin.discard(restored.id)).toEqual({ dropped: published.replaced });
  });

  it('steps run in order, and a discarded restore cannot be published', async () => {
    await admin.applyKey();
    await backup();
    const restored = await admin.restore({ database: 'concordia' });
    await expect(admin.markStep(restored.id, 're-erasure')).rejects.toThrow(/retention-sweep comes first/);
    expect(await admin.discard(restored.id)).toEqual({ dropped: restored.id });
    await expect(admin.markStep(restored.id, 'retention-sweep')).rejects.toThrow(/discarded/);
    await expect(admin.publish(restored.id)).rejects.toThrow(/discarded/);
  });

  it('drops a restored database it could not fill', async () => {
    await admin.applyKey();
    await backup();
    cluster.failRestore = true;
    await expect(admin.restore({ database: 'revisor' })).rejects.toThrow(/SQLSTATE 23505/);
    expect([...cluster.databases.keys()].sort()).toEqual(['concordia', 'revisor']);
  });

  it('prunes restored, drill and replaced databases that outlived a generation', async () => {
    cluster.databases.set('revisor_replaced_20261201000000', new Map());
    cluster.databases.set('revisor_restore_20261209000000', new Map());
    cluster.databases.set('concordia_drill_20261208000000', new Map());
    cluster.databases.set('other_restore_20261101000000', new Map());
    const result = await admin.prune();
    expect(result.droppedDatabases.sort()).toEqual(['concordia_drill_20261208000000', 'revisor_replaced_20261201000000']);
    expect(cluster.databases.has('revisor_restore_20261209000000')).toBe(true);
    expect(cluster.databases.has('other_restore_20261101000000')).toBe(true);
  });

  it('status shows names and the retention check, never values', async () => {
    await admin.applyKey();
    jobEnv = { PG_BACKUP_RETENTION_DAYS: '40' };
    const status = await admin.status();
    expect(status.retention.ok).toBe(false);
    expect(status.entries).toEqual([
      { name: KEY_ENTRY, set: true }, { name: PREVIOUS_KEY_ENTRY, set: false }, { name: READER_URL_ENTRY, set: true },
    ]);
    const text = JSON.stringify(status);
    for (const value of Object.values(await vault.valuesOf([KEY_ENTRY, READER_URL_ENTRY]))) expect(text).not.toContain(value);
  });

  it('router validates input and runs one operation at a time', async () => {
    const app = buildPgBackupRouter(() => admin);
    expect((await app.request('/api/v1/pg-backup/restore', { method: 'POST', body: JSON.stringify({ database: 'other' }), headers: { 'content-type': 'application/json' } })).status).toBe(400);
    expect((await app.request('/api/v1/pg-backup/restore/bad/publish', { method: 'POST' })).status).toBe(400);
    const key = await app.request('/api/v1/pg-backup/key', { method: 'POST', body: '{}', headers: { 'content-type': 'application/json' } });
    expect(key.status).toBe(200);
    const failed = await app.request('/api/v1/pg-backup/drill', { method: 'POST', body: '{}', headers: { 'content-type': 'application/json' } });
    expect(failed.status).toBe(500);
    expect(await failed.json()).toEqual({ error: 'failed', message: 'there is no complete generation' });
    expect((await app.request('/api/v1/pg-backup')).status).toBe(200);
  });
});

describe('restore stream', () => {
  it('stops pg_restore input on an authentication failure', async () => {
    const material = parseBackupKey(generateBackupKey());
    const file = join(dir, 'x.dump.enc');
    const sealed = await encrypt(material, Buffer.alloc(5000, 7), 1000);
    sealed[sealed.length - 30] = sealed[sealed.length - 30]! ^ 1;
    await writeFile(file, sealed);
    const { restoreInto } = await import('./restore.js');
    let received = 0;
    const pgRestore: RunPgRestore = async (context) => {
      const sink = new PassThrough();
      sink.on('data', (chunk: Buffer) => { received += chunk.length; });
      await new Promise<void>((resolve) => {
        context.input.once('error', () => resolve());
        context.input.once('end', () => resolve());
        context.input.pipe(sink);
      });
      throw new Error('pg_restore failed (exit 1): see psql exit code');
    };
    await expect(restoreInto({ binDir: dir, port: 5999, adminPassword: 'x', connect: (async () => { throw new Error('unused'); }) as Connect, pgRestore },
      { file, keys: [material], database: 'revisor_restore_20261209183000', owner: 'revisor_app' })).rejects.toThrow(/failed authentication/);
    expect(received).toBe(4000);
  });
});
