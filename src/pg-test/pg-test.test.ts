import { mkdir, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { afterEach, beforeEach, describe, expect, it } from 'vitest';
import { LOG_SETTINGS } from '../local-postgres/cluster-config.js';
import { pgLocalPaths } from '../local-postgres/paths.js';
import { scramVerifier } from '../local-postgres/scram.js';
import { TEST_CLUSTER_NAME, testClusterSettings, writeTestClusterConfig } from './config.js';
import { clearPreviousCluster } from './leftovers.js';
import { PG_TEST_CODE, pgTestPaths, portFromEnv } from './paths.js';
import { FORBIDDEN_MEMBERSHIPS, TEST_ROLE, VERIFIER_ENTRY, assertVerifier, testRoleScript } from './role.js';
import { startPgTest } from './server.js';

let dir: string;

beforeEach(async () => {
  dir = await mkdtemp(join(tmpdir(), 'ex-pg-test-'));
});

afterEach(async () => {
  await rm(dir, { recursive: true, force: true });
});

describe('paths', () => {
  it('keeps its own data folder and shares only the pinned binaries with pg-local', () => {
    const env = { LOCALAPPDATA: join(dir, 'local'), EXCUBITOR_PG_LOCAL_ROOT: join(dir, 'pg-local') };
    const paths = pgTestPaths(env);
    expect(paths.root).toBe(join(dir, 'local', 'LUDIARS', 'pg-test'));
    expect(paths.dataDir).toBe(join(paths.root, 'data'));
    expect(paths.binDir).toBe(pgLocalPaths(env).binDir);
    expect(paths.dataDir).not.toBe(pgLocalPaths(env).dataDir);
    expect(pgTestPaths({ ...env, EXCUBITOR_PG_TEST_ROOT: join(dir, 'x') }).dataDir).toBe(join(dir, 'x', 'data'));
  });

  it('reads the port only from the env Excubitor sets from the catalog', () => {
    expect(portFromEnv({ PG_TEST_PORT: '5434' })).toBe(5434);
    expect(() => portFromEnv({})).toThrow(new RegExp(PG_TEST_CODE));
    expect(() => portFromEnv({ PG_TEST_PORT: '70000' })).toThrow();
  });
});

describe('test role', () => {
  const verifier = scramVerifier('a-test-password-0123456789');

  it('creates a CREATEDB-only role from the verifier and closes the maintenance DB to PUBLIC', () => {
    const script = testRoleScript(verifier);
    expect(script).toContain(`CREATE ROLE ${TEST_ROLE} LOGIN CREATEDB NOSUPERUSER NOCREATEROLE NOREPLICATION NOBYPASSRLS INHERIT PASSWORD '${verifier}';`);
    expect(script).toContain('REVOKE CONNECT, TEMPORARY ON DATABASE postgres FROM PUBLIC;');
    expect(script).toContain(`GRANT CONNECT ON DATABASE postgres TO ${TEST_ROLE};`);
    for (const role of FORBIDDEN_MEMBERSHIPS) expect(script).not.toContain(role);
    expect(script).not.toMatch(/\bGRANT\s+pg_/);
  });

  it('accepts only a SCRAM-SHA-256 verifier, so a Vault value cannot carry SQL', () => {
    expect(assertVerifier(verifier)).toBe(verifier);
    for (const bad of [undefined, '', 'plain-password', `${verifier}'; DROP ROLE x; --`, verifier.replace('SCRAM-SHA-256', 'md5')]) {
      expect(() => assertVerifier(bad)).toThrow(new RegExp(VERIFIER_ENTRY));
    }
    expect(() => assertVerifier(`${verifier}'x`)).toThrow(/not a SCRAM/);
  });
});

describe('cluster settings', () => {
  it('keeps the pg-local connection and log settings and adds the test-only ones', () => {
    const settings = testClusterSettings(5434);
    expect(settings).toMatchObject({ listen_addresses: "'127.0.0.1'", port: '5434', password_encryption: "'scram-sha-256'", ssl: 'off' });
    expect(settings).toMatchObject(LOG_SETTINGS);
    expect(settings).toMatchObject({ cluster_name: `'${TEST_CLUSTER_NAME}'`, fsync: 'off', synchronous_commit: 'off', full_page_writes: 'off' });
    expect(() => testClusterSettings(0)).toThrow(/catalog/);
  });

  it('writes ludiars.conf, a loopback-only pg_hba and the include line once', async () => {
    await writeFile(join(dir, 'postgresql.conf'), '# defaults\n');
    await writeTestClusterConfig(dir, 5434);
    await writeTestClusterConfig(dir, 5434);
    const conf = await readFile(join(dir, 'postgresql.conf'), 'utf8');
    expect(conf.match(/include = 'ludiars.conf'/g)).toHaveLength(1);
    expect(await readFile(join(dir, 'ludiars.conf'), 'utf8')).toContain("cluster_name = 'ludiars-pg-test'");
    const hba = (await readFile(join(dir, 'pg_hba.conf'), 'utf8')).split('\n').filter((line) => line && !line.startsWith('#'));
    expect(hba).toEqual(['host    all       all   127.0.0.1/32   scram-sha-256', 'host    all       all   ::1/128        scram-sha-256']);
  });
});

describe('startPgTest preconditions', () => {
  it('refuses to start before the binaries are installed', async () => {
    const paths = { root: join(dir, 'root'), dataDir: join(dir, 'root', 'data'), binDir: join(dir, 'bin') };
    await expect(startPgTest({ paths, port: 5434, env: {} })).rejects.toThrow(/not installed/);
  });

  it('names the missing Vault entry and never touches the data folder without it', async () => {
    const binDir = join(dir, 'bin');
    await mkdir(binDir);
    for (const tool of ['postgres.exe', 'initdb.exe', 'pg_ctl.exe', 'psql.exe']) await writeFile(join(binDir, tool), '');
    const paths = { root: join(dir, 'root'), dataDir: join(dir, 'root', 'data'), binDir };
    await mkdir(paths.dataDir, { recursive: true });
    await writeFile(join(paths.dataDir, 'keep'), 'x');
    await expect(startPgTest({ paths, port: 5434, env: {} })).rejects.toThrow(new RegExp(VERIFIER_ENTRY));
    expect(await readFile(join(paths.dataDir, 'keep'), 'utf8')).toBe('x');
  });

  it('throws the previous data away (no server running, so nothing to stop)', async () => {
    const dataDir = join(dir, 'data');
    await mkdir(join(dataDir, 'base'), { recursive: true });
    await writeFile(join(dataDir, 'base', 'x'), 'x');
    expect(await clearPreviousCluster(join(dir, 'no-bin'), dataDir, {})).toEqual({ stopped: false });
    await expect(readFile(join(dataDir, 'base', 'x'))).rejects.toThrow();
  });
});

describe('contracts', () => {
  it('C-66 and C-67 hold for the role script and the settings', async () => {
    const c66 = (await import('./contracts/c-66.contract.js')).default;
    const c67 = (await import('./contracts/c-67.contract.js')).default;
    const verifier = scramVerifier('a-test-password-0123456789');
    expect(c66.post(testRoleScript(verifier), verifier)).toBe(true);
    expect(c66.post(`${testRoleScript(verifier)}GRANT pg_read_server_files TO ${TEST_ROLE};`, verifier)).toBe(false);
    expect(c67.post(testClusterSettings(5434), 5434)).toBe(true);
    expect(c67.post({ ...testClusterSettings(5434), log_statement: "'all'" }, 5434)).toBe(false);
  });
});
