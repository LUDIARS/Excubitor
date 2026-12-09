/**
 * The few queries pg-backup runs itself (row counts, CREATE / RENAME / DROP DATABASE),
 * over postgres.js. Errors leave this module as SQLSTATE or a connection class only:
 * server messages can quote values, and the driver's can quote the connection.
 */
import postgres from 'postgres';
import { quoteQualified } from './names.js';

export interface Connection {
  port: number;
  role: string;
  password: string;
  database: string;
}

export interface SqlClient {
  query<T extends Record<string, unknown> = Record<string, unknown>>(text: string, params?: readonly (string | number)[]): Promise<T[]>;
  end(): Promise<void>;
}

export interface TableRows {
  /** `schema.table` */
  table: string;
  /** null: the rows were left out of the backup on purpose. */
  rows: number | null;
}

/** A read-only repeatable-read transaction whose snapshot is exported for pg_dump. */
export interface SnapshotSession {
  snapshot: string;
  /** Every user table with its row count in the snapshot; excluded tables (and their children) get null. */
  countRows(excluded: readonly string[]): Promise<TableRows[]>;
}

export type Connect = (connection: Connection) => Promise<SqlClient>;
export type WithSnapshot = <T>(connection: Connection, run: (session: SnapshotSession) => Promise<T>) => Promise<T>;

export function safeDbError(error: unknown): Error {
  const code = (error as { code?: unknown })?.code;
  if (typeof code === 'string' && /^[0-9A-Z]{5}$/.test(code)) {
    if (code === '28P01') return new Error('password authentication failed');
    return new Error(`SQLSTATE ${code}`);
  }
  if (typeof code === 'string' && /^(ECONNREFUSED|ECONNRESET|ETIMEDOUT|CONNECT_TIMEOUT|CONNECTION_CLOSED|CONNECTION_ENDED|CONNECTION_DESTROYED)$/.test(code)) {
    return new Error('could not connect');
  }
  return new Error('database operation failed');
}

function open(connection: Connection) {
  return postgres({
    host: '127.0.0.1',
    port: connection.port,
    user: connection.role,
    password: connection.password,
    database: connection.database,
    max: 1,
    prepare: false,
    idle_timeout: 0,
    connect_timeout: 10,
    onnotice: () => {},
    connection: { application_name: 'ludiars-pg-backup' },
  });
}

export const connect: Connect = async (connection) => {
  const sql = open(connection);
  return {
    async query<T extends Record<string, unknown>>(text: string, params: readonly (string | number)[] = []) {
      try {
        return [...await sql.unsafe(text, params as (string | number)[])] as unknown as T[];
      } catch (error) {
        throw safeDbError(error);
      }
    },
    end: () => sql.end({ timeout: 5 }),
  };
};

/** User tables, each marked when it or an ancestor (partition / inheritance parent) is excluded. */
export const TABLES_SQL = `
WITH RECURSIVE ancestors(relid, ancestor) AS (
  SELECT inhrelid, inhparent FROM pg_inherits
  UNION
  SELECT a.relid, i.inhparent FROM ancestors a JOIN pg_inherits i ON i.inhrelid = a.ancestor
)
SELECT n.nspname AS schema, c.relname AS name,
  (c.relname = ANY($1::text[]) OR EXISTS (
    SELECT 1 FROM ancestors a JOIN pg_class p ON p.oid = a.ancestor WHERE a.relid = c.oid AND p.relname = ANY($1::text[])
  )) AS excluded
FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace
WHERE c.relkind IN ('r', 'p')
  AND n.nspname NOT IN ('pg_catalog', 'information_schema')
  AND n.nspname NOT LIKE 'pg\\_toast%' AND n.nspname NOT LIKE 'pg\\_temp%'
ORDER BY 1, 2`;

/** Counts rows of each listed table; excluded ones are reported as null. */
export async function countTables(query: SqlClient['query'], excluded: readonly string[]): Promise<TableRows[]> {
  const tables = await query<{ schema: string; name: string; excluded: boolean }>(TABLES_SQL, [`{${excluded.join(',')}}`]);
  const result: TableRows[] = [];
  for (const table of tables) {
    const name = `${table.schema}.${table.name}`;
    if (table.excluded) {
      result.push({ table: name, rows: null });
      continue;
    }
    const [row] = await query<{ count: string }>(`SELECT count(*)::text AS count FROM ONLY ${quoteQualified(table.schema, table.name)}`);
    result.push({ table: name, rows: Number(row?.count ?? 0) });
  }
  return result;
}

export const withSnapshot: WithSnapshot = async (connection, run) => {
  const sql = open(connection);
  let failure: { error: unknown } | undefined;
  try {
    let result: Awaited<ReturnType<typeof run>> | undefined;
    await sql.begin('isolation level repeatable read read only', async (tx) => {
      const query: SqlClient['query'] = async <T extends Record<string, unknown>>(text: string, params: readonly (string | number)[] = []) => {
        try {
          return [...await tx.unsafe(text, params as (string | number)[])] as unknown as T[];
        } catch (error) {
          throw safeDbError(error);
        }
      };
      const [row] = await query<{ snapshot: string }>('SELECT pg_export_snapshot() AS snapshot');
      try {
        result = await run({ snapshot: row!.snapshot, countRows: (excluded) => countTables(query, excluded) });
      } catch (error) {
        failure = { error };
        throw error;
      }
    });
    return result as Awaited<ReturnType<typeof run>>;
  } catch (error) {
    // Errors of `run` (pg_dump, encryption, already safe) pass through; the driver's are reduced.
    throw failure ? failure.error : safeDbError(error);
  } finally {
    await sql.end({ timeout: 5 }).catch(() => {});
  }
};
