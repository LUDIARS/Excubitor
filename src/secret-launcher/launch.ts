import { spawn, type ChildProcess, type SpawnOptions } from 'node:child_process';
import type { Readable, Writable } from 'node:stream';
import { childEnv, readSecrets } from './env-secrets.js';
import { assertLaunchName, defaultSecretDir, ensurePrivateDir } from './private-dir.js';
import type { ReadyCheck } from './readiness.js';
import { createRedactor } from './redactor.js';
import { removeSecretFile, removeSecretFileSync, sweepLeftovers, writeSecretFile } from './secret-file.js';

/** One temporary file handed to the program; `key` names it in `args` / `extraEnv`. */
export interface SecretFileSpec {
  key: string;
  extension?: string;
  render: (secrets: Record<string, string>) => string;
}

export interface LaunchOptions {
  /** Lowercase name; also the folder under the secret directory root. */
  name: string;
  /** Env names holding the secrets. They are removed from the program's environment. */
  secretEnv: readonly string[];
  files: readonly SecretFileSpec[];
  command: string;
  /** Arguments; receives the file paths (never the values). */
  args: (paths: Record<string, string>) => string[];
  /** Non-secret env for the program that points at a file (e.g. PGPASSFILE). */
  extraEnv?: (paths: Record<string, string>) => Record<string, string>;
  /** `service`: delete the files once `ready` passes. `once`: delete them when the program exits. */
  mode?: 'service' | 'once';
  ready?: ReadyCheck;
  readyTimeoutMs?: number;
  env?: NodeJS.ProcessEnv;
  secretDir?: string;
  stdout?: Writable;
  stderr?: Writable;
  /** Data fed to the program's stdin (`once` only). The program is killed if the source fails. */
  stdin?: Readable;
  /**
   * Receives the program's stdout as raw bytes instead of `stdout` (`once` only), for a
   * program that writes data, not messages (pg_dump). Not redacted; the program is killed
   * if the destination fails. stderr is still redacted.
   */
  rawStdout?: Writable;
  spawnProcess?: (command: string, args: string[], options: SpawnOptions) => ChildProcess;
}

export interface OnceResult { code: number | null; signal: NodeJS.Signals | null; swept: { removed: number; failed: number } }
export interface ServiceResult {
  child: ChildProcess;
  exited: Promise<{ code: number | null; signal: NodeJS.Signals | null }>;
  stop: () => void;
  swept: { removed: number; failed: number };
}

const FILE_KEY = /^[a-z][a-z0-9-]{0,31}$/;

function killQuietly(child: ChildProcess | undefined): void {
  if (!child || child.exitCode !== null || child.signalCode !== null) return;
  try {
    child.kill();
  } catch {
    // Already gone.
  }
}

const startError = (error: NodeJS.ErrnoException) => new Error(`could not start: ${error.code ?? 'spawn error'}`);

function waitForClose(child: ChildProcess): Promise<{ code: number | null; signal: NodeJS.Signals | null }> {
  return new Promise((resolve, reject) => {
    child.once('error', (error) => reject(startError(error)));
    child.once('close', (code, signal) => resolve({ code, signal }));
  });
}

/** Resolves when the check passes; rejects on timeout, a spawn error or an early exit. */
async function waitUntilReady(child: ChildProcess, ready: ReadyCheck, timeoutMs: number): Promise<void> {
  const controller = new AbortController();
  let settled = false;
  let timer: NodeJS.Timeout | undefined;
  const failure = new Promise<never>((_, reject) => {
    timer = setTimeout(() => {
      controller.abort();
      reject(new Error(`not ready within ${timeoutMs} ms`));
    }, timeoutMs);
    child.once('error', (error) => reject(startError(error)));
    child.once('exit', (code) => {
      if (!settled) reject(new Error(`exited before it was ready (code ${code})`));
    });
  });
  failure.catch(() => {});
  try {
    await Promise.race([ready({ signal: controller.signal }), failure]);
    if (controller.signal.aborted) await failure;
  } finally {
    settled = true;
    clearTimeout(timer);
    controller.abort();
  }
}

/**
 * Starts a native program that needs secrets, without putting them on its command
 * line, in its environment or in logs:
 *
 * 1. sweep secret files left by an earlier launch that was killed,
 * 2. write each rendered file into a directory only this OS user can read,
 * 3. start the program with the files' paths (never the values) and without the secret env,
 * 4. delete the files once the program is ready (`service`) or has exited (`once`),
 *    and also when anything fails. A file that cannot be deleted is an error.
 *
 * The program's stdout/stderr pass through a redactor that masks the secret values.
 *
 * @implements SPEC-EX-SECRET-LAUNCHER
 */
export async function launchWithSecretFiles(options: LaunchOptions & { mode: 'once' }): Promise<OnceResult>;
export async function launchWithSecretFiles(options: LaunchOptions): Promise<ServiceResult>;
export async function launchWithSecretFiles(options: LaunchOptions): Promise<OnceResult | ServiceResult> {
  const {
    name, secretEnv, files, command, args, extraEnv,
    mode = 'service', ready, readyTimeoutMs = 60_000,
    env = process.env, stdout = process.stdout, stderr = process.stderr, spawnProcess = spawn,
  } = options;
  assertLaunchName(name);
  if (mode !== 'service' && mode !== 'once') throw new Error("mode must be 'service' or 'once'");
  if (mode === 'service' && typeof ready !== 'function') throw new Error('service mode needs a ready check');
  if (mode !== 'once' && (options.stdin || options.rawStdout)) throw new Error('stdin / rawStdout need once mode');
  if (files.length === 0 || new Set(files.map((file) => file.key)).size !== files.length || files.some((file) => !FILE_KEY.test(file.key))) {
    throw new Error('files need unique lowercase keys');
  }
  const secrets = readSecrets(env, secretEnv);
  const redactor = createRedactor(Object.values(secrets));
  const say = (message: string) => stderr.write(`[${name}] ${redactor.redact(message)}\n`);
  const fail = (error: unknown) => new Error(redactor.redact(error instanceof Error ? error.message : String(error)));

  const dir = await ensurePrivateDir(options.secretDir ?? defaultSecretDir(name, env));
  const swept = await sweepLeftovers(dir);
  if (swept.removed) say(`removed ${swept.removed} secret file(s) left by an earlier launch`);
  if (swept.failed) throw new Error(`${swept.failed} secret file(s) left by an earlier launch could not be removed`);

  let contents: string[];
  try {
    contents = files.map((file) => file.render(secrets));
  } catch (error) {
    throw fail(error);
  }
  const paths: Record<string, string> = {};
  const written: string[] = [];
  const backstop = () => written.forEach(removeSecretFileSync);
  process.once('exit', backstop);

  let child: ChildProcess | undefined;
  let outcome: Omit<OnceResult, 'swept'> | Omit<ServiceResult, 'swept'> | undefined;
  let error: Error | undefined;
  try {
    for (const [index, file] of files.entries()) {
      const path = await writeSecretFile(dir, contents[index] ?? '', file.extension ?? '');
      written.push(path);
      paths[file.key] = path;
    }
    child = spawnProcess(command, args(paths), {
      env: { ...childEnv(env, secretEnv), ...extraEnv?.(paths) },
      stdio: [options.stdin ? 'pipe' : 'ignore', 'pipe', 'pipe'],
      windowsHide: true,
    });
    const started = child;
    if (options.rawStdout) {
      options.rawStdout.once('error', () => killQuietly(started));
      child.stdout?.pipe(options.rawStdout);
    } else {
      child.stdout?.pipe(redactor.stream()).pipe(stdout, { end: false });
    }
    if (options.stdin) {
      // The program may exit before reading everything (an error); that is reported by its exit code.
      child.stdin?.on('error', () => {});
      options.stdin.once('error', () => killQuietly(started));
      if (child.stdin) options.stdin.pipe(child.stdin);
    }
    child.stderr?.pipe(redactor.stream()).pipe(stderr, { end: false });
    if (mode === 'once') {
      outcome = await waitForClose(child);
    } else {
      const exited = waitForClose(child);
      exited.catch(() => {});
      await waitUntilReady(child, ready!, readyTimeoutMs);
      const running = child;
      outcome = { child: running, exited, stop: () => killQuietly(running) };
    }
  } catch (caught) {
    error = fail(caught);
    killQuietly(child);
  }

  let removedAll = true;
  for (const path of written) removedAll = (await removeSecretFile(path)) && removedAll;
  if (removedAll) process.removeListener('exit', backstop);
  else {
    killQuietly(child);
    say('a secret file could not be deleted; it will be removed on the next launch');
    throw error ?? new Error('secret file could not be deleted after launch');
  }
  if (error) throw error;
  say(mode === 'once' ? 'finished; secret files deleted' : 'ready; secret files deleted');
  return { ...outcome!, swept } as OnceResult | ServiceResult;
}
