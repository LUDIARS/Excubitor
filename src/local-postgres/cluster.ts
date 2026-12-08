import { access, readdir, readFile, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { INCLUDE_LINE, LUDIARS_CONF, buildClusterConfig } from './cluster-config.js';

const NOT_PERMITTED = new Set(['EPERM', 'EACCES']);

/** False only when the path is missing; a folder this user may not read (after provision) is an error. */
export async function exists(path: string): Promise<boolean> {
  try {
    await access(path);
    return true;
  } catch (error) {
    const code = (error as NodeJS.ErrnoException).code ?? '';
    if (NOT_PERMITTED.has(code)) throw new Error('the data folder is limited to the service account (provisioned); see spec/feature/local-postgres.md for changing settings after provision');
    return false;
  }
}

export const hasCluster = (dataDir: string) => exists(join(dataDir, 'PG_VERSION'));

/** Refuses to run initdb over a folder that holds files but no cluster. */
export async function assertEmptyOrMissing(dataDir: string): Promise<void> {
  if (await exists(dataDir) && (await readdir(dataDir)).length > 0) {
    throw new Error('the data folder is not empty and holds no cluster; refusing to initialize over it');
  }
}

/** Adds the include line to postgresql.conf once; it comes last, so ludiars.conf wins over the defaults. */
async function ensureInclude(dataDir: string): Promise<void> {
  const path = join(dataDir, 'postgresql.conf');
  const text = await readFile(path, 'utf8');
  if (text.split(/\r?\n/).some((line) => line.trim() === INCLUDE_LINE)) return;
  await writeFile(path, `${text.replace(/\s*$/, '\n')}\n${INCLUDE_LINE}\n`, 'utf8');
}

/**
 * (Re)writes ludiars.conf and pg_hba.conf from code and includes ludiars.conf.
 * After the admin provision step the data folder belongs to the service account and
 * this user can no longer write it.
 */
export async function writeClusterConfig(dataDir: string, port: number): Promise<void> {
  const { conf, hba } = buildClusterConfig(port);
  try {
    await writeFile(join(dataDir, LUDIARS_CONF), conf, 'utf8');
    await writeFile(join(dataDir, 'pg_hba.conf'), hba, 'utf8');
    await ensureInclude(dataDir);
  } catch (error) {
    if (NOT_PERMITTED.has((error as NodeJS.ErrnoException).code ?? '')) {
      throw new Error('the data folder is limited to the service account (provisioned); see spec/feature/local-postgres.md for changing settings after provision');
    }
    throw error;
  }
}
