/**
 * The backup's operations that need Vault or the superuser, run inside the Excubitor
 * server process (Vault is written only by its owner): the encryption key, pruning
 * by age, the restore drill, and the restore procedure (restore → steps → publish).
 *
 * @implements SPEC-EX-PG-BACKUP
 */
import { readFile } from 'node:fs/promises';
import { join } from 'node:path';
import { findRole, DATABASES, SUPERUSER } from '../local-postgres/roles.js';
import { databaseAccessStatements } from '../local-postgres/role-sql.js';
import { bindToService } from '../local-postgres/setup.js';
import { ensurePrivateDir } from '../secret-launcher/private-dir.js';
import type { Vault } from '../vault/vault.js';
import { retentionDays as readRetentionDays } from './config.js';
import { backupKeyId, generateBackupKey, parseBackupKey } from './crypto.js';
import { DAY_MS, listGenerations, pruneGenerations, readManifest, writeJsonAtomic, type GenerationInfo, type PruneResult } from './generations.js';
import { KEY_ENTRY, PREVIOUS_KEY_ENTRY, READER_URL_ENTRY, ident, parseStamp, restoredDatabaseName } from './names.js';
import { PG_BACKUP_CODE, pgBackupPaths, type PgBackupPaths } from './paths.js';
import { checkRetention, findBackupDatabase, BACKUP_DATABASES, type RetentionCheck } from './policy.js';
import { listRecords, loadRecord, publishBlockers, saveRecord, type RestoreRecord } from './records.js';
import { asAdmin, dropDatabase, restoreGeneration, type CountComparison, type RestoreContext } from './restore.js';
import { connect as realConnect, type Connect, type SqlClient } from './sql.js';
import { runPgRestore, type RunPgRestore } from './tools.js';

export interface PgBackupAdminDeps {
  vault: () => Vault;
  /** Port of catalog entry pg-local (the single source). */
  port: () => number | undefined;
  /** Env of catalog entry pg-backup (its `env:`), for the generation days and retention overrides. */
  jobEnv: () => NodeJS.ProcessEnv;
  paths?: PgBackupPaths;
  connect?: Connect;
  pgRestore?: RunPgRestore;
  now?: () => Date;
  env?: NodeJS.ProcessEnv;
  secretDir?: string;
}

export interface PgBackupStatus {
  retention: RetentionCheck | { ok: false; error: string };
  /** Vault entry names and whether each is set; never values. */
  entries: { name: string; set: boolean }[];
  /** Public id of the current key (also written in each generation). */
  keyId: string | null;
  generations: GenerationInfo[];
  restores: RestoreRecord[];
  lastDrill: DrillResult | null;
}

export interface DrillResult {
  at: string;
  generation: string;
  databases: ({ name: string } & CountComparison)[];
  ok: boolean;
}

export interface AdminPruneResult extends PruneResult {
  /** Restored, drill and replaced databases dropped because they outlived a generation. */
  droppedDatabases: string[];
  previousKeyRemoved: boolean;
}

const ENTRY_NAMES = [KEY_ENTRY, PREVIOUS_KEY_ENTRY, READER_URL_ENTRY];
const RESTORED_NAME = /^([a-z_]+)_(drill|restore|replaced)_(\d{14})$/;

function stampDate(digits: string): Date | undefined {
  return parseStamp(`${digits.slice(0, 8)}T${digits.slice(8)}Z`);
}

export class PgBackupAdmin {
  private readonly paths: PgBackupPaths;
  private readonly connect: Connect;
  private readonly pgRestore: RunPgRestore;
  private readonly now: () => Date;

  constructor(private readonly deps: PgBackupAdminDeps) {
    this.paths = deps.paths ?? pgBackupPaths(deps.env);
    this.connect = deps.connect ?? realConnect;
    this.pgRestore = deps.pgRestore ?? runPgRestore;
    this.now = deps.now ?? (() => new Date());
  }

  private retentionDays(): number {
    return readRetentionDays(this.deps.jobEnv());
  }

  private async context(): Promise<RestoreContext> {
    const port = this.deps.port();
    if (port === undefined) throw new Error('catalog entry pg-local has no port');
    const entry = findRole(SUPERUSER).passwordEntry;
    const adminPassword = (await this.deps.vault().valuesOf([entry]))[entry];
    if (!adminPassword) throw new Error(`Vault has no ${entry}; set up pg-local first`);
    return { binDir: this.paths.binDir, port, adminPassword, connect: this.connect, pgRestore: this.pgRestore, env: this.deps.env, secretDir: this.deps.secretDir };
  }

  /** Every key that may have written a kept generation (current and, after a rotation, the previous one). */
  private async keys(): Promise<Buffer[]> {
    const values = await this.deps.vault().valuesOf([KEY_ENTRY, PREVIOUS_KEY_ENTRY]);
    const keys = [values[KEY_ENTRY], values[PREVIOUS_KEY_ENTRY]].filter((value): value is string => Boolean(value)).map(parseBackupKey);
    if (keys.length === 0) throw new Error(`Vault has no ${KEY_ENTRY}; run \`npm run pg-backup -- key\``);
    return keys;
  }

  async status(): Promise<PgBackupStatus> {
    const values = await this.deps.vault().valuesOf(ENTRY_NAMES);
    let retention: PgBackupStatus['retention'];
    try {
      retention = checkRetention(this.retentionDays(), this.deps.jobEnv());
    } catch (error) {
      retention = { ok: false, error: (error as Error).message };
    }
    let keyId: string | null = null;
    try {
      keyId = values[KEY_ENTRY] ? backupKeyId(parseBackupKey(values[KEY_ENTRY])) : null;
    } catch {
      keyId = null;
    }
    return {
      retention,
      entries: ENTRY_NAMES.map((name) => ({ name, set: Boolean(values[name]) })),
      keyId,
      generations: await listGenerations(this.paths.generationsDir),
      restores: await listRecords(this.paths.restoresDir),
      lastDrill: await readFile(this.paths.drillFile, 'utf8').then((text) => JSON.parse(text) as DrillResult).catch(() => null),
    };
  }

  /**
   * Generates the encryption key into Vault (no person types one), and binds it and
   * the backup_reader URL to pg-backup. `rotate` keeps the old key as the previous
   * one until the generations written with it have aged out; a second rotation
   * before then is refused (it would make those generations unreadable).
   */
  async applyKey(options: { rotate?: boolean } = {}): Promise<{ key_id: string; generated: boolean; reader_url: boolean; restart: string[] }> {
    const vault = this.deps.vault();
    const current = await vault.valuesOf(ENTRY_NAMES);
    let generated = false;
    if (!current[KEY_ENTRY] || options.rotate) {
      if (current[KEY_ENTRY]) {
        if (current[PREVIOUS_KEY_ENTRY]) throw new Error(`the key before the last rotation is still needed by a kept generation; rotate again after it ages out (${this.retentionDays()} days)`);
        await vault.setEntry(PREVIOUS_KEY_ENTRY, current[KEY_ENTRY]);
      }
      await vault.setEntry(KEY_ENTRY, generateBackupKey());
      generated = true;
    }
    bindToService(vault, PG_BACKUP_CODE, KEY_ENTRY);
    if (current[READER_URL_ENTRY]) bindToService(vault, PG_BACKUP_CODE, READER_URL_ENTRY);
    const value = (await vault.valuesOf([KEY_ENTRY]))[KEY_ENTRY]!;
    return { key_id: backupKeyId(parseBackupKey(value)), generated, reader_url: Boolean(current[READER_URL_ENTRY]), restart: generated ? [PG_BACKUP_CODE] : [] };
  }

  /**
   * Removes by age: generations, and restored / drill / replaced databases that
   * outlived a generation (they are copies of the data too). Drops the previous key
   * once no kept generation uses it. Database cleanup is skipped while pg-local is
   * unreachable; files are pruned regardless.
   */
  async prune(): Promise<AdminPruneResult> {
    const days = this.retentionDays();
    const now = this.now();
    const files = await pruneGenerations(this.paths.generationsDir, days, now);
    const droppedDatabases = await this.pruneDatabases(days, now).catch(() => [] as string[]);
    const previousKeyRemoved = await this.dropUnusedPreviousKey();
    return { ...files, droppedDatabases, previousKeyRemoved };
  }

  private async pruneDatabases(days: number, now: Date): Promise<string[]> {
    const context = await this.context();
    const names = await asAdmin(context, 'postgres', (client) => client.query<{ datname: string }>('SELECT datname FROM pg_database'));
    const records = await listRecords(this.paths.restoresDir);
    const dropped: string[] = [];
    for (const { datname } of names) {
      const match = RESTORED_NAME.exec(datname);
      if (!match || !BACKUP_DATABASES.some((db) => db.name === match[1])) continue;
      const at = stampDate(match[3]!);
      // A drill database is dropped when the drill ends; one left by a crash goes after a day.
      const limit = match[2] === 'drill' ? DAY_MS : days * DAY_MS;
      if (!at || now.getTime() - at.getTime() < limit) continue;
      await dropDatabase(context, datname);
      dropped.push(datname);
      const record = records.find((item) => item.id === datname || item.replaced === datname);
      if (record?.id === datname && record.state === 'restored') await saveRecord(this.paths.restoresDir, { ...record, state: 'discarded', discardedAt: now.toISOString() });
      if (record?.replaced === datname) await saveRecord(this.paths.restoresDir, { ...record, replacedDroppedAt: now.toISOString() });
    }
    return dropped;
  }

  private async dropUnusedPreviousKey(): Promise<boolean> {
    const vault = this.deps.vault();
    const previous = (await vault.valuesOf([PREVIOUS_KEY_ENTRY]))[PREVIOUS_KEY_ENTRY];
    if (!previous) return false;
    let id: string;
    try {
      id = backupKeyId(parseBackupKey(previous));
    } catch {
      vault.deleteEntry(PREVIOUS_KEY_ENTRY);
      return true;
    }
    const generations = await listGenerations(this.paths.generationsDir);
    if (generations.some((item) => item.keyId === id)) return false;
    vault.deleteEntry(PREVIOUS_KEY_ENTRY);
    return true;
  }

  private async pickGeneration(stamp?: string): Promise<string> {
    if (stamp) {
      if (!parseStamp(stamp)) throw new Error('generation must be a stamp like 20261209T183000Z');
      return stamp;
    }
    const latest = (await listGenerations(this.paths.generationsDir)).find((item) => item.state === 'complete');
    if (!latest) throw new Error('there is no complete generation');
    return latest.stamp;
  }

  /**
   * Restore drill: restores each database of a generation into a throwaway database,
   * compares every table's row count with the manifest (excluded tables must be
   * empty), and drops it. Reports table names and counts only.
   */
  async drill(options: { generation?: string; database?: string } = {}): Promise<DrillResult> {
    const stamp = await this.pickGeneration(options.generation);
    const manifest = await readManifest(this.paths.generationsDir, stamp);
    if (!manifest) throw new Error(`generation ${stamp} is not complete`);
    const context = await this.context();
    const keys = await this.keys();
    const targets = options.database ? [findBackupDatabase(options.database)] : BACKUP_DATABASES;
    const databases: DrillResult['databases'] = [];
    for (const database of targets) {
      const entry = manifest.databases.find((item) => item.name === database.name);
      if (!entry) throw new Error(`generation ${stamp} has no ${database.name}`);
      const target = restoredDatabaseName(database.name, 'drill', this.now());
      try {
        const comparison = await restoreGeneration(context, { generationDir: join(this.paths.generationsDir, stamp), manifest: entry, keys, target, owner: database.owner });
        databases.push({ name: database.name, ...comparison });
      } finally {
        await dropDatabase(context, target).catch(() => {});
      }
    }
    const result: DrillResult = { at: this.now().toISOString(), generation: stamp, databases, ok: databases.every((item) => item.matched) };
    await ensurePrivateDir(this.paths.root);
    await writeJsonAtomic(this.paths.drillFile, result);
    return result;
  }

  /**
   * Step 1 of a restore: the generation goes into a new database `<db>_restore_<time>`,
   * not yet used by the service. The record lists the steps to run on it before it
   * may be published.
   */
  async restore(options: { database: string; generation?: string }): Promise<RestoreRecord & { comparison: CountComparison }> {
    const database = findBackupDatabase(options.database);
    const stamp = await this.pickGeneration(options.generation);
    const manifest = await readManifest(this.paths.generationsDir, stamp);
    const entry = manifest?.databases.find((item) => item.name === database.name);
    if (!entry) throw new Error(`generation ${stamp} has no complete ${database.name}`);
    const context = await this.context();
    const target = restoredDatabaseName(database.name, 'restore', this.now());
    const comparison = await restoreGeneration(context, { generationDir: join(this.paths.generationsDir, stamp), manifest: entry, keys: await this.keys(), target, owner: database.owner });
    const record: RestoreRecord = {
      id: target,
      database: database.name,
      generation: stamp,
      createdAt: this.now().toISOString(),
      state: 'restored',
      steps: database.restoreSteps.map((step) => ({ id: step.id, description: step.description, doneAt: null })),
      countsMatched: comparison.matched,
    };
    await ensurePrivateDir(this.paths.root);
    await saveRecord(this.paths.restoresDir, record);
    return { ...record, comparison };
  }

  /** Records that the operator ran a step on the restored database. */
  async markStep(id: string, step: string): Promise<RestoreRecord> {
    const record = await loadRecord(this.paths.restoresDir, id);
    if (record.state !== 'restored') throw new Error(`the restore is ${record.state}`);
    const target = record.steps.find((item) => item.id === step);
    if (!target) throw new Error(`unknown step: ${step} (steps: ${record.steps.map((item) => item.id).join(', ')})`);
    const index = record.steps.indexOf(target);
    const pending = record.steps.slice(0, index).find((item) => !item.doneAt);
    if (pending) throw new Error(`step ${pending.id} comes first`);
    target.doneAt ??= this.now().toISOString();
    await saveRecord(this.paths.restoresDir, record);
    return record;
  }

  /**
   * Swaps the restored database in: refused until every step is done and the counts
   * matched, and while anything is connected to either database (stop the service
   * first). The database in use is renamed to `<db>_replaced_<time>`, not dropped.
   */
  async publish(id: string): Promise<{ database: string; replaced: string | null; restart: string[] }> {
    const record = await loadRecord(this.paths.restoresDir, id);
    const blockers = publishBlockers(record);
    if (blockers.length) throw new Error(`cannot publish: ${blockers.join('; ')}`);
    const database = findBackupDatabase(record.database);
    const access = DATABASES.find((item) => item.name === database.name);
    const context = await this.context();
    const exists = async (client: SqlClient, name: string) =>
      (await client.query('SELECT 1 FROM pg_database WHERE datname = $1', [name])).length > 0;
    const grant = async (client: SqlClient, oldName: string | null) => {
      if (oldName) await client.query(`REVOKE CONNECT, TEMPORARY ON DATABASE ${ident(oldName)} FROM PUBLIC`);
      for (const statement of access ? databaseAccessStatements(access) : []) await client.query(statement.replace(/;$/, ''));
      return oldName;
    };
    const replaced = await asAdmin(context, 'postgres', async (client) => {
      // An earlier publish ended between the swap and its record: the rest of it is done, whoever is connected by now.
      if (record.swapStartedAt && !(await exists(client, record.id)) && await exists(client, database.name)) {
        return grant(client, record.replaced ?? null);
      }
      const busy = await client.query<{ datname: string }>(
        'SELECT DISTINCT datname FROM pg_stat_activity WHERE datname = ANY($1::text[]) AND pid <> pg_backend_pid()',
        [`{${database.name},${record.id}}`],
      );
      if (busy.length) throw new Error(`stop the service first: ${busy.map((row) => row.datname).join(', ')} still has connections`);
      const oldName = await exists(client, database.name) ? restoredDatabaseName(database.name, 'replaced', this.now()) : null;
      await saveRecord(this.paths.restoresDir, { ...record, swapStartedAt: this.now().toISOString(), replaced: oldName });
      await client.query('BEGIN');
      try {
        if (oldName) await client.query(`ALTER DATABASE ${ident(database.name)} RENAME TO ${ident(oldName)}`);
        await client.query(`ALTER DATABASE ${ident(record.id)} RENAME TO ${ident(database.name)}`);
        await client.query('COMMIT');
      } catch (error) {
        await client.query('ROLLBACK').catch(() => {});
        throw error;
      }
      return grant(client, oldName);
    });
    await saveRecord(this.paths.restoresDir, { ...record, state: 'published', publishedAt: this.now().toISOString(), replaced });
    return { database: database.name, replaced, restart: [database.service] };
  }

  /** Drops the restored database (not yet published) or, after publishing, the replaced one. */
  async discard(id: string): Promise<{ dropped: string | null }> {
    const record = await loadRecord(this.paths.restoresDir, id);
    const context = await this.context();
    if (record.state === 'restored') {
      const names = record.swapStartedAt
        ? await asAdmin(context, 'postgres', (client) => client.query('SELECT 1 FROM pg_database WHERE datname = $1', [record.id]))
        : null;
      if (names?.length === 0) throw new Error('the publish of this restore was interrupted; run publish again first');
      await dropDatabase(context, record.id);
      await saveRecord(this.paths.restoresDir, { ...record, state: 'discarded', discardedAt: this.now().toISOString() });
      return { dropped: record.id };
    }
    if (record.state === 'published' && record.replaced && !record.replacedDroppedAt) {
      await dropDatabase(context, record.replaced);
      await saveRecord(this.paths.restoresDir, { ...record, replacedDroppedAt: this.now().toISOString() });
      return { dropped: record.replaced };
    }
    return { dropped: null };
  }
}
