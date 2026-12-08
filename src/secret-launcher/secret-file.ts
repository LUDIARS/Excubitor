import { randomBytes } from 'node:crypto';
import { closeSync, openSync, statSync, unlinkSync, writeSync } from 'node:fs';
import { open, readdir, stat, unlink } from 'node:fs/promises';
import { join } from 'node:path';

/** Every temporary secret file is named like this, so a sweep touches nothing else. */
const FILE_PATTERN = /^secret-[0-9a-f]{16}(?:\.[a-z0-9]{1,8})?$/;
const EXTENSION_PATTERN = /^\.[a-z0-9]{1,8}$/;
const RETRYABLE = new Set(['EBUSY', 'EPERM', 'EACCES']);

const codeOf = (error: unknown): string | undefined => (error as NodeJS.ErrnoException | null)?.code;
const sleep = (ms: number) => new Promise((done) => setTimeout(done, ms));

export function isSecretFileName(name: string): boolean {
  return FILE_PATTERN.test(name);
}

/** Writes content to a new, exclusively created file in dir and returns its path. */
export async function writeSecretFile(dir: string, content: string, extension = ''): Promise<string> {
  if (extension && !EXTENSION_PATTERN.test(extension)) throw new Error('invalid secret file extension');
  const path = join(dir, `secret-${randomBytes(8).toString('hex')}${extension}`);
  const handle = await open(path, 'wx', 0o600);
  try {
    await handle.writeFile(content, 'utf8');
  } finally {
    await handle.close();
  }
  return path;
}

async function overwriteWithZeros(path: string): Promise<void> {
  const { size } = await stat(path);
  const handle = await open(path, 'r+');
  try {
    if (size > 0) await handle.write(Buffer.alloc(size), 0, size, 0);
    await handle.sync();
  } finally {
    await handle.close();
  }
}

/**
 * Overwrites the file with zeros and deletes it, retrying while another process
 * (the launched program on Windows) still holds it open. Returns true once gone.
 * Zero-filling is best effort: old blocks the file system keeps are covered only by disk encryption.
 */
export async function removeSecretFile(path: string, { attempts = 25, delayMs = 200 } = {}): Promise<boolean> {
  for (let attempt = 1; ; attempt += 1) {
    try {
      await overwriteWithZeros(path).catch((error: unknown) => {
        if (codeOf(error) === 'ENOENT') throw error;
      });
      await unlink(path);
      return true;
    } catch (error) {
      if (codeOf(error) === 'ENOENT') return true;
      if (!RETRYABLE.has(codeOf(error) ?? '') || attempt >= attempts) return false;
      await sleep(delayMs);
    }
  }
}

/** Synchronous last-resort removal for process 'exit' handlers. Never throws. */
export function removeSecretFileSync(path: string): void {
  try {
    const { size } = statSync(path);
    const fd = openSync(path, 'r+');
    try {
      if (size > 0) writeSync(fd, Buffer.alloc(size), 0, size, 0);
    } finally {
      closeSync(fd);
    }
  } catch {
    // Fall through to unlink; the next launch's sweep removes what is left.
  }
  try {
    unlinkSync(path);
  } catch {
    // Left for the next launch's sweep.
  }
}

/**
 * Removes secret files left by an earlier launch that was killed before it could
 * clean up (Windows services are stopped with a forced kill). Only files named
 * by writeSecretFile are touched.
 */
export async function sweepLeftovers(dir: string): Promise<{ removed: number; failed: number }> {
  let removed = 0;
  let failed = 0;
  for (const name of await readdir(dir)) {
    if (!isSecretFileName(name)) continue;
    if (await removeSecretFile(join(dir, name))) removed += 1;
    else failed += 1;
  }
  return { removed, failed };
}
