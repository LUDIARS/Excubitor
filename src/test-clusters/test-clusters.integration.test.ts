/**
 * Runs the real test clusters on throwaway ports and folders, through the same start
 * paths as catalog pg-test / garnet-test, and drives the shared test tool
 * (packages/test-db) against them from vitest and from node:test.
 * Set PG_TEST_BIN_DIR to an installed `pgsql/bin` (`npm run local-postgres -- install`)
 * and GARNET_APP_TEST_ROOT to a root where `npm run garnet-app -- install` ran; skipped
 * otherwise (like the pg-local and garnet-app integration tests). Never touches a
 * running pg-local, garnet-app, pg-test or garnet-test.
 */
import { execFile, execFileSync } from 'node:child_process';
import { mkdtemp, readdir, rm } from 'node:fs/promises';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { Writable } from 'node:stream';
import { promisify } from 'node:util';
import { Redis } from 'ioredis';
import postgres from 'postgres';
import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import { createKeyPrefix, createTestDatabase, ensureTemplate, sweepStaleDatabases } from '../../packages/test-db/src/index.js';
import { hashesJson, kvsUrl } from '../garnet-app/acl.js';
import { startGarnet } from '../garnet-app/server.js';
import { garnetTestPaths } from '../garnet-test/paths.js';
import { TEST_HASHES_ENTRY, TEST_INSTANCE } from '../garnet-test/users.js';
import { databaseUrl, generatePassword } from '../local-postgres/credentials.js';
import { programEnv } from '../local-postgres/runners.js';
import { scramVerifier } from '../local-postgres/scram.js';
import { TEST_CLUSTER_NAME } from '../pg-test/config.js';
import type { PgTestPaths } from '../pg-test/paths.js';
import { VERIFIER_ENTRY } from '../pg-test/role.js';
import { startPgTest, type PgTestServer } from '../pg-test/server.js';
import type { ServiceResult } from '../secret-launcher/launch.js';
import { system32 } from '../secret-launcher/system-tool.js';

const PG_BIN = process.env.PG_TEST_BIN_DIR;
const GARNET_ROOT = process.env.GARNET_APP_TEST_ROOT;
const REPO = join(__dirname, '..', '..');
const FIXTURES = join(REPO, 'packages', 'test-db', 'test', 'fixtures');
const run = promisify(execFile);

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

function sink() {
  const chunks: string[] = [];
  return { stream: new Writable({ write(chunk, _enc, done) { chunks.push(String(chunk)); done(); } }), text: () => chunks.join('') };
}

/** Pids of processes whose command line contains the value (read the way any local process can). */
function pidsWithInCommandLine(value: string): string {
  const script = 'Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -and $_.CommandLine.Contains($env:PROBE_VALUE) } | ForEach-Object { $_.ProcessId }';
  return execFileSync(system32('WindowsPowerShell\\v1.0\\powershell.exe'), ['-NoProfile', '-NonInteractive', '-Command', script], {
    env: { ...process.env, PROBE_VALUE: value }, encoding: 'utf8', windowsHide: true,
  }).trim();
}

async function sqlState(promise: Promise<unknown>): Promise<string> {
  try {
    await promise;
    return 'ok';
  } catch (error) {
    return (error as { code?: string }).code ?? 'error';
  }
}

/** Runs a fixture in a child process with only the given test env on top of the basics. */
async function runFixture(command: string[], env: Record<string, string>): Promise<{ code: number; output: string }> {
  try {
    const { stdout, stderr } = await run(process.execPath, command, { cwd: REPO, env: { ...programEnv(process.env), ...env }, windowsHide: true, timeout: 180_000 });
    return { code: 0, output: stdout + stderr };
  } catch (error) {
    const failed = error as { code?: number; stdout?: string; stderr?: string };
    return { code: typeof failed.code === 'number' ? failed.code : 1, output: `${failed.stdout ?? ''}${failed.stderr ?? ''}` };
  }
}

describe.skipIf(!PG_BIN || !GARNET_ROOT || process.platform !== 'win32')('test clusters (real Postgres and Garnet)', () => {
  let work: string;
  let pgPaths: PgTestPaths;
  let pgPort: number;
  let kvsPort: number;
  let pg: PgTestServer | undefined;
  let garnet: ServiceResult | undefined;
  const pgPassword = generatePassword();
  const kvsPassword = generatePassword();
  const verifier = scramVerifier(pgPassword);
  const hashes = hashesJson({ ludiars_test: kvsPassword }, TEST_INSTANCE.users);
  let dbUrl: string;
  let redisUrl: string;
  const pgOutput = sink();
  const garnetOutput = sink();
  let testEnv: Record<string, string>;

  const startPg = () => startPgTest({
    paths: pgPaths, port: pgPort, env: { ...programEnv(process.env), [VERIFIER_ENTRY]: verifier },
    secretDir: join(work, 'secret-pg'), stdout: pgOutput.stream, stderr: pgOutput.stream,
  });

  beforeAll(async () => {
    work = await mkdtemp(join(tmpdir(), 'ex-test-clusters-it-'));
    pgPaths = { root: join(work, 'pg'), dataDir: join(work, 'pg', 'data'), binDir: PG_BIN! };
    [pgPort, kvsPort] = [await freePort(), await freePort()];
    pg = await startPg();
    const garnetPaths = garnetTestPaths({ ...process.env, EXCUBITOR_GARNET_APP_ROOT: GARNET_ROOT, EXCUBITOR_GARNET_TEST_ROOT: join(work, 'garnet') });
    garnet = await startGarnet({
      paths: garnetPaths, port: kvsPort, env: { ...programEnv(process.env), [TEST_HASHES_ENTRY]: hashes },
      secretDir: join(work, 'secret-garnet'), stdout: garnetOutput.stream, stderr: garnetOutput.stream,
    }, TEST_INSTANCE);
    dbUrl = databaseUrl('ludiars_test', pgPassword, pgPort, 'postgres');
    redisUrl = kvsUrl('ludiars_test', kvsPassword, kvsPort);
    testEnv = { TEST_DATABASE_URL: dbUrl, TEST_KVS_URL: redisUrl };
  }, 180_000);

  afterAll(async () => {
    await pg?.stop();
    garnet?.stop();
    await garnet?.exited.catch(() => {});
    await rm(work, { recursive: true, force: true, maxRetries: 10, retryDelay: 500 });
  }, 60_000);

  it('the test role can create databases and nothing more', async () => {
    const sql = postgres(dbUrl, { max: 1, onnotice: () => {} });
    try {
      const [role] = await sql`SELECT rolsuper, rolcreatedb, rolcreaterole, rolreplication, rolbypassrls FROM pg_roles WHERE rolname = current_user`;
      expect(role).toEqual({ rolsuper: false, rolcreatedb: true, rolcreaterole: false, rolreplication: false, rolbypassrls: false });
      const [members] = await sql`SELECT count(*)::int AS n FROM pg_auth_members m JOIN pg_roles r ON r.oid = m.member WHERE r.rolname = current_user`;
      expect(members!.n).toBe(0);
      expect(await sqlState(sql`SELECT pg_read_file('postgresql.conf')`)).toBe('42501');
      expect(await sqlState(sql.unsafe("COPY (SELECT 1) TO PROGRAM 'cmd /c echo x'"))).toBe('42501');
      expect(await sqlState(sql.unsafe('CREATE ROLE intruder LOGIN'))).toBe('42501');
      expect(await sqlState(sql.unsafe('ALTER ROLE ludiars_test SUPERUSER'))).toBe('42501');
      const settings = await sql`SELECT name, setting FROM pg_settings WHERE name IN ('cluster_name', 'fsync', 'listen_addresses', 'log_statement', 'log_min_error_statement')`;
      expect(Object.fromEntries(settings.map((row) => [row.name, row.setting]))).toEqual({
        cluster_name: TEST_CLUSTER_NAME, fsync: 'off', listen_addresses: '127.0.0.1', log_statement: 'none', log_min_error_statement: 'panic',
      });
    } finally {
      await sql.end();
    }
    const wrong = postgres(databaseUrl('ludiars_test', 'not-the-password-0123456789', pgPort, 'postgres'), { max: 1, onnotice: () => {} });
    expect(await sqlState(wrong`SELECT 1`)).toBe('28P01');
    await wrong.end();
  });

  it('no password, verifier or hash is on any command line, and no secret file is left', async () => {
    for (const value of [pgPassword, verifier, kvsPassword, hashes]) expect(pidsWithInCommandLine(value)).toBe('');
    expect(pgOutput.text()).not.toContain(pgPassword);
    for (const folder of ['secret-pg', 'secret-garnet']) {
      const left = await readdir(join(work, folder), { recursive: true, withFileTypes: true });
      expect(left.filter((entry) => entry.isFile())).toEqual([]);
    }
  });

  it('creates, copies from a template, drops and sweeps throwaway databases', async () => {
    const empty = await createTestDatabase({ env: testEnv });
    const sql = postgres(empty.url, { max: 1, onnotice: () => {} });
    const [db] = await sql`SELECT datlocprovider, datlocale FROM pg_database WHERE datname = current_database()`;
    expect(db).toEqual({ datlocprovider: 'b', datlocale: 'C.UTF-8' });
    await sql.end();

    let migrations = 0;
    const migrate = async (url: string) => {
      migrations += 1;
      const target = postgres(url, { max: 1, onnotice: () => {} });
      await target`CREATE TABLE items (id integer PRIMARY KEY)`;
      await target.end();
    };
    expect(await ensureTemplate({ env: testEnv, key: 'it_items', migrate })).toBe('tpl_it_items');
    expect(await ensureTemplate({ env: testEnv, key: 'it_items', migrate })).toBe('tpl_it_items');
    expect(migrations).toBe(1);
    const copy = await createTestDatabase({ env: testEnv, template: 'tpl_it_items' });
    const copied = postgres(copy.url, { max: 1, onnotice: () => {} });
    await copied`INSERT INTO items VALUES (1)`;
    // drop ends this open session (WITH (FORCE)).
    await copy.drop();
    await copied.end().catch(() => {});

    const admin = postgres(dbUrl, { max: 1, onnotice: () => {} });
    const names = async () => (await admin`SELECT datname FROM pg_database ORDER BY datname`).map((row) => row.datname as string);
    expect(await names()).toContain(empty.name);
    expect(await names()).not.toContain(copy.name);
    expect(await sweepStaleDatabases({ env: testEnv, now: Date.now() + 7 * 60 * 60 * 1000 })).toEqual([empty.name]);
    expect((await names()).filter((name) => name.startsWith('t_'))).toEqual([]);
    expect(await names()).toContain('tpl_it_items');
    await admin.end();
  });

  it('gives fresh key prefixes on the test KVS and removes only their own keys', async () => {
    const mine = await createKeyPrefix({ env: testEnv, namespace: 'it' });
    const other = await createKeyPrefix({ env: testEnv, namespace: 'it' });
    const redis = new Redis(redisUrl, { enableReadyCheck: false, lazyConnect: true, maxRetriesPerRequest: 0 });
    await redis.connect();
    for (let i = 0; i < 1200; i += 1) await redis.set(`${mine.prefix}${i}`, 'x', 'PX', 60_000);
    await redis.set(`${other.prefix}keep`, 'x', 'PX', 60_000);
    expect(await mine.cleanup()).toBe(1200);
    expect(await redis.exists(`${mine.prefix}0`)).toBe(0);
    expect(await redis.get(`${other.prefix}keep`)).toBe('x');
    await expect(redis.flushall()).rejects.toThrow(/NOPERM/);
    expect(await other.cleanup()).toBe(1);
    redis.disconnect();
  });

  it('works from node:test and fails (not skips) without the env', async () => {
    const env = { ...testEnv, FIXTURE_TEMPLATE_KEY: 'it_node_test' };
    const ok = await runFixture(['--test', '--test-reporter=spec', join(FIXTURES, 'node-test.fixture.mjs')], env);
    expect(ok.output).toMatch(/pass 2/);
    expect(ok.code).toBe(0);
    const missing = await runFixture(['--test', '--test-reporter=spec', join(FIXTURES, 'node-test.fixture.mjs')], { FIXTURE_TEMPLATE_KEY: 'it_node_test' });
    expect(missing.code).not.toBe(0);
    expect(missing.output).toContain('TEST_DATABASE_URL is not set');
    expect(missing.output).not.toMatch(/# skipped [1-9]/);
    await expectFixtureCleanedUp(ok.output);
  }, 240_000);

  it('works from vitest and fails (not skips) without the env', async () => {
    const vitest = [join(REPO, 'node_modules', 'vitest', 'vitest.mjs'), 'run', '--config', join(FIXTURES, 'vitest.fixture.config.mjs')];
    const ok = await runFixture(vitest, { ...testEnv, FIXTURE_TEMPLATE_KEY: 'it_vitest' });
    expect(ok.output).toMatch(/2 passed/);
    expect(ok.code).toBe(0);
    const missing = await runFixture(vitest, { FIXTURE_TEMPLATE_KEY: 'it_vitest' });
    expect(missing.code).not.toBe(0);
    expect(missing.output).toContain('TEST_DATABASE_URL is not set');
    // vitest lists the tests under a failed beforeAll as skipped, but the file and the run fail.
    expect(missing.output).toMatch(/Test Files .*1 failed/);
    await expectFixtureCleanedUp(ok.output);
  }, 240_000);

  async function expectFixtureCleanedUp(output: string): Promise<void> {
    const name = /FIXTURE_DB=(t_[0-9a-z_]+)/.exec(output)?.[1];
    const prefix = /FIXTURE_PREFIX=(test:[^\s]+:)/.exec(output)?.[1];
    expect(name).toBeTruthy();
    expect(prefix).toBeTruthy();
    const admin = postgres(dbUrl, { max: 1, onnotice: () => {} });
    expect(await admin`SELECT 1 FROM pg_database WHERE datname = ${name!}`).toHaveLength(0);
    await admin.end();
    const redis = new Redis(redisUrl, { enableReadyCheck: false, lazyConnect: true });
    await redis.connect();
    expect(await redis.exists(`${prefix}k`)).toBe(0);
    redis.disconnect();
  }

  it('starts from nothing again: the previous databases are gone and the role works', async () => {
    const kept = await createTestDatabase({ env: testEnv });
    await pg!.stop();
    pg = await startPg();
    const sql = postgres(dbUrl, { max: 1, onnotice: () => {} });
    const names = (await sql`SELECT datname FROM pg_database`).map((row) => row.datname as string);
    expect(names).not.toContain(kept.name);
    expect(names).not.toContain('tpl_it_items');
    await sql.end();
    expect(pidsWithInCommandLine(pgPassword)).toBe('');
  }, 120_000);
});
