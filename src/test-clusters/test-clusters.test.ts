import { mkdtemp, readFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { load } from 'js-yaml';
import { afterEach, beforeEach, describe, expect, it } from 'vitest';
import { kvsUrl, parseHashes, passwordHash } from '../garnet-app/acl.js';
import { GARNET_TEST_CODE } from '../garnet-test/paths.js';
import { TEST_INSTANCE } from '../garnet-test/users.js';
import { databaseUrl } from '../local-postgres/credentials.js';
import { PG_TEST_CODE } from '../pg-test/paths.js';
import { assertVerifier } from '../pg-test/role.js';
import { createKeyStore } from '../vault/keystore.js';
import { Vault } from '../vault/vault.js';
import { ACCOUNT_LIST_ENTRY, TEST_URL_SERVICES, type ClusterCode } from './accounts.js';
import { buildTestClustersRouter } from './router.js';
import { TestClustersSetup, verifierMatches } from './setup.js';

let dir: string;
let vault: Vault;
let ports: Record<ClusterCode, number | undefined>;
let setup: TestClustersSetup;

beforeEach(async () => {
  dir = await mkdtemp(join(tmpdir(), 'ex-test-clusters-'));
  vault = new Vault({ dir: join(dir, 'vault'), keyStore: createKeyStore(join(dir, 'vault'), 'linux') });
  ports = { 'pg-test': 5434, 'garnet-test': 6382 };
  setup = new TestClustersSetup({ vault: () => vault, port: (code) => ports[code] });
});

afterEach(async () => {
  await rm(dir, { recursive: true, force: true });
});

const ENTRIES = ['PG_TEST_PASSWORD', 'PG_TEST_ROLE_VERIFIER', 'TEST_DATABASE_URL', 'GARNET_TEST_PASSWORD', 'GARNET_TEST_ACL_HASHES', 'TEST_KVS_URL'];

describe('TestClustersSetup', () => {
  it('generates both passwords; the clusters get only a verifier / hash, the test runners get the URLs', async () => {
    vault.setBindings('revisor', ['REVISOR_DATABASE_URL']);
    const result = await setup.applyCredentials();
    expect(result).toEqual({ passwords_set: ['pg-test', 'garnet-test'], restart: [PG_TEST_CODE, GARNET_TEST_CODE, 'revisor'] });
    const values = await vault.valuesOf(ENTRIES);
    expect(values.PG_TEST_PASSWORD).toMatch(/^[A-Za-z0-9_-]{43}$/);
    expect(values.GARNET_TEST_PASSWORD).toMatch(/^[A-Za-z0-9_-]{43}$/);
    expect(assertVerifier(values.PG_TEST_ROLE_VERIFIER)).toBeTruthy();
    expect(verifierMatches(values.PG_TEST_ROLE_VERIFIER, values.PG_TEST_PASSWORD!)).toBe(true);
    expect(values.TEST_DATABASE_URL).toBe(databaseUrl('ludiars_test', values.PG_TEST_PASSWORD!, 5434, 'postgres'));
    expect(parseHashes(values.GARNET_TEST_ACL_HASHES!, TEST_INSTANCE.users)).toEqual({ ludiars_test: passwordHash(values.GARNET_TEST_PASSWORD!) });
    expect(values.TEST_KVS_URL).toBe(kvsUrl('ludiars_test', values.GARNET_TEST_PASSWORD!, 6382));

    expect(vault.bindingsFor(PG_TEST_CODE)).toEqual(['PG_TEST_ROLE_VERIFIER']);
    expect(vault.bindingsFor(GARNET_TEST_CODE)).toEqual(['GARNET_TEST_ACL_HASHES']);
    expect(TEST_URL_SERVICES).toEqual(['revisor']);
    expect(vault.bindingsFor('revisor')).toEqual(['REVISOR_DATABASE_URL', 'TEST_DATABASE_URL', 'TEST_KVS_URL']);
    for (const code of [PG_TEST_CODE, GARNET_TEST_CODE]) {
      const env = JSON.stringify((await vault.envFor(code))!.env);
      expect(env).not.toContain(values.PG_TEST_PASSWORD!);
      expect(env).not.toContain(values.GARNET_TEST_PASSWORD!);
    }
    expect(vault.bindingsFor('concordia')).toEqual([]);
  });

  it('is a no-op the second time and records the accounts without passwords', async () => {
    await setup.applyCredentials();
    const before = await vault.valuesOf(ENTRIES);
    expect(await setup.applyCredentials()).toEqual({ passwords_set: [], restart: [] });
    expect(await vault.valuesOf(ENTRIES)).toEqual(before);
    const list = (await vault.sharedEntries(ACCOUNT_LIST_ENTRY))[0]!.value;
    for (const value of Object.values(before)) expect(list).not.toContain(value);
    expect(JSON.parse(list).map((item: { cluster: string; account: string }) => `${item.cluster}/${item.account}`)).toEqual(['pg-test/ludiars_test', 'garnet-test/ludiars_test']);
  });

  it('rotates one cluster: new password, verifier and URL; that cluster restarts before the services', async () => {
    await setup.applyCredentials();
    const before = await vault.valuesOf(ENTRIES);
    expect(await setup.applyCredentials({ rotate: ['pg-test'] })).toEqual({ passwords_set: ['pg-test'], restart: [PG_TEST_CODE, 'revisor'] });
    const after = await vault.valuesOf(ENTRIES);
    expect(after.PG_TEST_PASSWORD).not.toBe(before.PG_TEST_PASSWORD);
    expect(after.PG_TEST_ROLE_VERIFIER).not.toBe(before.PG_TEST_ROLE_VERIFIER);
    expect(after.TEST_DATABASE_URL).not.toBe(before.TEST_DATABASE_URL);
    expect(after.GARNET_TEST_PASSWORD).toBe(before.GARNET_TEST_PASSWORD);
    expect(after.TEST_KVS_URL).toBe(before.TEST_KVS_URL);
  });

  it('remakes a verifier that does not match the password (an interrupted run), and follows the catalog port', async () => {
    await vault.setEntry('PG_TEST_PASSWORD', 'left-by-an-interrupted-run-0123');
    await vault.setEntry('PG_TEST_ROLE_VERIFIER', 'garbage');
    const result = await setup.applyCredentials();
    expect(result.passwords_set).toEqual(['garnet-test']);
    expect(verifierMatches((await vault.valuesOf(['PG_TEST_ROLE_VERIFIER'])).PG_TEST_ROLE_VERIFIER, 'left-by-an-interrupted-run-0123')).toBe(true);
    ports['garnet-test'] = 6399;
    expect(await setup.applyCredentials()).toEqual({ passwords_set: [], restart: ['revisor'] });
    expect((await vault.valuesOf(['TEST_KVS_URL'])).TEST_KVS_URL).toMatch(/@127\.0\.0\.1:6399$/);
    ports['pg-test'] = undefined;
    await expect(setup.applyCredentials()).rejects.toThrow(/pg-test has no port/);
  });

  it('puts the URLs into site overrides on a site that receives its values from the head office', async () => {
    vault.setSourcePeer('hq');
    await setup.applyCredentials();
    expect(vault.bindingsFor('revisor')).toEqual([]);
    expect(vault.status().overrides.revisor?.map((item) => item.name)).toEqual(['TEST_DATABASE_URL', 'TEST_KVS_URL']);
  });

  it('reports entry names and presence, never values', async () => {
    await setup.applyCredentials();
    const status = await setup.status();
    expect(status.ports).toEqual({ 'pg-test': 5434, 'garnet-test': 6382 });
    expect(status.entries.map((entry) => entry.name)).toEqual(ENTRIES);
    expect(status.entries.every((entry) => entry.set)).toBe(true);
    const values = await vault.valuesOf(ENTRIES);
    for (const value of Object.values(values)) expect(JSON.stringify(status)).not.toContain(value);
  });
});

describe('verifierMatches', () => {
  it('is false for a missing or malformed verifier', () => {
    expect(verifierMatches(undefined, 'a-test-password-0123456789')).toBe(false);
    expect(verifierMatches('SCRAM-SHA-256$4096:AAAA$x:y', 'a-test-password-0123456789')).toBe(false);
  });
});

describe('test-clusters router', () => {
  it('validates the body and runs one operation at a time', async () => {
    let release: () => void = () => {};
    const fake = {
      status: async () => ({ ports: { 'pg-test': 5434, 'garnet-test': 6382 }, entries: [] }),
      applyCredentials: () => new Promise((resolve) => { release = () => resolve({ passwords_set: [], restart: [] }); }),
    } as unknown as TestClustersSetup;
    const app = buildTestClustersRouter(() => fake);
    const bad = await app.request('/api/v1/test-clusters/credentials', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ rotate: ['pg-local'] }) });
    expect(bad.status).toBe(400);
    const first = app.request('/api/v1/test-clusters/credentials', { method: 'POST' });
    await new Promise((resolve) => setTimeout(resolve, 10));
    expect((await app.request('/api/v1/test-clusters/credentials', { method: 'POST' })).status).toBe(409);
    release();
    expect((await first).status).toBe(200);
    expect(await (await app.request('/api/v1/test-clusters')).json()).toMatchObject({ ports: { 'pg-test': 5434 } });
  });
});

describe('catalog', () => {
  it('declares pg-test and garnet-test as node wrappers with their own ports, not started before setup', async () => {
    const catalog = load(await readFile(join(__dirname, '..', '..', 'excubitor.catalog.yaml'), 'utf8')) as { services: Array<Record<string, unknown>> };
    const byCode = (code: string) => catalog.services.find((service) => service.code === code)!;
    expect(byCode(PG_TEST_CODE)).toMatchObject({ runtime: 'node', command: 'node dist/pg-test/run.js', autostart: false, restart_policy: 'always' });
    expect(byCode(GARNET_TEST_CODE)).toMatchObject({ runtime: 'node', command: 'node dist/garnet-test/run.js', autostart: false, restart_policy: 'always' });
    for (const [test, production] of [[PG_TEST_CODE, 'pg-local'], [GARNET_TEST_CODE, 'garnet-app']] as const) {
      const port = byCode(test).port;
      expect(typeof port).toBe('number');
      expect(port).not.toBe(byCode(production).port);
      expect(catalog.services.filter((service) => service.port === port)).toHaveLength(1);
    }
  });
});
