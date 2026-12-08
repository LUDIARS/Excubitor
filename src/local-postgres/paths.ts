import { join } from 'node:path';
import { POSTGRES_RELEASE, type PostgresRelease } from './release.js';

/** Site override for the folder that holds binaries and data (tests, or a different drive). */
export const ROOT_ENV = 'EXCUBITOR_PG_LOCAL_ROOT';

export interface PgLocalPaths {
  /** `%ProgramData%\LUDIARS\pg-local`: outside every repository, so its ACL can be locked down. */
  root: string;
  /** `<root>\bin\<version>`: the extracted zip. */
  installDir: string;
  /** `<installDir>\pgsql\bin`. */
  binDir: string;
  /** `<root>\data`: the cluster, with the server log in `log\`. */
  dataDir: string;
}

export function pgLocalPaths(env: NodeJS.ProcessEnv = process.env, release: PostgresRelease = POSTGRES_RELEASE): PgLocalPaths {
  const programData = env.ProgramData ?? env.PROGRAMDATA ?? 'C:\\ProgramData';
  const root = env[ROOT_ENV] ?? join(programData, 'LUDIARS', 'pg-local');
  const installDir = join(root, 'bin', release.version);
  return { root, installDir, binDir: join(installDir, release.binDir), dataDir: join(root, 'data') };
}

/** Catalog code of the local control DB; its `port` is the only source of the port number. */
export const PG_LOCAL_CODE = 'pg-local';
