/**
 * pg_dump and pg_restore through the secret launcher: the password goes in a pgpass
 * file only the launching user can read, deleted when the program exits. The dump
 * leaves pg_dump on stdout as raw bytes (encrypted before it reaches the disk), and
 * the restore reads the decrypted dump from stdin, so no plain dump is ever written
 * to a file. Errors are reported as SQLSTATE / connection class only: a failing
 * statement can quote row values.
 */
import { join } from 'node:path';
import type { Readable, Writable } from 'node:stream';
import { Writable as WritableStream } from 'node:stream';
import { pgpassLine } from '../local-postgres/credentials.js';
import { programEnv, sqlstateOnly } from '../local-postgres/runners.js';
import { launchWithSecretFiles } from '../secret-launcher/launch.js';
import { SUPERUSER } from '../local-postgres/roles.js';
import { BACKUP_READER_ROLE, ident } from './names.js';

const PASSWORD_ENV = 'PG_BACKUP_LAUNCH_PASSWORD';
/** pg_dump waits this long for a table lock (the nightly VACUUM FULL holds exclusive locks). */
const LOCK_WAIT = '10min';

export interface ToolContext {
  binDir: string;
  port: number;
  password: string;
  env?: NodeJS.ProcessEnv;
  /** Secret launcher folder override (tests). */
  secretDir?: string;
}

/**
 * pg_dump arguments: custom format, the exported snapshot (the row counts were taken
 * in it), and the rows of every excluded table (and its partitions / children) left
 * out. Never carries a password.
 */
export function dumpArgs(options: { port: number; database: string; snapshot: string; excluded: readonly string[] }): string[] {
  if (!/^[0-9A-F]+-[0-9A-F]+-[0-9]+$/i.test(options.snapshot)) throw new Error('unexpected snapshot id');
  return [
    '-h', '127.0.0.1', '-p', String(options.port), '-U', BACKUP_READER_ROLE, '-d', ident(options.database),
    '-w', '--format=custom', `--snapshot=${options.snapshot}`, `--lock-wait-timeout=${LOCK_WAIT}`,
    ...options.excluded.map((table) => `--exclude-table-data-and-children=*.${ident(table)}`),
  ];
}

/** pg_restore arguments: into `database`, objects owned by `owner`, all or nothing, stdin as the archive. */
export function restoreArgs(options: { port: number; database: string; owner: string }): string[] {
  return [
    '-h', '127.0.0.1', '-p', String(options.port), '-U', SUPERUSER, '-d', ident(options.database),
    '-w', '--no-owner', `--role=${ident(options.owner)}`, '--exit-on-error', '--single-transaction',
  ];
}

class Collector extends WritableStream {
  text = '';
  override _write(chunk: Buffer | string, _encoding: BufferEncoding, done: () => void): void {
    if (this.text.length < 16_384) this.text += chunk.toString();
    done();
  }
}

export type RunPgDump = (context: ToolContext & { database: string; snapshot: string; excluded: readonly string[]; output: Writable }) => Promise<void>;
export type RunPgRestore = (context: ToolContext & { database: string; owner: string; input: Readable }) => Promise<void>;

export const runPgDump: RunPgDump = async (context) => {
  const messages = new Collector();
  const { code } = await launchWithSecretFiles({
    name: 'pg-backup-dump',
    mode: 'once',
    secretEnv: [PASSWORD_ENV],
    files: [{ key: 'pgpass', extension: '.conf', render: (values) => pgpassLine(BACKUP_READER_ROLE, values[PASSWORD_ENV]!, context.port) }],
    command: join(context.binDir, 'pg_dump.exe'),
    args: () => dumpArgs(context),
    extraEnv: (paths) => ({ PGPASSFILE: paths.pgpass!, PGCONNECT_TIMEOUT: '10', PGAPPNAME: 'ludiars-pg-backup' }),
    env: { ...programEnv(context.env), [PASSWORD_ENV]: context.password },
    secretDir: context.secretDir,
    rawStdout: context.output,
    stdout: messages,
    stderr: messages,
  });
  if (code !== 0) throw new Error(`pg_dump failed (exit ${code}): ${sqlstateOnly(messages.text)}`);
};

export const runPgRestore: RunPgRestore = async (context) => {
  const messages = new Collector();
  const { code } = await launchWithSecretFiles({
    name: 'pg-backup-restore',
    mode: 'once',
    secretEnv: [PASSWORD_ENV],
    files: [{ key: 'pgpass', extension: '.conf', render: (values) => pgpassLine(SUPERUSER, values[PASSWORD_ENV]!, context.port) }],
    command: join(context.binDir, 'pg_restore.exe'),
    args: () => restoreArgs(context),
    extraEnv: (paths) => ({ PGPASSFILE: paths.pgpass!, PGCONNECT_TIMEOUT: '10', PGAPPNAME: 'ludiars-pg-restore' }),
    env: { ...programEnv(context.env), [PASSWORD_ENV]: context.password },
    secretDir: context.secretDir,
    stdin: context.input,
    stdout: messages,
    stderr: messages,
  });
  if (code !== 0) throw new Error(`pg_restore failed (exit ${code}): ${sqlstateOnly(messages.text)}`);
};
