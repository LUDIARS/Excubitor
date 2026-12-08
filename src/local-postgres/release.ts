/**
 * Pinned PostgreSQL release (EDB Windows x64 binaries zip) for the local control DB.
 * Bumping the version means updating version / asset / url / sha256 together after
 * re-measuring the asset digest (spec/feature/local-postgres.md). A new major version
 * also needs pg_upgrade and re-registering the Windows service.
 */
export interface PostgresRelease {
  version: string;
  major: number;
  asset: string;
  url: string;
  sha256: string;
  /** Zip entries extracted: the server and client tools only. */
  entries: readonly string[];
  binDir: string;
  tools: readonly string[];
}

export const POSTGRES_RELEASE: PostgresRelease = Object.freeze({
  version: '18.7-2',
  major: 18,
  asset: 'postgresql-18.7-2-windows-x64-binaries.zip',
  url: 'https://get.enterprisedb.com/postgresql/postgresql-18.7-2-windows-x64-binaries.zip',
  sha256: '74f3740a2e7844118857f297c2067d226f8f2b0652de96022ce54bb27cd60a79',
  // pgAdmin, StackBuilder, docs and headers are left out.
  entries: Object.freeze([
    'pgsql/bin',
    'pgsql/lib',
    'pgsql/share',
    'pgsql/server_license.txt',
    'pgsql/commandlinetools_3rd_party_licenses.txt',
  ]),
  binDir: 'pgsql/bin',
  tools: Object.freeze(['postgres.exe', 'initdb.exe', 'pg_ctl.exe', 'psql.exe', 'pg_dump.exe']),
});

/** Marker written after a verified extraction; its presence makes install a no-op. */
export const INSTALL_MARKER = '.postgres-install.json';
