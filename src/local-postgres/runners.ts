import { Writable } from 'node:stream';
import { join } from 'node:path';
import { launchWithSecretFiles } from '../secret-launcher/launch.js';
import { initdbArgs } from './cluster-config.js';
import { pgpassLine } from './credentials.js';
import { SUPERUSER } from './roles.js';

/** Env names used only inside the launcher call; stripped from the program's env. */
const PASSWORD_ENV = 'PG_LOCAL_LAUNCH_PASSWORD';
const SCRIPT_ENV = 'PG_LOCAL_LAUNCH_SCRIPT';

export interface RunnerContext {
  binDir: string;
  /** Base env for the program (never holds a password). */
  env?: NodeJS.ProcessEnv;
  /** Secret launcher folder override (tests). */
  secretDir?: string;
  /**
   * Launcher name (its folder of temporary files). Another cluster (pg-test) uses its
   * own name, so sweeping leftovers never touches a file of a launch in progress here.
   */
  launcherName?: string;
}

/** Collects output in memory; the launcher has already replaced secret values with [REDACTED]. */
/** Only what Windows programs need; Excubitor's own env (which may hold other secrets) is not passed on. */
const PASSED_ENV = ['SystemRoot', 'SYSTEMROOT', 'windir', 'PATH', 'Path', 'TEMP', 'TMP', 'LOCALAPPDATA', 'USERPROFILE', 'HOME', 'ComSpec'];

export function programEnv(env: NodeJS.ProcessEnv = process.env): NodeJS.ProcessEnv {
  const picked: NodeJS.ProcessEnv = {};
  for (const name of PASSED_ENV) if (env[name] !== undefined) picked[name] = env[name];
  return picked;
}

class Collector extends Writable {
  text = '';
  override _write(chunk: Buffer | string, _encoding: BufferEncoding, done: () => void): void {
    if (this.text.length < 16_384) this.text += chunk.toString();
    done();
  }
}

/**
 * initdb with the superuser password in a launcher temporary file (`--pwfile`).
 * The password is never an argument or an inherited env variable.
 */
export async function runInitdb(context: RunnerContext & { dataDir: string; password: string }): Promise<void> {
  const output = new Collector();
  const { code } = await launchWithSecretFiles({
    name: context.launcherName ? `${context.launcherName}-initdb` : 'pg-local-initdb',
    mode: 'once',
    secretEnv: [PASSWORD_ENV],
    files: [{ key: 'pwfile', render: (secrets) => `${secrets[PASSWORD_ENV]}\n` }],
    command: join(context.binDir, 'initdb.exe'),
    args: (paths) => initdbArgs(context.dataDir, paths.pwfile!, SUPERUSER),
    env: { ...programEnv(context.env), [PASSWORD_ENV]: context.password },
    secretDir: context.secretDir,
    stdout: output,
    stderr: output,
  });
  if (code !== 0) throw new Error(`initdb failed (exit ${code}): ${output.text.trim().split(/\r?\n/).slice(-3).join(' / ')}`);
}

/**
 * Runs a psql script as the superuser. The password goes in a launcher pgpass file
 * (PGPASSFILE) and the script in a launcher file (`-f`); both are deleted when psql
 * exits. Errors are reported as SQLSTATE only (VERBOSITY=sqlstate), so no value or
 * statement text reaches Excubitor's log.
 */
export async function runPsqlScript(context: RunnerContext & {
  port: number;
  password: string;
  script: string;
  singleTransaction?: boolean;
  database?: string;
}): Promise<void> {
  const output = new Collector();
  const { code } = await launchWithSecretFiles({
    name: context.launcherName ? `${context.launcherName}-psql` : 'pg-local-psql',
    mode: 'once',
    secretEnv: [PASSWORD_ENV, SCRIPT_ENV],
    files: [
      { key: 'pgpass', extension: '.conf', render: (secrets) => pgpassLine(SUPERUSER, secrets[PASSWORD_ENV]!, context.port) },
      { key: 'script', extension: '.sql', render: (secrets) => secrets[SCRIPT_ENV]! },
    ],
    command: join(context.binDir, 'psql.exe'),
    args: (paths) => [
      '-h', '127.0.0.1', '-p', String(context.port), '-U', SUPERUSER, '-d', context.database ?? 'postgres',
      '-X', '-q', '-w', '-v', 'ON_ERROR_STOP=1', '-v', 'VERBOSITY=sqlstate',
      ...(context.singleTransaction ? ['-1'] : []),
      '-f', paths.script!,
    ],
    extraEnv: (paths) => ({ PGPASSFILE: paths.pgpass!, PGCONNECT_TIMEOUT: '10' }),
    env: { ...programEnv(context.env), [PASSWORD_ENV]: context.password, [SCRIPT_ENV]: context.script },
    secretDir: context.secretDir,
    stdout: output,
    stderr: output,
  });
  if (code !== 0) throw new Error(`psql failed (exit ${code}): ${sqlstateOnly(output.text)}`);
}

/** Keeps SQLSTATE codes and connection-level errors only; drops anything else psql printed. */
export function sqlstateOnly(text: string): string {
  const codes = [...text.matchAll(/ERROR:\s+([0-9A-Z]{5})\b/g)].map((m) => m[1]);
  if (codes.length > 0) return `SQLSTATE ${[...new Set(codes)].join(', ')}`;
  if (/password authentication failed/i.test(text)) return 'password authentication failed';
  if (/connection.*(refused|failed)|could not connect/i.test(text)) return 'could not connect';
  return 'see psql exit code';
}
