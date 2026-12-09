/**
 * What the nightly backup takes from each database of pg-local, and the retention it
 * must stay within. The single place for these values on the Excubitor side
 * (spec/feature/pg-backup.md). The periods are copied from the owning services' specs
 * (Concordia spec/data/log-retention.md, Revisor spec/feature/state-retention.md);
 * a service that changes one updates this table in the same change.
 */

/** A table whose rows are left out of the backup (its definition is kept). */
export interface ExcludedTable {
  table: string;
  /** Why its rows stay out (its own retention is shorter than a generation lives, or the design says so). */
  reason: string;
}

/** A retention period of data that is in the backup. */
export interface IncludedRetention {
  what: string;
  days: number;
  /** Env of the owning service that can shorten it; when pg-backup is given the same env, its value is used. */
  env?: string;
}

/** A step that must be done on the restored database before it is published to the service. */
export interface RestoreStep {
  id: string;
  description: string;
}

export interface BackupDatabase {
  name: string;
  /** Role that owns the database (pg-local roles); restored objects are owned by it. */
  owner: string;
  /** Catalog code of the service that uses it (restart after publishing). */
  service: string;
  excluded: readonly ExcludedTable[];
  included: readonly IncludedRetention[];
  /** In order. Publishing is refused until every one is marked done. */
  restoreSteps: readonly RestoreStep[];
}

export const BACKUP_DATABASES: readonly BackupDatabase[] = Object.freeze([
  {
    name: 'concordia',
    owner: 'concordia_app',
    service: 'concordia',
    excluded: [
      { table: 'transcript_logs', reason: '7 days (moved to zip and deleted)' },
      { table: 'session_messages', reason: '7 days (moved to zip and deleted)' },
      { table: 'rules_log', reason: '7 days (moved to zip and deleted)' },
      { table: 'session_stats', reason: '7 days (moved to zip and deleted)' },
      { table: 'conversation_inputs', reason: 'bodies of delivered inputs are removed after 3 days' },
    ],
    included: [
      { what: 'message bodies (chat_messages, delegation prompts, subsidiary requests, ...)', days: 30, env: 'CONCORDIA_HUMAN_MESSAGE_BODY_RETENTION_DAYS' },
      { what: 'session_events', days: 30, env: 'CONCORDIA_PURGE_AFTER_DAYS' },
      { what: 'cost_one_shot_calls.prompt', days: 30, env: 'CONCORDIA_ONE_SHOT_PROMPT_RETENTION_DAYS' },
      { what: 'cost_one_shot_calls rows', days: 180, env: 'CONCORDIA_ONE_SHOT_AUDIT_RETENTION_DAYS' },
      { what: 'platform IDs in metadata, privacy_erasure_log', days: 180, env: 'CONCORDIA_PERSONAL_METADATA_RETENTION_DAYS' },
    ],
    restoreSteps: [
      { id: 'retention-sweep', description: 'Run the Concordia T8 retention sweep once against the restored database' },
      { id: 're-erasure', description: 'Redo every per-person and per-message erasure recorded in the re-erasure queue against the restored database' },
    ],
  },
  {
    name: 'revisor',
    owner: 'revisor_app',
    service: 'revisor',
    excluded: [],
    included: [
      { what: 'settled review jobs', days: 30 },
      { what: 'push handoff contents', days: 30 },
      { what: 'pull request blobs (Anatomia, review reports)', days: 90 },
      { what: 'pull request identifiers and bodies', days: 180 },
      { what: 'pull request records, push handoff markers', days: 365 },
    ],
    restoreSteps: [
      { id: 'retention-sweep', description: 'Run the Revisor state retention once against the restored database' },
    ],
  },
]);

export function findBackupDatabase(name: string): BackupDatabase {
  const database = BACKUP_DATABASES.find((item) => item.name === name);
  if (!database) throw new Error(`unknown database: ${name}`);
  return database;
}

export interface RetentionCheck {
  ok: boolean;
  generationDays: number;
  /** The shortest period of data that is in the backup, over every database. */
  shortest: { database: string; what: string; days: number };
  /** Periods shorter than the generation lives. */
  violations: { database: string; what: string; days: number }[];
}

function positiveDays(value: string | undefined): number | undefined {
  if (value === undefined || value === '') return undefined;
  if (!/^[1-9][0-9]*$/.test(value)) throw new Error('a retention env value must be a positive whole number of days');
  return Number(value);
}

/**
 * A generation must not outlive the shortest retention of the data it holds
 * (design §4.3: generation days <= the shortest period among tables whose rows are
 * in the backup). The owning service's env, when given to pg-backup too, overrides
 * the default period.
 */
export function checkRetention(generationDays: number, env: NodeJS.ProcessEnv = process.env, databases: readonly BackupDatabase[] = BACKUP_DATABASES): RetentionCheck {
  const periods = databases.flatMap((database) => database.included.map((item) => ({
    database: database.name,
    what: item.what,
    days: (item.env ? positiveDays(env[item.env]) : undefined) ?? item.days,
  })));
  if (periods.length === 0) throw new Error('no retention period is known for the backed-up data');
  const shortest = periods.reduce((min, item) => (item.days < min.days ? item : min));
  const violations = periods.filter((item) => item.days < generationDays);
  return { ok: violations.length === 0, generationDays, shortest, violations };
}
