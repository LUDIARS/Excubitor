import { homedir } from 'node:os';
import { join } from 'node:path';
import { pgLocalPaths } from '../local-postgres/paths.js';

/** Site override for the folder that holds the test cluster (tests, or a different drive). */
export const ROOT_ENV = 'EXCUBITOR_PG_TEST_ROOT';

/** Catalog code of the test Postgres; its `port` is the only source of the port number. */
export const PG_TEST_CODE = 'pg-test';

/** Topology env Excubitor injects from the catalog (`<CODE>_PORT`). */
export const PORT_ENV = 'PG_TEST_PORT';

export interface PgTestPaths {
  /** `%LOCALAPPDATA%\LUDIARS\pg-test`: per OS user, outside every repository, private ACL. */
  root: string;
  /** `<root>\data`: the cluster. Removed and created again on every start. */
  dataDir: string;
  /** The pinned binaries installed for pg-local (`npm run local-postgres -- install`); the same release. */
  binDir: string;
}

/**
 * The test cluster shares the pinned binaries with pg-local, never its data, port or
 * passwords (a separate cluster, spec/feature/test-clusters.md).
 */
export function pgTestPaths(env: NodeJS.ProcessEnv = process.env): PgTestPaths {
  const localAppData = env.LOCALAPPDATA ?? join(homedir(), 'AppData', 'Local');
  const root = env[ROOT_ENV] ?? join(localAppData, 'LUDIARS', 'pg-test');
  return { root, dataDir: join(root, 'data'), binDir: pgLocalPaths(env).binDir };
}

/** Reads the catalog port Excubitor passes as PG_TEST_PORT. */
export function portFromEnv(env: NodeJS.ProcessEnv = process.env): number {
  const port = Number(env[PORT_ENV]);
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error(`${PORT_ENV} is not set; start this from Excubitor (catalog ${PG_TEST_CODE})`);
  return port;
}
