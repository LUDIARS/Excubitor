/**
 * Runs the real Garnet (pinned release and .NET runtime) on a throwaway port with a
 * throwaway working folder, through the same start path as catalog garnet-app.
 * Set GARNET_APP_TEST_ROOT to a root where `npm run garnet-app -- install` ran
 * (EXCUBITOR_GARNET_APP_ROOT); skipped otherwise. Never touches a running instance.
 */
import { execFileSync } from 'node:child_process';
import { mkdir, mkdtemp, readdir, rm, stat } from 'node:fs/promises';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { join, relative } from 'node:path';
import { Writable } from 'node:stream';
import { Redis } from 'ioredis';
import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import { system32 } from '../secret-launcher/system-tool.js';
import type { ServiceResult } from '../secret-launcher/launch.js';
import { createKeyStore } from '../vault/keystore.js';
import { Vault } from '../vault/vault.js';
import { GARNET_APP_CODE, garnetAppPaths, type GarnetAppPaths } from './paths.js';
import { MEMORY_LIMIT } from './server-args.js';
import { startGarnetApp } from './server.js';
import { GarnetAppSetup } from './setup.js';
import { HASHES_ENTRY, KVS_USERS } from './users.js';

const ROOT = process.env.GARNET_APP_TEST_ROOT;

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

/** Every file under dir with its size and mtime, to show that nothing was added or changed. */
async function snapshot(dir: string): Promise<Record<string, string>> {
  const out: Record<string, string> = {};
  for (const entry of await readdir(dir, { recursive: true, withFileTypes: true })) {
    const path = join(entry.parentPath, entry.name);
    const info = await stat(path);
    out[relative(dir, path)] = entry.isDirectory() ? 'dir' : `${info.size}:${info.mtimeMs}`;
  }
  return out;
}

/** Pids of processes whose command line contains the value (read the way any local process can). */
function pidsWithInCommandLine(value: string): string {
  const script = 'Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -and $_.CommandLine.Contains($env:PROBE_VALUE) } | ForEach-Object { $_.ProcessId }';
  return execFileSync(system32('WindowsPowerShell\\v1.0\\powershell.exe'), ['-NoProfile', '-NonInteractive', '-Command', script], {
    env: { ...process.env, PROBE_VALUE: value }, encoding: 'utf8', windowsHide: true,
  }).trim();
}

function commandLineOf(pid: number): string {
  return execFileSync(system32('WindowsPowerShell\\v1.0\\powershell.exe'), ['-NoProfile', '-NonInteractive', '-Command',
    `(Get-CimInstance Win32_Process -Filter "ProcessId=${Number(pid)}").CommandLine`], { encoding: 'utf8', windowsHide: true }).trim();
}

function client(url: string): Redis {
  // INFO is denied to app users, so the ready check (which calls INFO) is off.
  return new Redis(url, { lazyConnect: true, enableReadyCheck: false, maxRetriesPerRequest: 0, retryStrategy: () => null });
}

async function authError(url: string): Promise<string> {
  const redis = client(url);
  // ioredis reports the server's AUTH reply on 'error' and then closes the connection.
  const errors: string[] = [];
  redis.on('error', (error: Error) => errors.push(error.message));
  try {
    await redis.connect();
    await redis.get('concordia:probe');
    return 'connected';
  } catch (error) {
    return [...errors, (error as Error).message].join('; ');
  } finally {
    redis.disconnect();
  }
}

describe.skipIf(!ROOT || process.platform !== 'win32')('garnet-app with the real Garnet', () => {
  let tmp: string;
  let port: number;
  let paths: GarnetAppPaths;
  let vault: Vault;
  let setup: GarnetAppSetup;
  let server: ServiceResult | undefined;
  let installBefore: Record<string, string>;
  const out = sink();
  const clients: Redis[] = [];
  const secretDir = () => join(tmp, 'secret');

  async function values(): Promise<Record<string, string>> {
    return vault.valuesOf([HASHES_ENTRY, ...KVS_USERS.flatMap((user) => [user.passwordEntry, user.urlEntry])]);
  }

  async function start(): Promise<void> {
    const env = (await vault.envFor(GARNET_APP_CODE))!.env;
    server = await startGarnetApp({ paths, port, env: { ...process.env, ...env }, secretDir: secretDir(), stdout: out.stream, stderr: out.stream });
  }

  async function stop(): Promise<void> {
    if (!server) return;
    server.stop();
    await server.exited.catch(() => {});
    server = undefined;
  }

  async function connected(url: string): Promise<Redis> {
    const redis = client(url);
    clients.push(redis);
    await redis.connect();
    return redis;
  }

  beforeAll(async () => {
    tmp = await mkdtemp(join(tmpdir(), 'ex-garnet-it-'));
    port = await freePort();
    paths = { ...garnetAppPaths({ EXCUBITOR_GARNET_APP_ROOT: ROOT }), workDir: join(tmp, 'work') };
    installBefore = await snapshot(join(ROOT!, 'bin'));
    vault = new Vault({ dir: join(tmp, 'vault'), keyStore: createKeyStore(join(tmp, 'vault'), 'linux') });
    setup = new GarnetAppSetup({ vault: () => vault, port: () => port, paths });
    await setup.applyUsers();
    await mkdir(secretDir(), { recursive: true });
    await start();
  }, 120_000);

  afterAll(async () => {
    for (const redis of clients) redis.disconnect();
    await stop();
    if (tmp) await rm(tmp, { recursive: true, force: true });
  }, 60_000);

  it('refuses clients without a password or with a wrong one', async () => {
    expect(await authError(`redis://127.0.0.1:${port}`)).toMatch(/NOAUTH/);
    expect(await authError(`redis://concordia:wrong@127.0.0.1:${port}`)).toMatch(/WRONGPASS/);
    const { GARNET_APP_REVISOR_PASSWORD: revisorPassword } = await values();
    expect(await authError(`redis://concordia:${encodeURIComponent(revisorPassword!)}@127.0.0.1:${port}`)).toMatch(/WRONGPASS/);
  });

  it('runs the commands the services use: SET NX PX, INCR / EXPIRE, hashes, MULTI', async () => {
    const redis = await connected((await values()).CONCORDIA_KVS_URL!);
    expect(await redis.set('concordia:lease', 'a', 'PX', 5000, 'NX')).toBe('OK');
    expect(await redis.set('concordia:lease', 'b', 'PX', 5000, 'NX')).toBeNull();
    const pttl = await redis.pttl('concordia:lease');
    expect(pttl).toBeGreaterThan(0);
    expect(pttl).toBeLessThanOrEqual(5000);
    expect(await redis.incr('concordia:rate')).toBe(1);
    expect(await redis.expire('concordia:rate', 60)).toBe(1);
    expect(await redis.ttl('concordia:rate')).toBeGreaterThan(0);
    expect(await redis.hset('concordia:presence', { session: 'a', state: 'busy' })).toBe(2);
    expect(await redis.expire('concordia:presence', 60)).toBe(1);
    expect(await redis.hgetall('concordia:presence')).toEqual({ session: 'a', state: 'busy' });
    expect(await redis.multi().incr('concordia:tx').expire('concordia:tx', 60).exec()).toEqual([[null, 1], [null, 1]]);
    expect(await redis.set('concordia:short', 'x', 'PX', 200)).toBe('OK');
    await new Promise((resolve) => setTimeout(resolve, 400));
    expect(await redis.get('concordia:short')).toBeNull();
    expect(await redis.del('concordia:lease')).toBe(1);
  });

  it('delivers pub/sub between users, by channel and by pattern', async () => {
    const urls = await values();
    const subscriber = await connected(urls.REVISOR_KVS_URL!);
    const publisher = await connected(urls.CONCORDIA_KVS_URL!);
    const received: string[] = [];
    subscriber.on('message', (channel, message) => received.push(`${channel}=${message}`));
    subscriber.on('pmessage', (_pattern, channel, message) => received.push(`p:${channel}=${message}`));
    await subscriber.subscribe('concordia:events');
    await subscriber.psubscribe('concordia:ev*');
    expect(await publisher.publish('concordia:events', 'changed')).toBe(2);
    await new Promise((resolve) => setTimeout(resolve, 300));
    expect(received.sort()).toEqual(['concordia:events=changed', 'p:concordia:events=changed']);
  });

  it('denies admin and dangerous commands and keeps Lua off', async () => {
    const redis = await connected((await values()).REVISOR_KVS_URL!);
    const denied = [
      ['CONFIG', 'GET', 'port'], ['ACL', 'LIST'], ['ACL', 'SAVE'], ['FLUSHALL'], ['FLUSHDB'], ['KEYS', '*'], ['SAVE'], ['BGSAVE'],
      ['DEBUG', 'OBJECT', 'x'], ['MONITOR'], ['CLIENT', 'LIST'], ['INFO'], ['REPLICAOF', 'NO', 'ONE'], ['COMMITAOF'],
    ];
    for (const command of denied) {
      await expect(redis.call(command[0]!, ...command.slice(1)), command.join(' ')).rejects.toThrow(/NOPERM/);
    }
    await expect(redis.eval('return 1', 0)).rejects.toThrow(/Lua scripting support disabled/);
  });

  it('keeps passwords and hashes off every command line and out of the output; the ACL file is gone', async () => {
    const all = await values();
    const garnetLine = commandLineOf(server!.child.pid!);
    expect(garnetLine).toContain('--acl-file');
    expect(garnetLine).toMatch(new RegExp(`--memory ${MEMORY_LIMIT}`));
    expect(garnetLine).toMatch(new RegExp(`--port ${port}`));
    const hashes = Object.values(JSON.parse(all[HASHES_ENTRY]!) as Record<string, string>);
    for (const value of [...KVS_USERS.map((user) => all[user.passwordEntry]!), ...hashes]) {
      expect(garnetLine).not.toContain(value);
      expect(pidsWithInCommandLine(value)).toBe('');
      expect(out.text()).not.toContain(value);
    }
    expect(await readdir(join(secretDir()))).toEqual([]);
  });

  it('writes nothing to disk: the working folder stays empty and the install is unchanged after writes and a stop', async () => {
    const redis = await connected((await values()).CONCORDIA_KVS_URL!);
    const pipeline = redis.pipeline();
    for (let i = 0; i < 2000; i += 1) pipeline.set(`concordia:bulk:${i}`, 'x'.repeat(512), 'EX', 600);
    await pipeline.exec();
    await new Promise((resolve) => setTimeout(resolve, 1500));
    expect(await readdir(paths.workDir)).toEqual([]);
    for (const r of clients) r.disconnect();
    clients.length = 0;
    await stop();
    expect(await readdir(paths.workDir)).toEqual([]);
    expect(await readdir(secretDir())).toEqual([]);
    expect(await snapshot(join(ROOT!, 'bin'))).toEqual(installBefore);
  }, 60_000);

  it('starts again empty, and a rotated password replaces the old one', async () => {
    const before = await values();
    await setup.applyUsers({ rotate: ['concordia'] });
    await start();
    const after = await values();
    expect(await authError(before.CONCORDIA_KVS_URL!)).toMatch(/WRONGPASS/);
    const redis = await connected(after.CONCORDIA_KVS_URL!);
    expect(await redis.get('concordia:bulk:1')).toBeNull();
    expect(await redis.set('concordia:after', '1', 'EX', 60)).toBe('OK');
    const revisor = await connected(after.REVISOR_KVS_URL!);
    expect(await revisor.set('revisor:after', '1', 'EX', 60)).toBe('OK');
  }, 60_000);
});
