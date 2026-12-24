/**
 * Restore records: one JSON file per restore, holding database names, the generation
 * and the state of each step. No values, no URLs.
 */
import { mkdir, readdir, readFile } from 'node:fs/promises';
import { join } from 'node:path';
import { writeJsonAtomic } from './generations.js';
import { ident } from './names.js';

export interface RestoreRecord {
  /** Also the name of the restored database before it is published. */
  id: string;
  database: string;
  generation: string;
  createdAt: string;
  state: 'restored' | 'published' | 'discarded';
  steps: { id: string; description: string; doneAt: string | null }[];
  /** Row counts of the restored database matched the generation's manifest. */
  countsMatched: boolean;
  /** A publish began to swap the databases. Without `publishedAt` it may have ended half-way: publish again finishes it. */
  swapStartedAt?: string;
  publishedAt?: string;
  /** Name the database in use before publishing was renamed to (dropped by discard or by age). */
  replaced?: string | null;
  replacedDroppedAt?: string;
  discardedAt?: string;
}

export async function saveRecord(dir: string, record: RestoreRecord): Promise<void> {
  await mkdir(dir, { recursive: true });
  await writeJsonAtomic(join(dir, `${ident(record.id)}.json`), record);
}

export async function loadRecord(dir: string, id: string): Promise<RestoreRecord> {
  try {
    return JSON.parse(await readFile(join(dir, `${ident(id)}.json`), 'utf8')) as RestoreRecord;
  } catch {
    throw new Error(`no restore ${id}`);
  }
}

export async function listRecords(dir: string): Promise<RestoreRecord[]> {
  let names: string[];
  try {
    names = await readdir(dir);
  } catch {
    return [];
  }
  const records: RestoreRecord[] = [];
  for (const name of names.filter((item) => /^[a-z0-9_]+\.json$/.test(item)).sort()) {
    try {
      records.push(JSON.parse(await readFile(join(dir, name), 'utf8')) as RestoreRecord);
    } catch {
      // A record being written; listed next time.
    }
  }
  return records;
}

/** Publishing is allowed only for a restored database whose every step is done. */
export function publishBlockers(record: RestoreRecord): string[] {
  if (record.state !== 'restored') return [`the restore is ${record.state}`];
  return [
    ...(record.countsMatched ? [] : ['the row counts did not match the backup']),
    ...record.steps.filter((step) => !step.doneAt).map((step) => `step ${step.id} is not done`),
  ];
}
