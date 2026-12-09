import { BACKUP_READER_ROLE } from './names.js';

/** Days a generation lives (counted from when it was taken, whether it succeeded or not). */
export const RETENTION_ENV = 'PG_BACKUP_RETENTION_DAYS';
export const DEFAULT_RETENTION_DAYS = 3;
/** Local time of the nightly run, `HH:MM`. */
export const SCHEDULE_ENV = 'PG_BACKUP_AT';
export const DEFAULT_SCHEDULE = '03:30';
/** The Concordia T8 sweep runs from 01:00 to 02:59; the backup is taken after it. */
export const SWEEP_WINDOW = { startMinute: 60, endMinute: 180 } as const;

export function retentionDays(env: NodeJS.ProcessEnv = process.env): number {
  const raw = env[RETENTION_ENV];
  if (raw === undefined || raw === '') return DEFAULT_RETENTION_DAYS;
  if (!/^[1-9][0-9]*$/.test(raw)) throw new Error(`${RETENTION_ENV} must be a positive whole number of days`);
  return Number(raw);
}

/** Minutes after local midnight; refuses a time inside the T8 sweep window. */
export function scheduleMinute(env: NodeJS.ProcessEnv = process.env): number {
  const raw = env[SCHEDULE_ENV] || DEFAULT_SCHEDULE;
  const match = /^([01][0-9]|2[0-3]):([0-5][0-9])$/.exec(raw);
  if (!match) throw new Error(`${SCHEDULE_ENV} must be HH:MM`);
  const minute = Number(match[1]) * 60 + Number(match[2]);
  if (minute >= SWEEP_WINDOW.startMinute && minute < SWEEP_WINDOW.endMinute) {
    throw new Error(`${SCHEDULE_ENV} falls in the retention sweep window (01:00-02:59); take the backup after it`);
  }
  return minute;
}

export interface ReaderConnection {
  role: string;
  password: string;
  port: number;
}

/**
 * Reads the backup_reader URL Excubitor passes from Vault. Only the loopback address
 * and the backup_reader role are accepted, so a wrong binding cannot make the job
 * dump with an application or superuser role, or from another machine. The error
 * never quotes the URL.
 */
export function parseReaderUrl(url: string | undefined): ReaderConnection {
  if (!url) throw new Error('PG_LOCAL_BACKUP_READER_URL is not set; run `npm run local-postgres -- roles` and `npm run pg-backup -- key`, then restart pg-backup');
  let parsed: URL;
  try {
    parsed = new URL(url);
  } catch {
    throw new Error('PG_LOCAL_BACKUP_READER_URL is not a URL');
  }
  const port = Number(parsed.port);
  if (!/^postgres(ql)?:$/.test(parsed.protocol)) throw new Error('PG_LOCAL_BACKUP_READER_URL is not a postgres URL');
  if (parsed.hostname !== '127.0.0.1') throw new Error('PG_LOCAL_BACKUP_READER_URL must point at 127.0.0.1');
  if (decodeURIComponent(parsed.username) !== BACKUP_READER_ROLE) throw new Error(`PG_LOCAL_BACKUP_READER_URL must use the ${BACKUP_READER_ROLE} role`);
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error('PG_LOCAL_BACKUP_READER_URL has no port');
  const password = decodeURIComponent(parsed.password);
  if (!password) throw new Error('PG_LOCAL_BACKUP_READER_URL has no password');
  return { role: BACKUP_READER_ROLE, password, port };
}
