import { readFile, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { INCLUDE_LINE, LOG_SETTINGS, LUDIARS_CONF, renderPgHba, serverSettings } from '../local-postgres/cluster-config.js';

/** Shown by `SHOW cluster_name` and in the process titles; never used for pg-local. */
export const TEST_CLUSTER_NAME = 'ludiars-pg-test';

/**
 * Settings only the test cluster has. Its data is thrown away on every start, so
 * durability is traded for speed; nothing here would be acceptable for pg-local.
 */
export const TEST_SETTINGS: Readonly<Record<string, string>> = Object.freeze({
  cluster_name: `'${TEST_CLUSTER_NAME}'`,
  fsync: 'off',
  synchronous_commit: 'off',
  full_page_writes: 'off',
});

/**
 * ludiars.conf for the test cluster: the same connection, auth, WAL and log settings
 * as pg-local (loopback, SCRAM, no statement text / parameters / values in the log),
 * then the test-only settings.
 *
 * @implements SPEC-EX-TEST-CLUSTERS
 */
export function testClusterSettings(port: number): Record<string, string> {
  return { ...serverSettings(port), ...LOG_SETTINGS, ...TEST_SETTINGS };
}

export function renderTestConf(port: number): string {
  return [
    '# Managed by Excubitor src/pg-test (spec/feature/test-clusters.md). Rewritten on every start.',
    ...Object.entries(testClusterSettings(port)).map(([key, value]) => `${key} = ${value}`),
    '',
  ].join('\n');
}

/** Writes ludiars.conf and pg_hba.conf (loopback SCRAM only) and includes ludiars.conf last. */
export async function writeTestClusterConfig(dataDir: string, port: number): Promise<void> {
  await writeFile(join(dataDir, LUDIARS_CONF), renderTestConf(port), 'utf8');
  await writeFile(join(dataDir, 'pg_hba.conf'), renderPgHba(), 'utf8');
  const confPath = join(dataDir, 'postgresql.conf');
  const text = await readFile(confPath, 'utf8');
  if (!text.split(/\r?\n/).some((line) => line.trim() === INCLUDE_LINE)) {
    await writeFile(confPath, `${text.replace(/\s*$/, '\n')}\n${INCLUDE_LINE}\n`, 'utf8');
  }
}
