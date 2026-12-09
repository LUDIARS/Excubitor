import { spawn, type ChildProcess } from 'node:child_process';
import { access } from 'node:fs/promises';
import { join } from 'node:path';
import type { Writable } from 'node:stream';
import { generatePassword } from '../local-postgres/credentials.js';
import { programEnv, runInitdb, runPsqlScript } from '../local-postgres/runners.js';
import { ensurePrivateDir } from '../secret-launcher/private-dir.js';
import { tcpReady } from '../secret-launcher/readiness.js';
import { writeTestClusterConfig } from './config.js';
import { clearPreviousCluster, pgCtlStop } from './leftovers.js';
import type { PgTestPaths } from './paths.js';
import { VERIFIER_ENTRY, assertVerifier, testRoleScript } from './role.js';

const TOOLS = ['postgres.exe', 'initdb.exe', 'pg_ctl.exe', 'psql.exe'];
const LAUNCHER_NAME = 'pg-test';

export interface PgTestStartOptions {
  paths: PgTestPaths;
  /** From the catalog (pg-test). */
  port: number;
  /** Env Excubitor gave the service; only VERIFIER_ENTRY and the Windows basics are used. */
  env?: NodeJS.ProcessEnv;
  /** Secret launcher folder override (tests); initdb and psql get sub folders. */
  secretDir?: string;
  readyTimeoutMs?: number;
  stdout?: Writable;
  stderr?: Writable;
}

export interface PgTestServer {
  child: ChildProcess;
  exited: Promise<{ code: number | null; signal: NodeJS.Signals | null }>;
  /** Clean shutdown (pg_ctl stop -m fast); kills the postmaster if that fails. */
  stop: () => Promise<void>;
}

async function assertInstalled(binDir: string): Promise<void> {
  for (const tool of TOOLS) {
    try {
      await access(join(binDir, tool));
    } catch {
      throw new Error('PostgreSQL is not installed; run `npm run local-postgres -- install` first (pg-test uses the same pinned binaries)');
    }
  }
}

function waitForExit(child: ChildProcess): Promise<{ code: number | null; signal: NodeJS.Signals | null }> {
  return new Promise((resolve, reject) => {
    child.once('error', (error: NodeJS.ErrnoException) => reject(new Error(`could not start postgres: ${error.code ?? 'spawn error'}`)));
    child.once('close', (code, signal) => resolve({ code, signal }));
  });
}

async function waitReady(port: number, exited: Promise<unknown>, timeoutMs: number): Promise<void> {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), timeoutMs);
  try {
    const early = exited.then(() => { throw new Error('postgres exited before it accepted connections'); });
    await Promise.race([tcpReady({ port })({ signal: controller.signal }), early]);
    if (controller.signal.aborted) throw new Error(`postgres did not accept connections within ${timeoutMs} ms`);
  } finally {
    clearTimeout(timer);
    controller.abort();
  }
}

/**
 * Starts the test cluster from nothing: ends a leftover server of this data folder,
 * removes the folder, runs initdb with a superuser password made for this start only,
 * writes the settings, starts postgres, and creates the CREATEDB-only test role from
 * the verifier in Vault. The superuser password is never stored anywhere: after this
 * function returns nobody can log in as a superuser.
 *
 * @implements SPEC-EX-TEST-CLUSTERS
 */
export async function startPgTest(options: PgTestStartOptions): Promise<PgTestServer> {
  const { paths, port, env = process.env, readyTimeoutMs = 60_000 } = options;
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error('the port must come from the catalog (pg-test)');
  await assertInstalled(paths.binDir);
  const verifier = assertVerifier(env[VERIFIER_ENTRY]);
  await ensurePrivateDir(paths.root);
  await clearPreviousCluster(paths.binDir, paths.dataDir, env);

  const launcher = (step: string) => ({
    binDir: paths.binDir,
    env,
    launcherName: LAUNCHER_NAME,
    secretDir: options.secretDir ? join(options.secretDir, step) : undefined,
  });
  let superuserPassword: string | undefined = generatePassword();
  await runInitdb({ ...launcher('initdb'), dataDir: paths.dataDir, password: superuserPassword });
  await writeTestClusterConfig(paths.dataDir, port);

  const child = spawn(join(paths.binDir, 'postgres.exe'), ['-D', paths.dataDir], {
    env: programEnv(env),
    stdio: ['ignore', 'pipe', 'pipe'],
    windowsHide: true,
  });
  child.stdout?.pipe(options.stdout ?? process.stdout, { end: false });
  child.stderr?.pipe(options.stderr ?? process.stderr, { end: false });
  const exited = waitForExit(child);
  exited.catch(() => {});
  const stop = async () => {
    if (child.exitCode !== null || child.signalCode !== null) return;
    if (!await pgCtlStop(paths.binDir, paths.dataDir, 'fast', env)) child.kill();
    await exited.catch(() => {});
  };
  try {
    await waitReady(port, exited, readyTimeoutMs);
    await runPsqlScript({ ...launcher('psql'), port, password: superuserPassword, script: testRoleScript(verifier), singleTransaction: true });
  } catch (error) {
    await stop();
    throw error;
  } finally {
    superuserPassword = undefined;
  }
  return { child, exited, stop };
}
