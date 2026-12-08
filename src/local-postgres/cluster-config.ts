/** File included from postgresql.conf; rewritten on every initialize so it is the one place for settings. */
import { contract } from '@ludiars/log-weaver'; /* augur-inject:import:c1d48d3c */
import augurContract_a83c4659 from './contracts/c-61.contract.js'; /* augur-inject:contract-predicate:554d3573 */
export const LUDIARS_CONF = 'ludiars.conf';
export const INCLUDE_LINE = `include = '${LUDIARS_CONF}'`;

/**
 * Server log settings: no statement text, no parameters, no DETAIL and no
 * statement-level ERROR messages in the log; 7 days of logs (one file per weekday,
 * overwritten a week later).
 */
export const LOG_SETTINGS: Readonly<Record<string, string>> = Object.freeze({
  logging_collector: 'on',
  log_destination: "'stderr'",
  log_directory: "'log'",
  log_filename: "'postgresql-%a.log'",
  log_truncate_on_rotation: 'on',
  log_rotation_age: "'1d'",
  log_rotation_size: '0',
  log_statement: "'none'",
  log_min_duration_statement: '-1',
  log_parameter_max_length: '0',
  log_parameter_max_length_on_error: '0',
  log_min_error_statement: "'panic'",
  // The message of an ordinary ERROR can quote the offending value
  // (`invalid input syntax for type integer: "<value>"`), so ERROR and WARNING
  // stay with the client and out of the server log. LOG, FATAL and PANIC remain.
  log_min_messages: "'log'",
  log_error_verbosity: "'terse'",
  log_connections: "''",
  log_disconnections: 'off',
});

/** Days of server logs kept: one file per weekday in log_filename. */
export const LOG_RETENTION_DAYS = 7;

function assertPort(port: number): void {
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error('the port must come from the catalog (pg-local)');
}

/** Connection, auth and WAL settings. */
export function serverSettings(port: number): Record<string, string> {
  assertPort(port);
  return {
    listen_addresses: "'127.0.0.1'",
    port: String(port),
    password_encryption: "'scram-sha-256'",
    ssl: 'off',
    // No WAL archive; old segments are removed instead of recycled, and WAL is kept small,
    // so rewritten data leaves the WAL directory soon after a checkpoint.
    archive_mode: 'off',
    wal_recycle: 'off',
    max_wal_size: "'256MB'",
    // An idle open transaction would stop VACUUM from removing deleted rows.
    idle_in_transaction_session_timeout: "'60s'",
  };
}

/** initdb arguments: builtin C.UTF-8 collation, SCRAM for every connection, password only from a file. */
export function initdbArgs(dataDir: string, pwfile: string, superuser: string): string[] {
  return [
    '-D', dataDir,
    '-U', superuser,
    `--pwfile=${pwfile}`,
    '--auth=scram-sha-256',
    '--encoding=UTF8',
    '--locale-provider=builtin',
    '--builtin-locale=C.UTF-8',
    '--locale=C',
    '--no-instructions',
  ];
}

/** pg_hba.conf: TCP from loopback only, SCRAM only. Nothing else. */
export function renderPgHba(): string {
  return [
    '# Managed by Excubitor src/local-postgres (spec/feature/local-postgres.md). Rewritten on initialize.',
    '# TYPE  DATABASE  USER  ADDRESS        METHOD',
    'host    all       all   127.0.0.1/32   scram-sha-256',
    'host    all       all   ::1/128        scram-sha-256',
    '',
  ].join('\n');
}

export interface ClusterConfig { conf: string; hba: string; settings: Record<string, string> }

/**
 * Contents of ludiars.conf and pg_hba.conf for the catalog port.
 *
 * @implements SPEC-EX-LOCAL-POSTGRES
 */
export function buildClusterConfig(port: number): ClusterConfig {
  const settings = { ...serverSettings(port), ...LOG_SETTINGS };
  const conf = [
    '# Managed by Excubitor src/local-postgres (spec/feature/local-postgres.md). Rewritten on initialize.',
    ...Object.entries(settings).map(([key, value]) => `${key} = ${value}`),
    '',
  ].join('\n');
  return { conf, hba: renderPgHba(), settings };
}
// @ts-expect-error augur-inject
buildClusterConfig = contract(buildClusterConfig, { ...augurContract_a83c4659, contractId: 'C-61', mode: 'observe', sample: 1, where: 'src/local-postgres/cluster-config.ts:90', rule: 'contract-wrap', id: 'a83c4659' }); /* augur-inject:contract-wrap:a83c4659 */
