import { execFile } from 'node:child_process';
import { createHash } from 'node:crypto';
import { createReadStream, createWriteStream } from 'node:fs';
import { Readable } from 'node:stream';
import { pipeline } from 'node:stream/promises';
import type { ReadableStream as WebReadableStream } from 'node:stream/web';
import { promisify } from 'node:util';
import { system32 } from '../secret-launcher/system-tool.js';

const run = promisify(execFile);

/** Downloads url to dest (following redirects). The file is untrusted until its digest is checked. */
export async function downloadFile(url: string, dest: string): Promise<void> {
  const response = await fetch(url, { redirect: 'follow' });
  if (!response.ok || !response.body) throw new Error(`download failed: HTTP ${response.status}`);
  await pipeline(Readable.fromWeb(response.body as unknown as WebReadableStream), createWriteStream(dest));
}

export async function sha256File(file: string): Promise<string> {
  const hash = createHash('sha256');
  for await (const chunk of createReadStream(file)) hash.update(chunk as Buffer);
  return hash.digest('hex');
}

/**
 * Extracts only the given entries of a zip with the Windows bsdtar (System32\tar.exe,
 * named explicitly so a GNU tar earlier on PATH is not used).
 */
export async function extractZipEntries(archive: string, dest: string, entries: readonly string[]): Promise<void> {
  const tar = process.platform === 'win32' ? system32('tar.exe') : 'tar';
  await run(tar, ['-xf', archive, '-C', dest, ...entries], { windowsHide: true });
}
