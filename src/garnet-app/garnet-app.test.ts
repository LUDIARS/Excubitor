import { mkdir, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { load } from 'js-yaml';
import { afterEach, beforeEach, describe, expect, it } from 'vitest';
import { createKeyStore } from '../vault/keystore.js';
import { Vault } from '../vault/vault.js';
import { hashesJson, kvsUrl, parseHashes, passwordHash, renderAcl } from './acl.js';
import { ensureArchiveInstalled, ensureGarnetAppInstalled } from './install.js';
import { isOrphanOf, reapOrphans } from './orphans.js';
import { GARNET_APP_CODE, garnetAppPaths, portFromEnv, type GarnetAppPaths } from './paths.js';
import { DOTNET_RUNTIME_RELEASE, GARNET_EXECUTABLE, GARNET_RELEASE, INSTALL_MARKER, type PinnedArchive } from './release.js';
import { buildGarnetAppRouter } from './router.js';
import { FORBIDDEN_OPTIONS, MEMORY_LIMIT, garnetArgs } from './server-args.js';
import { assertWorkDirEmpty, startGarnetApp } from './server.js';
import { GarnetAppSetup } from './setup.js';
import { HASHES_ENTRY, KVS_USERS, USER_LIST_ENTRY, USER_PERMISSIONS } from './users.js';

let dir: string;

beforeEach(async () => {
  dir = await mkdtemp(join(tmpdir(), 'ex-garnet-app-'));
});

afterEach(async () => {
  await rm(dir, { recursive: true, force: true });
});

const fakeExtract = (archive: PinnedArchive) => async (_file: string, dest: string) => {
  for (const file of archive.required) {
    await mkdir(join(dest, file, '..'), { recursive: true });
    await writeFile(join(dest, file), 'x');
  }
};

function testPaths(): GarnetAppPaths {
  return garnetAppPaths({ EXCUBITOR_GARNET_APP_ROOT: dir });
}

async function fakeInstall(paths: GarnetAppPaths): Promise<void> {
  for (const [target, archive] of [[paths.runtimeDir, DOTNET_RUNTIME_RELEASE], [paths.garnetDir, GARNET_RELEASE]] as const) {
    await ensureArchiveInstalled(target, archive, { download: async (_u, d) => writeFile(d, 'zip'), digest: async () => archive.sha256, extract: fakeExtract(archive) });
  }
}

describe('install', () => {
  it('extracts each archive only after its SHA-256 matches and is idempotent', async () => {
    const paths = testPaths();
    const downloads: string[] = [];
    const deps = {
      download: async (url: string, dest: string) => { downloads.push(url); await writeFile(dest, 'zip'); },
      digest: async (file: string) => (file.endsWith(GARNET_RELEASE.asset) ? GARNET_RELEASE.sha256 : DOTNET_RUNTIME_RELEASE.sha256),
      extract: async (file: string, dest: string) => (file.endsWith(GARNET_RELEASE.asset) ? fakeExtract(GARNET_RELEASE) : fakeExtract(DOTNET_RUNTIME_RELEASE))(file, dest),
    };
    expect(await ensureGarnetAppInstalled(paths, deps)).toEqual({ garnet: 'installed', runtime: 'installed', executable: paths.executable, runtimeDir: paths.runtimeDir });
    const marker = JSON.parse(await readFile(join(paths.garnetDir, INSTALL_MARKER), 'utf8'));
    expect(marker).toMatchObject({ version: GARNET_RELEASE.version, sha256: GARNET_RELEASE.sha256 });
    expect(await ensureGarnetAppInstalled(paths, deps)).toMatchObject({ garnet: 'skipped', runtime: 'skipped' });
    expect(downloads).toEqual([DOTNET_RUNTIME_RELEASE.url, GARNET_RELEASE.url]);
  });

  it('refuses a download whose SHA-256 differs and extracts nothing', async () => {
    const paths = testPaths();
    let extracted = false;
    await expect(ensureArchiveInstalled(paths.garnetDir, GARNET_RELEASE, {
      download: async (_url, dest) => { await writeFile(dest, 'tampered'); },
      digest: async () => '0'.repeat(64),
      extract: async () => { extracted = true; },
    })).rejects.toThrow(/SHA-256 mismatch/);
    expect(extracted).toBe(false);
    await expect(readFile(join(paths.garnetDir, INSTALL_MARKER))).rejects.toThrow();
  });

  it('refuses an archive that lacks the expected files', async () => {
    await expect(ensureArchiveInstalled(join(dir, 'g'), GARNET_RELEASE, {
      download: async (_url, dest) => { await writeFile(dest, 'zip'); },
      digest: async () => GARNET_RELEASE.sha256,
      extract: async () => {},
    })).rejects.toThrow(/expected files not found/);
  });

  it('pins Garnet 2.2.x (net10.0) and the .NET 10 runtime with https URLs and SHA-256', () => {
    expect(GARNET_RELEASE.version).toMatch(/^2\.2\.\d+$/);
    expect(GARNET_EXECUTABLE.startsWith('net10.0/')).toBe(true);
    expect(DOTNET_RUNTIME_RELEASE.version).toMatch(/^10\.0\.\d+$/);
    for (const archive of [GARNET_RELEASE, DOTNET_RUNTIME_RELEASE]) {
      expect(archive.url.startsWith('https://')).toBe(true);
      expect(archive.url.endsWith(archive.asset)).toBe(true);
      expect(archive.sha256).toMatch(/^[0-9a-f]{64}$/);
    }
  });
});

describe('paths', () => {
  it('defaults under LOCALAPPDATA and honours the override', () => {
    expect(garnetAppPaths({ LOCALAPPDATA: 'C:\\LA' }).workDir).toBe(join('C:\\LA', 'LUDIARS', 'garnet-app', 'work'));
    const paths = garnetAppPaths({ EXCUBITOR_GARNET_APP_ROOT: dir });
    expect(paths.executable).toBe(join(dir, 'bin', GARNET_RELEASE.id, GARNET_EXECUTABLE));
    expect(paths.runtimeDir).toBe(join(dir, 'bin', DOTNET_RUNTIME_RELEASE.id));
  });

  it('reads the port only from the env Excubitor sets from the catalog', () => {
    expect(portFromEnv({ GARNET_APP_PORT: '6381' })).toBe(6381);
    expect(() => portFromEnv({})).toThrow(/GARNET_APP_PORT/);
  });
});

describe('ACL', () => {
  const hashes = { concordia: passwordHash('a'), revisor: passwordHash('b') };

  it('turns the default user off and gives each user its hash and the shared permissions only', () => {
    const acl = renderAcl(hashes);
    expect(acl.trim().split('\n')).toEqual([
      'user default off',
      `user concordia on #${hashes.concordia} ${USER_PERMISSIONS}`,
      `user revisor on #${hashes.revisor} ${USER_PERMISSIONS}`,
    ]);
    expect(USER_PERMISSIONS).toBe('+@all -@admin -@dangerous');
    expect(acl).not.toMatch(/(^|\s)>/);
  });

  it('builds the hashes from passwords and never stores a plaintext in them', () => {
    const json = hashesJson({ concordia: 'secret-one', revisor: 'secret-two' });
    expect(json).not.toContain('secret-one');
    expect(parseHashes(json)).toEqual({ concordia: passwordHash('secret-one'), revisor: passwordHash('secret-two') });
    expect(() => hashesJson({ concordia: 'x' })).toThrow(/revisor/);
  });

  it('refuses hash values that would add a user or a rule, without quoting them', () => {
    const extra = JSON.stringify({ ...hashes, admin: passwordHash('c') });
    expect(() => parseHashes(extra)).toThrow(/exactly/);
    const injected = JSON.stringify({ ...hashes, revisor: `${hashes.revisor} +@all` });
    expect(() => parseHashes(injected)).toThrow(/not a SHA-256 hex/);
    try {
      parseHashes(injected);
    } catch (error) {
      expect((error as Error).message).not.toContain(hashes.revisor);
    }
    expect(() => parseHashes('{not json')).toThrow(/not valid JSON/);
    expect(() => parseHashes('[]')).toThrow(/object/);
  });

  it('makes ioredis URLs on the catalog port with encoded credentials', () => {
    expect(kvsUrl('concordia', 'p/w:x', 6381)).toBe('redis://concordia:p%2Fw%3Ax@127.0.0.1:6381');
    expect(() => kvsUrl('concordia', 'p', 0)).toThrow(/catalog/);
  });
});

describe('garnetArgs', () => {
  it('binds loopback on the catalog port, uses the ACL file and the memory cap, and persists nothing', () => {
    const args = garnetArgs({ port: 6381, aclFile: 'C:\\s\\secret-0.acl', workDir: 'C:\\w' });
    const value = (name: string) => args[args.indexOf(name) + 1];
    expect(value('--bind')).toBe('127.0.0.1');
    expect(value('--port')).toBe('6381');
    expect(value('--memory')).toBe(MEMORY_LIMIT);
    expect(value('--auth')).toBe('Acl');
    expect(value('--acl-file')).toBe('C:\\s\\secret-0.acl');
    expect(value('--checkpointdir')).toBe('C:\\w');
    for (const option of FORBIDDEN_OPTIONS) expect(args).not.toContain(option);
    expect(() => garnetArgs({ port: 70000, aclFile: 'a', workDir: 'w' })).toThrow(/catalog/);
  });
});

describe('orphans', () => {
  const exe = 'C:\\G\\net10.0\\GarnetServer.exe';
  it('matches only the same executable on the same port', () => {
    expect(isOrphanOf({ pid: 1, executablePath: 'c:\\g\\NET10.0\\GarnetServer.exe', commandLine: `"${exe}" --bind 127.0.0.1 --port 6381` }, exe, 6381)).toBe(true);
    expect(isOrphanOf({ pid: 2, executablePath: exe, commandLine: `${exe} --port 16381` }, exe, 6381)).toBe(false);
    expect(isOrphanOf({ pid: 3, executablePath: 'C:\\other\\GarnetServer.exe', commandLine: '--port 6381' }, exe, 6381)).toBe(false);
    expect(isOrphanOf({ pid: 4, executablePath: null, commandLine: null }, exe, 6381)).toBe(false);
  });

  it('kills only the orphans', async () => {
    const killed: number[] = [];
    const list = async () => [
      { pid: 10, executablePath: exe, commandLine: `${exe} --port 6381` },
      { pid: 11, executablePath: exe, commandLine: `${exe} --port 6380` },
    ];
    expect(await reapOrphans(exe, 6381, { list, kill: async (pid) => { killed.push(pid); } })).toEqual([10]);
    expect(killed).toEqual([10]);
  });
});

describe('startGarnetApp preconditions', () => {
  it('refuses to start before the install', async () => {
    await expect(startGarnetApp({ paths: testPaths(), port: 6381, env: {} })).rejects.toThrow(/not installed/);
  });

  it('refuses to start on a working folder that holds files', async () => {
    const paths = testPaths();
    await fakeInstall(paths);
    await mkdir(paths.workDir, { recursive: true });
    await writeFile(join(paths.workDir, 'aof.log'), 'x');
    await expect(startGarnetApp({ paths, port: 6381, env: {}, listProcesses: async () => [] })).rejects.toThrow(/not empty \(aof\.log\)/);
  });

  it('names the missing Vault entry and never starts without it', async () => {
    const paths = testPaths();
    await fakeInstall(paths);
    await expect(startGarnetApp({ paths, port: 6381, env: { SystemRoot: process.env.SystemRoot }, secretDir: join(dir, 'secret'), listProcesses: async () => [] }))
      .rejects.toThrow(new RegExp(HASHES_ENTRY));
  });

  it('accepts an empty working folder', async () => {
    await mkdir(join(dir, 'w'));
    await expect(assertWorkDirEmpty(join(dir, 'w'))).resolves.toBeUndefined();
  });
});

describe('GarnetAppSetup', () => {
  let vault: Vault;
  let setup: GarnetAppSetup;
  let port: number | undefined;

  beforeEach(() => {
    vault = new Vault({ dir: join(dir, 'vault'), keyStore: createKeyStore(join(dir, 'vault'), 'linux') });
    port = 6381;
    setup = new GarnetAppSetup({ vault: () => vault, port: () => port, paths: testPaths() });
  });

  it('generates every password into Vault, gives garnet-app only hashes and each service its URL', async () => {
    vault.setBindings('concordia', ['DISCORD_TOKEN']);
    const result = await setup.applyUsers();
    expect(result).toEqual({ passwords_set: ['concordia', 'revisor'], restart: [GARNET_APP_CODE, 'concordia', 'revisor'] });
    const names = [HASHES_ENTRY, ...KVS_USERS.flatMap((user) => [user.passwordEntry, user.urlEntry])];
    const values = await vault.valuesOf(names);
    for (const user of KVS_USERS) {
      expect(values[user.passwordEntry]).toMatch(/^[A-Za-z0-9_-]{43}$/);
      expect(values[user.urlEntry]).toBe(kvsUrl(user.name, values[user.passwordEntry]!, 6381));
    }
    expect(parseHashes(values[HASHES_ENTRY]!)).toEqual({
      concordia: passwordHash(values.GARNET_APP_CONCORDIA_PASSWORD!),
      revisor: passwordHash(values.GARNET_APP_REVISOR_PASSWORD!),
    });
    expect(vault.bindingsFor(GARNET_APP_CODE)).toEqual([HASHES_ENTRY]);
    expect(vault.bindingsFor('concordia')).toEqual(['CONCORDIA_KVS_URL', 'DISCORD_TOKEN']);
    expect(vault.bindingsFor('revisor')).toEqual(['REVISOR_KVS_URL']);
    const garnetEnv = (await vault.envFor(GARNET_APP_CODE))!.env;
    for (const user of KVS_USERS) expect(JSON.stringify(garnetEnv)).not.toContain(values[user.passwordEntry]!);
  });

  it('is a no-op the second time and records the users without passwords', async () => {
    await setup.applyUsers();
    expect(await setup.applyUsers()).toEqual({ passwords_set: [], restart: [] });
    const list = (await vault.sharedEntries(USER_LIST_ENTRY))[0]!.value;
    const values = await vault.valuesOf(KVS_USERS.map((user) => user.passwordEntry));
    for (const password of Object.values(values)) expect(list).not.toContain(password);
    expect(JSON.parse(list).map((entry: { user: string }) => entry.user)).toEqual(['concordia', 'revisor']);
  });

  it('rotates one user: new password, hashes and URL; garnet-app restarts first', async () => {
    await setup.applyUsers();
    const before = await vault.valuesOf(['GARNET_APP_CONCORDIA_PASSWORD', 'GARNET_APP_REVISOR_PASSWORD']);
    expect(await setup.applyUsers({ rotate: ['concordia'] })).toEqual({ passwords_set: ['concordia'], restart: [GARNET_APP_CODE, 'concordia'] });
    const after = await vault.valuesOf(['GARNET_APP_CONCORDIA_PASSWORD', 'GARNET_APP_REVISOR_PASSWORD']);
    expect(after.GARNET_APP_CONCORDIA_PASSWORD).not.toBe(before.GARNET_APP_CONCORDIA_PASSWORD);
    expect(after.GARNET_APP_REVISOR_PASSWORD).toBe(before.GARNET_APP_REVISOR_PASSWORD);
    await expect(setup.applyUsers({ rotate: ['admin'] })).rejects.toThrow(/unknown KVS user/);
  });

  it('rewrites the URLs when the catalog port changes, and fails without a port', async () => {
    await setup.applyUsers();
    port = 6390;
    expect(await setup.applyUsers()).toEqual({ passwords_set: [], restart: ['concordia', 'revisor'] });
    expect((await vault.valuesOf(['REVISOR_KVS_URL'])).REVISOR_KVS_URL).toMatch(/@127\.0\.0\.1:6390$/);
    port = undefined;
    await expect(setup.applyUsers()).rejects.toThrow(/no port/);
  });

  it('completes a run that stopped after the passwords were written', async () => {
    await vault.setEntry('GARNET_APP_CONCORDIA_PASSWORD', 'left-by-an-interrupted-run');
    const result = await setup.applyUsers();
    expect(result.passwords_set).toEqual(['revisor']);
    const values = await vault.valuesOf([HASHES_ENTRY, 'CONCORDIA_KVS_URL']);
    expect(parseHashes(values[HASHES_ENTRY]!).concordia).toBe(passwordHash('left-by-an-interrupted-run'));
    expect(values.CONCORDIA_KVS_URL).toContain('left-by-an-interrupted-run');
  });

  it('puts the URLs into site overrides on a site that receives its values from the head office', async () => {
    vault.setSourcePeer('hq');
    await setup.applyUsers();
    expect(vault.bindingsFor('concordia')).toEqual([]);
    expect(vault.status().overrides.concordia?.map((item) => item.name)).toEqual(['CONCORDIA_KVS_URL']);
    expect(vault.status().overrides[GARNET_APP_CODE]?.map((item) => item.name)).toEqual([HASHES_ENTRY]);
  });

  it('reports entry names and presence, never values', async () => {
    await setup.applyUsers();
    const status = await setup.status();
    expect(status.installed).toBe(false);
    expect(status.port).toBe(6381);
    expect(status.entries.every((entry) => entry.set)).toBe(true);
    const values = await vault.valuesOf(KVS_USERS.map((user) => user.passwordEntry));
    for (const password of Object.values(values)) expect(JSON.stringify(status)).not.toContain(password);
  });
});

describe('garnet-app router', () => {
  it('validates the body and runs one operation at a time', async () => {
    let release: () => void = () => {};
    const fake = {
      status: async () => ({ installed: true, port: 6381, entries: [] }),
      applyUsers: () => new Promise((resolve) => { release = () => resolve({ passwords_set: [], restart: [] }); }),
    } as unknown as GarnetAppSetup;
    const app = buildGarnetAppRouter(() => fake);
    const bad = await app.request('/api/v1/garnet-app/users', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ rotate: ['admin'] }) });
    expect(bad.status).toBe(400);
    const first = app.request('/api/v1/garnet-app/users', { method: 'POST' });
    await new Promise((resolve) => setTimeout(resolve, 10));
    expect((await app.request('/api/v1/garnet-app/users', { method: 'POST' })).status).toBe(409);
    release();
    expect((await first).status).toBe(200);
    expect(await (await app.request('/api/v1/garnet-app')).json()).toMatchObject({ installed: true, port: 6381 });
  });
});

describe('catalog', () => {
  it('declares garnet-app as an infra node wrapper with its own port, not started before setup', async () => {
    const catalog = load(await readFile(join(__dirname, '..', '..', 'excubitor.catalog.yaml'), 'utf8')) as { services: Array<Record<string, unknown>> };
    const entry = catalog.services.find((service) => service.code === GARNET_APP_CODE)!;
    expect(entry).toMatchObject({ tier: 'infra', runtime: 'node', command: 'node dist/garnet-app/run.js', autostart: false, restart_policy: 'always' });
    expect(typeof entry.port).toBe('number');
    expect(catalog.services.filter((service) => service.port === entry.port)).toHaveLength(1);
  });
});
