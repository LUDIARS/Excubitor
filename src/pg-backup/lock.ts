import { open, readFile, rm } from 'node:fs/promises';

/** A lock older than this is taken over even if its process id is in use (ids are reused). */
const STALE_MS = 12 * 60 * 60 * 1000;

function alive(pid: number): boolean {
  try {
    process.kill(pid, 0);
    return true;
  } catch (error) {
    return (error as NodeJS.ErrnoException).code === 'EPERM';
  }
}

/**
 * One backup at a time across the job and the API (both write generations). The lock
 * file holds the owner's pid and start time; a lock whose process is gone, or that is
 * older than 12 hours, is taken over.
 */
export async function withLock<T>(path: string, run: () => Promise<T>, now: () => number = Date.now): Promise<T> {
  await acquire(path, now);
  try {
    return await run();
  } finally {
    await rm(path, { force: true });
  }
}

async function acquire(path: string, now: () => number): Promise<void> {
  for (let attempt = 0; attempt < 2; attempt += 1) {
    try {
      const handle = await open(path, 'wx');
      try {
        await handle.writeFile(JSON.stringify({ pid: process.pid, at: now() }));
      } finally {
        await handle.close();
      }
      return;
    } catch (error) {
      if ((error as NodeJS.ErrnoException).code !== 'EEXIST') throw error;
      const held = await readFile(path, 'utf8').then((text) => JSON.parse(text) as { pid?: number; at?: number }).catch(() => ({} as { pid?: number; at?: number }));
      const stale = typeof held.pid !== 'number' || !alive(held.pid) || typeof held.at !== 'number' || now() - held.at > STALE_MS;
      if (!stale || attempt > 0) break;
      await rm(path, { force: true });
    }
  }
  throw new Error('another backup is running');
}
