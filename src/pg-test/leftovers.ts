import { execFile } from 'node:child_process';
import { access, rm } from 'node:fs/promises';
import { join } from 'node:path';
import { promisify } from 'node:util';
import { programEnv } from '../local-postgres/runners.js';

const run = promisify(execFile);

async function exists(path: string): Promise<boolean> {
  try {
    await access(path);
    return true;
  } catch {
    return false;
  }
}

/** `pg_ctl stop` for the test cluster's data folder; false when nothing was running. */
export async function pgCtlStop(binDir: string, dataDir: string, mode: 'fast' | 'immediate', env: NodeJS.ProcessEnv = process.env): Promise<boolean> {
  try {
    await run(join(binDir, 'pg_ctl.exe'), ['stop', '-D', dataDir, '-m', mode, '-w', '-t', '30'], { env: programEnv(env), windowsHide: true });
    return true;
  } catch {
    return false;
  }
}

/**
 * Ends a test server left running by a wrapper that died alone (its postmaster.pid is
 * still in the data folder), then removes the data folder. pg_ctl checks that the pid
 * is a live postmaster of this folder, so another cluster is never touched.
 */
export async function clearPreviousCluster(binDir: string, dataDir: string, env: NodeJS.ProcessEnv = process.env): Promise<{ stopped: boolean }> {
  const stopped = await exists(join(dataDir, 'postmaster.pid')) ? await pgCtlStop(binDir, dataDir, 'immediate', env) : false;
  await rm(dataDir, { recursive: true, force: true, maxRetries: 10, retryDelay: 300 });
  return { stopped };
}
