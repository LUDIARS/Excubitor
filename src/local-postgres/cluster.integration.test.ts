/**
 * Runs the real initdb / postgres / psql in a throwaway folder (no administrator rights).
 * Set PG_TEST_BIN_DIR to an extracted `pgsql/bin` of the pinned release; skipped otherwise.
 */
import { execFile, spawn } from 'node:child_process';
import { mkdtemp, readdir, readFile, rm } from 'node:fs/promises';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { promisify } from 'node:util';
import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import { createKeyStore } from '../vault/keystore.js';
import { Vault } from '../vault/vault.js';
import { LocalPostgresSetup } from './setup.js';

const run = promisify(execFile);
const BIN = process.env.PG_TEST_BIN_DIR;

function freePort(): Promise<number> {
  return new Promise((resolve, reject) => {
    const server = createServer();
    server.once('error', reject);
    server.listen(0, '127.0.0.1', () => {
      const { port } = server.address() as { port: number };
      server.close(() => resolve(port));
    });
  });
}

function pgCtl(args: string[]): Promise<number | null> {
  // stdio ignored: the server inherits pipes otherwise and pg_ctl's caller never sees them close.
  return new Promise((resolve, reject) => {
    const child = spawn(join(BIN!, 'pg_ctl.exe'), args, { stdio: 'ignore', windowsHide: true });
    child.once('error', reject);
    child.once('exit', resolve);
  });
}

describe.skipIf(!BIN)('local Postgres with the real binaries', () => {
  let root: string;
  let port: number;
  let vault: Vault;
  let setup: LocalPostgresSetup;
  const dataDir = () => join(root, 'data');
  const secretDir = () => join(root, 'secret');

  async function psqlAs(role: string, password: string, database: string, sql: string): Promise<{ ok: boolean; out: string }> {
    try {
      const { stdout } = await run(join(BIN!, 'psql.exe'), ['-h', '127.0.0.1', '-p', String(port), '-U', role, '-d', database, '-X', '-A', '-t', '-w', '-v', 'ON_ERROR_STOP=1', '-c', sql], {
        env: { ...process.env, PGPASSWORD: password, PGCONNECT_TIMEOUT: '5' },
        windowsHide: true,
      });
      return { ok: true, out: stdout.trim() };
    } catch (error) {
      return { ok: false, out: String((error as { stderr?: string }).stderr ?? '') };
    }
  }

  beforeAll(async () => {
    root = await mkdtemp(join(tmpdir(), 'ex-pg-it-'));
    port = await freePort();
    vault = new Vault({ dir: join(root, 'vault'), keyStore: createKeyStore(join(root, 'vault'), 'linux') });
    setup = new LocalPostgresSetup({
      vault: () => vault,
      port: () => port,
      paths: { root, installDir: join(BIN!, '..', '..'), binDir: BIN!, dataDir: join(root, 'data') },
      secretDir: join(root, 'secret'),
    });
    expect(await setup.initialize()).toEqual({ status: 'initialized' });
    expect(await pgCtl(['start', '-D', dataDir(), '-w', '-t', '60'])).toBe(0);
  }, 180_000);

  afterAll(async () => {
    if (!root) return;
    await pgCtl(['stop', '-D', dataDir(), '-m', 'fast', '-w', '-t', '60']);
    await rm(root, { recursive: true, force: true });
  }, 120_000);

  it('applies the settings, roles, databases and generated passwords', async () => {
    await setup.applyRoles();
    const v = await vault.valuesOf([
      'PG_LOCAL_POSTGRES_PASSWORD', 'PG_LOCAL_CONCORDIA_APP_PASSWORD', 'PG_LOCAL_REVISOR_APP_PASSWORD',
      'PG_LOCAL_BACKUP_READER_PASSWORD', 'PG_LOCAL_DB_MAINTAINER_PASSWORD', 'CONCORDIA_DATABASE_URL',
    ]);
    const concordia = (sql: string, db = 'concordia') => psqlAs('concordia_app', v.PG_LOCAL_CONCORDIA_APP_PASSWORD!, db, sql);

    const shown = await concordia("SELECT current_setting('listen_addresses'), current_setting('password_encryption'), current_setting('wal_recycle'), current_setting('log_statement'), current_setting('log_min_error_statement'), current_setting('log_min_messages'), current_setting('log_parameter_max_length_on_error')");
    expect(shown.out).toBe('127.0.0.1|scram-sha-256|off|none|panic|log|0');
    const locale = await concordia("SELECT datlocprovider, datlocale, pg_encoding_to_char(encoding) FROM pg_database WHERE datname = 'concordia'");
    expect(locale.out).toBe('b|C.UTF-8|UTF8');

    expect((await concordia('CREATE TABLE notes (body text); INSERT INTO notes VALUES (1)')).ok).toBe(true);
    expect((await concordia('SELECT 1', 'revisor')).ok).toBe(false);
    expect((await concordia('CHECKPOINT')).ok).toBe(false);

    const backup = (sql: string) => psqlAs('backup_reader', v.PG_LOCAL_BACKUP_READER_PASSWORD!, 'concordia', sql);
    expect((await backup('SELECT count(*) FROM notes')).out).toBe('1');
    expect((await backup('INSERT INTO notes VALUES (2)')).ok).toBe(false);
    expect((await psqlAs('db_maintainer', v.PG_LOCAL_DB_MAINTAINER_PASSWORD!, 'postgres', 'CHECKPOINT')).ok).toBe(true);
    expect((await psqlAs('db_maintainer', v.PG_LOCAL_DB_MAINTAINER_PASSWORD!, 'concordia', 'SELECT 1')).ok).toBe(false);
    expect((await psqlAs('revisor_app', v.PG_LOCAL_REVISOR_APP_PASSWORD!, 'revisor', 'SELECT 1')).ok).toBe(true);
    expect(v.CONCORDIA_DATABASE_URL).toBe(`postgres://concordia_app:${v.PG_LOCAL_CONCORDIA_APP_PASSWORD}@127.0.0.1:${port}/concordia`);

    // A failing statement that quotes a value: the value must stay out of the server log.
    expect((await concordia("SELECT 'leak-canary-7f3a'::int")).ok).toBe(false);
  }, 120_000);

  it('rotates passwords, the superuser included', async () => {
    const before = await vault.valuesOf(['PG_LOCAL_CONCORDIA_APP_PASSWORD', 'PG_LOCAL_POSTGRES_PASSWORD']);
    const result = await setup.applyRoles({ rotate: ['concordia_app', 'postgres'] });
    expect(result.restart).toEqual(['concordia']);
    const after = await vault.valuesOf(['PG_LOCAL_CONCORDIA_APP_PASSWORD', 'PG_LOCAL_POSTGRES_PASSWORD']);
    expect((await psqlAs('concordia_app', before.PG_LOCAL_CONCORDIA_APP_PASSWORD!, 'concordia', 'SELECT 1')).ok).toBe(false);
    expect((await psqlAs('concordia_app', after.PG_LOCAL_CONCORDIA_APP_PASSWORD!, 'concordia', 'SELECT 1')).ok).toBe(true);
    expect((await psqlAs('postgres', before.PG_LOCAL_POSTGRES_PASSWORD!, 'postgres', 'SELECT 1')).ok).toBe(false);
    expect((await psqlAs('postgres', after.PG_LOCAL_POSTGRES_PASSWORD!, 'postgres', 'SELECT 1')).ok).toBe(true);
    // The structure step still works with the rotated superuser password.
    expect(await setup.applyRoles()).toEqual({ passwords_set: [], restart: [] });
  }, 120_000);

  it('leaves no secret file behind and no password or value in the server log', async () => {
    expect(await readdir(secretDir())).toEqual([]);
    const logs = await readdir(join(dataDir(), 'log'));
    const text = (await Promise.all(logs.map((file) => readFile(join(dataDir(), 'log', file), 'utf8')))).join('\n');
    expect(text.length).toBeGreaterThan(0);
    expect(text).not.toContain('leak-canary-7f3a');
    expect(text).not.toContain('SCRAM-SHA-256$');
    const status = await setup.status();
    const names = status.entries.map((entry) => entry.name);
    for (const value of Object.values(await vault.valuesOf(names))) {
      expect(text).not.toContain(value);
    }
  });
});
