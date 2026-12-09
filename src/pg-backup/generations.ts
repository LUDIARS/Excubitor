/**
 * Generation folders: `<generations>\<stamp>\` with `<db>.dump.enc` per database and
 * `manifest.json` written last (a folder without it failed and holds `failed.json`).
 * Generations are removed by age only, counted from the stamp, whether they
 * succeeded or not, so a run of failures never keeps an old one alive.
 */
import { readdir, readFile, rm, writeFile, rename } from 'node:fs/promises';
import { join } from 'node:path';
import { parseStamp } from './names.js';
import type { TableRows } from './sql.js';

export const MANIFEST_FILE = 'manifest.json';
export const FAILED_FILE = 'failed.json';
export const DAY_MS = 24 * 60 * 60 * 1000;

export interface DatabaseManifest {
  name: string;
  file: string;
  bytes: number;
  /** SHA-256 of the encrypted file. */
  sha256: string;
  excluded: string[];
  /** Table names and row counts in the dump's snapshot (no values). */
  tables: TableRows[];
}

export interface Manifest {
  format: 1;
  stamp: string;
  createdAt: string;
  keyId: string;
  retentionDays: number;
  databases: DatabaseManifest[];
}

export interface GenerationInfo {
  stamp: string;
  createdAt: string;
  state: 'complete' | 'failed' | 'incomplete';
  keyId: string | null;
  databases: { name: string; bytes: number }[];
  /** Short reason of a failed run (no values). */
  error?: string;
}

export function dumpFileName(database: string): string {
  return `${database}.dump.enc`;
}

async function readJson<T>(path: string): Promise<T | undefined> {
  try {
    return JSON.parse(await readFile(path, 'utf8')) as T;
  } catch {
    return undefined;
  }
}

/** Writes JSON through a temporary name so a reader never sees half a file. */
export async function writeJsonAtomic(path: string, value: unknown): Promise<void> {
  const temporary = `${path}.partial`;
  await writeFile(temporary, `${JSON.stringify(value, null, 2)}\n`, 'utf8');
  await rename(temporary, path);
}

export async function readManifest(generationsDir: string, stamp: string): Promise<Manifest | undefined> {
  if (!parseStamp(stamp)) return undefined;
  return readJson<Manifest>(join(generationsDir, stamp, MANIFEST_FILE));
}

/** Newest first. Folders whose name is not a stamp are left alone and not listed. */
export async function listGenerations(generationsDir: string): Promise<GenerationInfo[]> {
  let names: string[];
  try {
    names = await readdir(generationsDir);
  } catch {
    return [];
  }
  const result: GenerationInfo[] = [];
  for (const stamp of names.filter((name) => parseStamp(name)).sort().reverse()) {
    const manifest = await readManifest(generationsDir, stamp);
    const createdAt = parseStamp(stamp)!.toISOString();
    if (manifest) {
      result.push({ stamp, createdAt, state: 'complete', keyId: manifest.keyId, databases: manifest.databases.map((db) => ({ name: db.name, bytes: db.bytes })) });
      continue;
    }
    const failed = await readJson<{ error?: string }>(join(generationsDir, stamp, FAILED_FILE));
    result.push({ stamp, createdAt, state: failed ? 'failed' : 'incomplete', keyId: null, databases: [], ...(failed?.error ? { error: failed.error } : {}) });
  }
  return result;
}

export interface PruneResult {
  removed: string[];
  /** Folders that could not be removed now (a file in use); retried on the next prune. */
  failed: string[];
}

/**
 * Removes every generation older than `retentionDays`, complete or not. The newest
 * generation is not kept specially: age is the only rule (design §4.3).
 */
export async function pruneGenerations(generationsDir: string, retentionDays: number, now: Date = new Date()): Promise<PruneResult> {
  const cutoff = now.getTime() - retentionDays * DAY_MS;
  const result: PruneResult = { removed: [], failed: [] };
  let names: string[];
  try {
    names = await readdir(generationsDir);
  } catch {
    return result;
  }
  for (const stamp of names) {
    const at = parseStamp(stamp);
    if (!at || at.getTime() > cutoff) continue;
    try {
      await rm(join(generationsDir, stamp), { recursive: true, force: true, maxRetries: 3 });
      result.removed.push(stamp);
    } catch {
      result.failed.push(stamp);
    }
  }
  return result;
}
