import { mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { load } from 'js-yaml';
import { afterEach, beforeEach, describe, expect, it } from 'vitest';
import { KVS_PERMISSIONS, prepareCi, renderGarnetAcl } from '../src/ci-prepare.js';
import { MissingTestEnvError, requireTestEnv } from '../src/env.js';
import { TEST_ACCOUNT, parseTestUrl, withDatabase } from '../src/guard.js';
import { useKeyPrefix, useTestDatabase } from '../src/hooks.js';
import { createKeyPrefix, deleteKeysUnder } from '../src/kvs.js';
import { createdAtOf, templateName, uniqueDatabaseName, uniqueKeyPrefix } from '../src/names.js';
import { createTestDatabase, ensureTemplate, sweepStaleDatabases } from '../src/postgres.js';
import { checkVendored, fingerprint, vendorInto } from '../vendor.mjs';

const PACKAGE_DIR = join(__dirname, '..');
const URL_OK = `postgres://${TEST_ACCOUNT}:s3cret-value@127.0.0.1:5434/postgres`;
const KVS_OK = `redis://${TEST_ACCOUNT}:s3cret-value@127.0.0.1:6382`;

let dir: string;
beforeEach(async () => {
  dir = await mkdtemp(join(tmpdir(), 'ex-test-db-'));
});
afterEach(async () => {
  await rm(dir, { recursive: true, force: true });
});

/** A stand-in for postgres.js: records the SQL and answers the role check. */
function fakePostgres(role: Record<string, boolean> = { superuser: false, createdb: true, createrole: false, server_access: false }, hooks: { failCreate?: string[] } = {}) {
  const calls: string[] = [];
  const failures = [...(hooks.failCreate ?? [])];
  const databases: Array<{ datname: string; note?: string }> = [];
  const factory = () => {
    const sql = async (strings: TemplateStringsArray, ...values: unknown[]) => {
      const text = strings.join('$');
      calls.push(text.replace(/\s+/g, ' ').trim());
      if (text.includes('FROM pg_roles r WHERE')) return [role];
      if (text.includes('shobj_description')) return databases.filter((db) => db.datname === values[0]).map((db) => ({ note: db.note }));
      if (text.includes('FROM pg_database d JOIN')) return databases.map((db) => ({ datname: db.datname }));
      return [];
    };
    sql.unsafe = async (text: string) => {
      calls.push(text);
      const create = /^CREATE DATABASE (\w+)/.exec(text);
      if (create) {
        const code = failures.shift();
        if (code) throw Object.assign(new Error('server message that quotes a value'), { code });
        databases.push({ datname: create[1]! });
      }
      const comment = /^COMMENT ON DATABASE (\w+) IS 'ready'/.exec(text);
      if (comment) databases.find((db) => db.datname === comment[1])!.note = 'ready';
      const drop = /^DROP DATABASE IF EXISTS (\w+)/.exec(text);
      if (drop) databases.splice(databases.findIndex((db) => db.datname === drop[1]), 1);
      return [];
    };
    sql.end = async () => {};
    return sql;
  };
  return { factory, calls, databases };
}

class FakeRedis {
  static store = new Map<string, string>();
  constructor(readonly url: string, readonly options: Record<string, unknown>) {}
  async connect() {}
  async ping() { return 'PONG'; }
  async scan(cursor: string, _m: string, pattern: string) {
    const prefix = pattern.slice(0, -1);
    return ['0', cursor === '0' ? [...FakeRedis.store.keys()].filter((key) => key.startsWith(prefix)) : []];
  }
  async unlink(...keys: string[]) {
    keys.forEach((key) => FakeRedis.store.delete(key));
    return keys.length;
  }
  disconnect() {}
}

describe('guard', () => {
  it('accepts only the test account on a loopback address', () => {
    expect(parseTestUrl(URL_OK, 'postgres').hostname).toBe('127.0.0.1');
    expect(parseTestUrl(KVS_OK, 'kvs').port).toBe('6382');
    const refused = [
      ['postgres://concordia_app:s3cret-value@127.0.0.1:5433/concordia', /test account/],
      ['postgres://postgres:s3cret-value@127.0.0.1:5434/postgres', /test account/],
      [`postgres://${TEST_ACCOUNT}:s3cret-value@db.example.com:5432/postgres`, /loopback/],
      [`mysql://${TEST_ACCOUNT}:s3cret-value@127.0.0.1/x`, /scheme/],
      ['not a url', /valid URL/],
    ] as const;
    for (const [url, message] of refused) {
      expect(() => parseTestUrl(url, 'postgres')).toThrow(message);
      try {
        parseTestUrl(url, 'postgres');
      } catch (error) {
        expect((error as Error).message).not.toContain('s3cret-value');
      }
    }
    expect(() => parseTestUrl(`redis://revisor:s3cret-value@127.0.0.1:6381`, 'kvs')).toThrow(/test account/);
    expect(withDatabase(URL_OK, 't_x')).toBe(`postgres://${TEST_ACCOUNT}:s3cret-value@127.0.0.1:5434/t_x`);
  });
});

describe('names', () => {
  it('makes unique database names whose creation time can be read back', () => {
    const name = uniqueDatabaseName(1_800_000_000_000, 4242);
    expect(name).toMatch(/^t_[0-9a-z]+_4242_[0-9a-f]{8}$/);
    expect(createdAtOf(name)).toBe(1_800_000_000_000);
    expect(uniqueDatabaseName()).not.toBe(uniqueDatabaseName());
    expect(createdAtOf('concordia')).toBeNull();
    expect(templateName('abc_123')).toBe('tpl_abc_123');
    expect(() => templateName('Bad-Key')).toThrow(/template key/);
    expect(uniqueKeyPrefix('revisor', 1_800_000_000_000, 7)).toMatch(/^test:revisor:[0-9a-z]+:7:[0-9a-f]{8}:$/);
    expect(() => uniqueKeyPrefix('a b')).toThrow(/namespace/);
  });
});

describe('missing env', () => {
  it('fails with the reason instead of skipping', async () => {
    expect(() => requireTestEnv('TEST_DATABASE_URL', {})).toThrow(MissingTestEnvError);
    expect(() => requireTestEnv('TEST_DATABASE_URL', {})).toThrow(/fails instead of skipping/);
    await expect(createTestDatabase({ env: {} })).rejects.toThrow(/TEST_DATABASE_URL is not set/);
    await expect(createKeyPrefix({ env: {} })).rejects.toThrow(/TEST_KVS_URL is not set/);
  });

  it('runner hooks fail their before-hook and refuse use of the handle', async () => {
    const registered: { before?: () => Promise<void>; after?: () => Promise<void> } = {};
    const hooks = { before: (fn: () => Promise<void>) => { registered.before = fn; }, after: (fn: () => Promise<void>) => { registered.after = fn; } };
    const db = useTestDatabase(hooks, { env: {} });
    await expect(registered.before!()).rejects.toThrow(MissingTestEnvError);
    expect(() => db.url).toThrow(/before-hook/);
    await expect(registered.after!()).resolves.toBeUndefined();
    const keys = useKeyPrefix(hooks, { env: {} });
    await expect(registered.before!()).rejects.toThrow(/TEST_KVS_URL/);
    expect(() => keys.prefix).toThrow(/before-hook/);
  });
});

describe('postgres (fake driver)', () => {
  it('creates an empty database with builtin C.UTF-8 and drops it with FORCE', async () => {
    const fake = fakePostgres();
    const db = await createTestDatabase({ url: URL_OK, postgres: fake.factory });
    expect(db.url).toBe(withDatabase(URL_OK, db.name));
    expect(fake.calls).toContain(`CREATE DATABASE ${db.name} TEMPLATE template0 ENCODING 'UTF8' LOCALE_PROVIDER builtin BUILTIN_LOCALE 'C.UTF-8' LOCALE 'C'`);
    await db.drop();
    await db.drop();
    expect(fake.calls.filter((call) => call.startsWith('DROP DATABASE'))).toEqual([`DROP DATABASE IF EXISTS ${db.name} WITH (FORCE)`]);
  });

  it('refuses a superuser or a role with more than CREATEDB, and one without CREATEDB', async () => {
    for (const role of [{ superuser: true, createdb: true }, { superuser: false, createdb: true, createrole: true }, { superuser: false, createdb: true, server_access: true }]) {
      await expect(createTestDatabase({ url: URL_OK, postgres: fakePostgres({ createrole: false, server_access: false, ...role }).factory })).rejects.toThrow(/superuser or a role with more/);
    }
    await expect(createTestDatabase({ url: URL_OK, postgres: fakePostgres({ superuser: false, createdb: false, createrole: false, server_access: false }).factory })).rejects.toThrow(/needs CREATEDB/);
  });

  it('retries while the template is in use and reports only the SQLSTATE', async () => {
    const busy = fakePostgres(undefined, { failCreate: ['55006', '55006'] });
    await expect(createTestDatabase({ url: URL_OK, postgres: busy.factory, template: 'tpl_abc' })).resolves.toMatchObject({ name: expect.stringMatching(/^t_/) });
    const broken = fakePostgres(undefined, { failCreate: ['42501'] });
    const error = await createTestDatabase({ url: URL_OK, postgres: broken.factory }).catch((caught: Error) => caught);
    expect(error.message).toBe('could not create the test database (SQLSTATE 42501)');
  });

  it('migrates a template once under an advisory lock, and remakes a half-made one', async () => {
    const fake = fakePostgres();
    const migrated: string[] = [];
    const migrate = async (url: string) => { migrated.push(url); };
    expect(await ensureTemplate({ url: URL_OK, postgres: fake.factory, key: 'abc', migrate })).toBe('tpl_abc');
    expect(await ensureTemplate({ url: URL_OK, postgres: fake.factory, key: 'abc', migrate })).toBe('tpl_abc');
    expect(migrated).toEqual([withDatabase(URL_OK, 'tpl_abc')]);
    expect(fake.calls.filter((call) => call.includes('pg_advisory_lock'))).toHaveLength(2);
    expect(fake.calls.filter((call) => call.includes('pg_advisory_unlock'))).toHaveLength(2);

    fake.databases.push({ datname: 'tpl_half' });
    await ensureTemplate({ url: URL_OK, postgres: fake.factory, key: 'half', migrate });
    expect(fake.calls).toContain('DROP DATABASE IF EXISTS tpl_half WITH (FORCE)');
    const failing = ensureTemplate({ url: URL_OK, postgres: fake.factory, key: 'bad', migrate: async () => { throw new Error('migration 3 failed'); } });
    await expect(failing).rejects.toThrow('migration 3 failed');
    expect(fake.databases.map((db) => db.datname)).not.toContain('tpl_bad');
  });

  it('sweeps only the tool\'s databases older than the limit', async () => {
    const fake = fakePostgres();
    const old = uniqueDatabaseName(1_000);
    const fresh = uniqueDatabaseName(Date.now());
    fake.databases.push({ datname: old }, { datname: fresh }, { datname: 'tpl_keep' }, { datname: 't_not_ours' });
    expect(await sweepStaleDatabases({ url: URL_OK, postgres: fake.factory })).toEqual([old]);
    expect(fake.databases.map((db) => db.datname)).toEqual([fresh, 'tpl_keep', 't_not_ours']);
  });
});

describe('kvs (fake driver)', () => {
  it('gives a fresh prefix, connects without the ready check, and removes only its own keys', async () => {
    const handle = await createKeyPrefix({ url: KVS_OK, Redis: FakeRedis, namespace: 'revisor' });
    expect(handle.prefix).toMatch(/^test:revisor:/);
    FakeRedis.store.set(`${handle.prefix}a`, '1');
    FakeRedis.store.set(`${handle.prefix}b`, '1');
    FakeRedis.store.set('test:other:1:', '1');
    expect(await handle.cleanup()).toBe(2);
    expect(await handle.cleanup()).toBe(0);
    expect([...FakeRedis.store.keys()]).toEqual(['test:other:1:']);
    await expect(deleteKeysUnder(new FakeRedis('', {}), 'concordia:')).rejects.toThrow(/only key prefixes/);
  });
});

describe('ci-prepare', () => {
  it('makes masked throwaway credentials, a CREATEDB-only role, a hash-only ACL and the env for the next steps', async () => {
    const fake = fakePostgres();
    const lines: string[] = [];
    const env = {
      PG_ADMIN_URL: 'postgres://postgres:bootstrap-1@127.0.0.1:5432/postgres',
      KVS_PORT: '6379',
      GARNET_ACL_FILE: join(dir, 'garnet', 'users.acl'),
      GITHUB_ENV: join(dir, 'github.env'),
    };
    await writeFile(env.GITHUB_ENV, '');
    await prepareCi(env, { postgres: fake.factory, log: (line: string) => lines.push(line) });
    const masks = lines.filter((line) => line.startsWith('::add-mask::')).map((line) => line.slice(12));
    expect(masks).toHaveLength(2);
    const [pgPassword, kvsPassword] = masks as [string, string];
    expect(fake.calls[0]).toMatch(/^CREATE ROLE ludiars_test LOGIN CREATEDB NOSUPERUSER NOCREATEROLE NOREPLICATION NOBYPASSRLS PASSWORD 'SCRAM-SHA-256\$/);
    expect(fake.calls[1]).toMatch(/^ALTER ROLE postgres PASSWORD 'SCRAM-SHA-256\$/);
    expect(fake.calls.join('\n')).not.toContain(pgPassword);
    const acl = await readFile(env.GARNET_ACL_FILE, 'utf8');
    expect(acl).toBe(renderGarnetAcl(kvsPassword));
    expect(acl).not.toContain(kvsPassword);
    expect(acl).toContain(KVS_PERMISSIONS);
    const written = await readFile(env.GITHUB_ENV, 'utf8');
    expect(written).toContain(`TEST_DATABASE_URL=postgres://ludiars_test:${pgPassword}@127.0.0.1:5432/postgres\n`);
    expect(written).toContain(`TEST_KVS_URL=redis://ludiars_test:${kvsPassword}@127.0.0.1:6379\n`);
    for (const line of written.trim().split('\n')) parseTestUrl(line.split('=').slice(1).join('='), line.startsWith('TEST_KVS') ? 'kvs' : 'postgres');
    await expect(prepareCi({ ...env, PG_ADMIN_URL: 'postgres://postgres:x@db.example.com/postgres' }, { postgres: fake.factory, log: () => {} })).rejects.toThrow(/loopback/);
  });
});

describe('workflow template', () => {
  it('pins the images, publishes on loopback only and stores no secret', async () => {
    const text = await readFile(join(PACKAGE_DIR, 'templates', 'github-actions-db-tests.yml'), 'utf8');
    const workflow = load(text) as { jobs: Record<string, { services: Record<string, { image: string; ports: string[] }>; env: Record<string, string>; steps: Array<{ run?: string }> }> };
    const job = workflow.jobs['db-tests']!;
    expect(job.services.postgres!.image).toMatch(/^postgres:18\.[0-9]+@sha256:[0-9a-f]{64}$/);
    expect(job.env.GARNET_IMAGE).toMatch(/^ghcr\.io\/microsoft\/garnet:2\.2\.[0-9]+@sha256:[0-9a-f]{64}$/);
    expect(job.services.postgres!.ports).toEqual(['127.0.0.1:5432:5432']);
    expect(text).not.toMatch(/secrets\./);
    const runs = job.steps.map((step) => step.run ?? '').join('\n');
    expect(runs).toContain('ci-prepare.js');
    expect(runs).toContain('-p 127.0.0.1:${KVS_PORT}:6379');
    expect(runs).toContain('--auth Acl --acl-file /acl/users.acl');
  });
});

describe('vendor', () => {
  it('copies the package into lib/test-db with a manifest, and --check finds edits in the copy', async () => {
    const result = await vendorInto(dir, { commit: 'abc' });
    expect(result.target).toBe(join(dir, 'lib', 'test-db'));
    const manifest = JSON.parse(await readFile(join(dir, 'lib', 'test-db', 'VENDORED.json'), 'utf8'));
    expect(manifest.commit).toBe('abc');
    expect(manifest.files).toEqual(await fingerprint(PACKAGE_DIR));
    expect(Object.keys(manifest.files)).toContain('src/index.js');
    expect(Object.keys(manifest.files).some((file) => file.includes('.test.'))).toBe(false);
    expect(await checkVendored(dir)).toEqual([]);
    await writeFile(join(dir, 'lib', 'test-db', 'src', 'env.js'), '// edited\n');
    expect(await checkVendored(dir)).toEqual(['src/env.js']);
  });
});
