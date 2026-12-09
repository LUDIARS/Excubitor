import { homedir } from 'node:os';
import { join } from 'node:path';
import { pgLocalPaths } from '../local-postgres/paths.js';

/** Catalog code of the nightly backup job; Vault binds its key and the reader URL to it. */
export const PG_BACKUP_CODE = 'pg-backup';

/** Site override for the folder that holds the generations (tests, or a different drive). */
export const ROOT_ENV = 'EXCUBITOR_PG_BACKUP_ROOT';

export interface PgBackupPaths {
  /** `%LOCALAPPDATA%\LUDIARS\pg-backup`: per OS user, outside every repository, private ACL. */
  root: string;
  /** `<root>\generations\<stamp>\`: one folder per nightly run. */
  generationsDir: string;
  /** `<root>\restores\<id>.json`: restore records (database names and step state only). */
  restoresDir: string;
  /** `<root>\last-drill.json`: the result of the latest restore drill (table names and counts only). */
  drillFile: string;
  /** `<root>\backup.lock`: one backup at a time (the job and the API share the folder). */
  lockFile: string;
  /** pg_dump / pg_restore of the pinned release installed for pg-local. */
  binDir: string;
}

export function pgBackupPaths(env: NodeJS.ProcessEnv = process.env): PgBackupPaths {
  const localAppData = env.LOCALAPPDATA ?? join(homedir(), 'AppData', 'Local');
  const root = env[ROOT_ENV] ?? join(localAppData, 'LUDIARS', 'pg-backup');
  return {
    root,
    generationsDir: join(root, 'generations'),
    restoresDir: join(root, 'restores'),
    drillFile: join(root, 'last-drill.json'),
    lockFile: join(root, 'backup.lock'),
    binDir: pgLocalPaths(env).binDir,
  };
}
