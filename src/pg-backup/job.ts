import { parseReaderUrl, retentionDays, scheduleMinute } from './config.js';
import { backupKeyId, parseBackupKey } from './crypto.js';
import { listGenerations, pruneGenerations } from './generations.js';
import { KEY_ENTRY, READER_URL_ENTRY } from './names.js';
import type { PgBackupPaths } from './paths.js';
import { checkRetention } from './policy.js';
import { backupDue } from './schedule.js';
import { takeBackup as realTakeBackup, type BackupDeps, type BackupResult } from './backup.js';

export interface JobSettings {
  retentionDays: number;
  minute: number;
  keyMaterial: Buffer;
  keyId: string;
  reader: ReturnType<typeof parseReaderUrl>;
}

/**
 * The checks the job runs before it does anything (it refuses to start otherwise):
 * the generation days must not exceed the shortest retention of the data the backup
 * holds, the schedule must be after the sweep window, and the key and the reader URL
 * from Vault must be well formed. Messages name the env, never a value.
 */
export function jobSettings(env: NodeJS.ProcessEnv): JobSettings {
  const days = retentionDays(env);
  const check = checkRetention(days, env);
  if (!check.ok) {
    const shortest = check.violations.map((item) => `${item.database}: ${item.what} (${item.days} days)`).join('; ');
    throw new Error(`PG_BACKUP_RETENTION_DAYS=${days} is longer than the retention of data in the backup: ${shortest}`);
  }
  const keyMaterial = parseBackupKey(env[KEY_ENTRY]);
  return { retentionDays: days, minute: scheduleMinute(env), keyMaterial, keyId: backupKeyId(keyMaterial), reader: parseReaderUrl(env[READER_URL_ENTRY]) };
}

export interface JobDeps {
  settings: JobSettings;
  paths: PgBackupPaths;
  now?: () => Date;
  log?: (line: string) => void;
  takeBackup?: (deps: BackupDeps) => Promise<BackupResult>;
  backupDeps?: Partial<BackupDeps>;
}

export interface BackupJob {
  /** Prunes by age, then takes a backup when one is due. Never throws. */
  tick(): Promise<void>;
}

export async function createBackupJob(deps: JobDeps): Promise<BackupJob> {
  const now = deps.now ?? (() => new Date());
  const log = deps.log ?? ((line: string) => console.log(`[pg-backup] ${line}`));
  const take = deps.takeBackup ?? realTakeBackup;
  const latest = (await listGenerations(deps.paths.generationsDir))[0];
  let lastRunAt: Date | undefined = latest ? new Date(latest.createdAt) : undefined;

  const prune = async () => {
    const result = await pruneGenerations(deps.paths.generationsDir, deps.settings.retentionDays, now());
    if (result.removed.length) log(`removed ${result.removed.length} generation(s) older than ${deps.settings.retentionDays} days`);
    if (result.failed.length) log(`could not remove ${result.failed.length} expired generation(s); retrying on the next check`);
  };

  return {
    async tick() {
      try {
        await prune();
        if (!backupDue(now(), deps.settings.minute, lastRunAt)) return;
        lastRunAt = now();
        const result = await take({
          ...deps.backupDeps,
          paths: deps.paths,
          reader: deps.settings.reader,
          keyMaterial: deps.settings.keyMaterial,
          retentionDays: deps.settings.retentionDays,
          now,
        });
        log(`generation ${result.stamp}: ${result.databases.map((db) => `${db.name} ${db.bytes} bytes, ${db.tables} tables`).join('; ')}`);
        await prune();
      } catch (error) {
        log(`backup failed: ${error instanceof Error ? error.message : String(error)}`);
      }
    },
  };
}
