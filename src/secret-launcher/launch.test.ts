import { execFileSync, spawn } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { mkdtemp, readdir, rm, writeFile } from 'node:fs/promises';
import { createServer, type AddressInfo } from 'node:net';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { PassThrough, Readable, Writable } from 'node:stream';
import { buffer as collectBytes } from 'node:stream/consumers';
import { fileURLToPath } from 'node:url';
import { afterEach, beforeEach, describe, expect, it } from 'vitest';
import { childEnv, readSecrets } from './env-secrets.js';
import { launchWithSecretFiles, type LaunchOptions } from './launch.js';
import { currentUserSid, defaultSecretDir, ensurePrivateDir, readDirAces } from './private-dir.js';
import { tcpReady } from './readiness.js';
import { REDACTED, createRedactor } from './redactor.js';
import { sweepLeftovers, writeSecretFile } from './secret-file.js';
import { system32 } from './system-tool.js';

const fixtures = join(dirname(fileURLToPath(import.meta.url)), 'test-fixtures');
const fakeServer = join(fixtures, 'fake-server.mjs');
const isWindows = process.platform === 'win32';
const powershell = () => system32('WindowsPowerShell\\v1.0\\powershell.exe');

function sink() {
  const chunks: string[] = [];
  const stream = new Writable({ write(chunk, _enc, done) { chunks.push(String(chunk)); done(); } });
  return { stream, text: () => chunks.join('') };
}

function freePort(): Promise<number> {
  return new Promise((resolve, reject) => {
    const server = createServer();
    server.once('error', reject);
    server.listen(0, '127.0.0.1', () => {
      const { port } = server.address() as AddressInfo;
      server.close(() => resolve(port));
    });
  });
}

const newPassword = () => `pw-${randomBytes(18).toString('base64url')}`;

/** Ids of every process whose command line contains the value (handed to PowerShell via env, not argv). */
function processesWithValueOnCommandLine(value: string): string {
  const script = 'Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -and $_.CommandLine.Contains($env:PROBE_VALUE) } | ForEach-Object { $_.ProcessId }';
  return execFileSync(powershell(), ['-NoProfile', '-NonInteractive', '-Command', script], {
    env: { ...process.env, PROBE_VALUE: value }, encoding: 'utf8', windowsHide: true,
  }).trim();
}

function commandLineOf(pid: number): string {
  return execFileSync(powershell(), ['-NoProfile', '-NonInteractive', '-Command',
    `(Get-CimInstance Win32_Process -Filter "ProcessId=${Number(pid)}").CommandLine`], { encoding: 'utf8', windowsHide: true }).trim();
}

describe('createRedactor', () => {
  it('masks secrets in text and across stream chunk boundaries', async () => {
    const secret = `value-${randomBytes(8).toString('hex')}`;
    const redactor = createRedactor([secret, 'other']);
    expect(redactor.redact(`a ${secret} b other`)).toBe(`a ${REDACTED} b ${REDACTED}`);
    const out = sink();
    const stream = redactor.stream();
    stream.pipe(out.stream);
    // The value (22 characters) is cut at several places, once across the newline.
    const text = `x=${secret}\nnext ${secret} end`;
    for (const [from, to] of [[0, 5], [5, 11], [11, 30], [30, 41], [41, text.length]] as const) stream.write(text.slice(from, to));
    stream.end();
    await new Promise((done) => out.stream.on('finish', done));
    expect(out.text()).toBe(`x=${REDACTED}\nnext ${REDACTED} end`);
  });

  it('does not hold back output that cannot be the start of a secret', () => {
    const stream = createRedactor(['abcdef']).stream();
    let emitted = '';
    stream.on('data', (chunk) => { emitted += chunk; });
    stream.write('line one\n');
    expect(emitted).toBe('line one\n');
  });
});

describe('readSecrets / childEnv', () => {
  it('names missing variables without printing any value', () => {
    expect(() => readSecrets({ A_PASSWORD: 'value-1', B_PASSWORD: ' ' }, ['A_PASSWORD', 'B_PASSWORD']))
      .toThrowError(/B_PASSWORD/);
    try {
      readSecrets({ A_PASSWORD: 'value-1' }, ['A_PASSWORD', 'B_PASSWORD']);
    } catch (error) {
      expect((error as Error).message).not.toContain('value-1');
    }
  });

  it("removes the secret variables from the program's environment", () => {
    expect(childEnv({ PATH: 'p', A_PASSWORD: 'x', a_password: 'y' }, ['A_PASSWORD'])).toEqual({ PATH: 'p' });
  });
});

describe('secret files', () => {
  let dir: string;
  beforeEach(async () => { dir = await mkdtemp(join(tmpdir(), 'secret-file-')); });
  afterEach(async () => { await rm(dir, { recursive: true, force: true }); });

  it('sweeps only files the launcher created', async () => {
    await writeSecretFile(dir, 'password=old', '.conf');
    await writeFile(join(dir, 'keep.txt'), 'not ours');
    expect(await sweepLeftovers(dir)).toEqual({ removed: 1, failed: 0 });
    expect(await readdir(dir)).toEqual(['keep.txt']);
  });
});

describe.skipIf(!isWindows)('ensurePrivateDir (Windows ACL)', () => {
  let root: string;
  beforeEach(async () => { root = await mkdtemp(join(tmpdir(), 'secret-dir-')); });
  afterEach(async () => { await rm(root, { recursive: true, force: true }); });

  it('limits the directory to the launching user only, without inherited entries', async () => {
    const dir = join(root, 'a', 'b');
    await ensurePrivateDir(dir);
    const { protectedDacl, aces } = await readDirAces(dir);
    expect(protectedDacl).toBe(true);
    expect(aces.map(({ type, sid }) => ({ type, sid }))).toEqual([{ type: 'A', sid: await currentUserSid() }]);
  });
});

describe('defaultSecretDir', () => {
  it("puts the directory under the user's local app data, outside any repository", () => {
    expect(defaultSecretDir('pg-local-initdb', { LOCALAPPDATA: 'C:\\Users\\u\\AppData\\Local' }, 'win32'))
      .toBe(join('C:\\Users\\u\\AppData\\Local', 'LUDIARS', 'secret-launch', 'pg-local-initdb'));
    expect(() => defaultSecretDir('../x')).toThrowError(/launch name/);
  });
});

describe('launchWithSecretFiles', () => {
  let dir: string;
  let password: string;
  let out: ReturnType<typeof sink>;
  let err: ReturnType<typeof sink>;
  beforeEach(async () => {
    dir = join(await mkdtemp(join(tmpdir(), 'secret-launch-')), 'secrets');
    password = newPassword();
    out = sink();
    err = sink();
  });
  afterEach(async () => { await rm(dirname(dir), { recursive: true, force: true }); });

  const base = (overrides: Partial<LaunchOptions> = {}): LaunchOptions => ({
    name: 'launch-test',
    secretEnv: ['TEST_LAUNCH_PASSWORD'],
    env: { ...process.env, TEST_LAUNCH_PASSWORD: password },
    files: [{ key: 'config', extension: '.conf', render: (secrets) => `password=${secrets.TEST_LAUNCH_PASSWORD}\n` }],
    command: process.execPath,
    args: () => [],
    secretDir: dir,
    stdout: out.stream,
    stderr: err.stream,
    ...overrides,
  });
  const logs = () => out.text() + err.text();

  it('once: hands the file to the program, masks its output and deletes the file', async () => {
    const result = await launchWithSecretFiles({
      ...base({ args: (paths) => [fakeServer, '--config', paths.config!, '--exit', '0', '--secret-env', 'TEST_LAUNCH_PASSWORD'] }),
      mode: 'once',
    });
    expect(result.code).toBe(0);
    expect(out.text()).toContain(`loaded config: password=${REDACTED}`);
    expect(out.text()).toContain('secret env visible: false');
    expect(logs()).not.toContain(password);
    expect(await readdir(dir)).toEqual([]);
  });

  it('once: passes several files and a path-only env, and deletes them all', async () => {
    const script = 'const fs=require("fs");console.log(fs.readFileSync(process.argv[1],"utf8").length>0, fs.readFileSync(process.env.SECOND_FILE,"utf8").includes("second"))';
    const result = await launchWithSecretFiles({
      ...base({
        files: [
          { key: 'first', render: (secrets) => secrets.TEST_LAUNCH_PASSWORD! },
          { key: 'second', extension: '.sql', render: () => 'second\n' },
        ],
        args: (paths) => ['-e', script, paths.first!],
        extraEnv: (paths) => ({ SECOND_FILE: paths.second! }),
      }),
      mode: 'once',
    });
    expect(result.code).toBe(0);
    expect(out.text().trim()).toBe('true true');
    expect(await readdir(dir)).toEqual([]);
  });

  it('once: deletes the file when the program fails', async () => {
    const result = await launchWithSecretFiles({ ...base({ args: (paths) => [fakeServer, '--config', paths.config!, '--exit', '3'] }), mode: 'once' });
    expect(result.code).toBe(3);
    expect(await readdir(dir)).toEqual([]);
  });

  it('service: deletes the file when the program exits before it is ready', async () => {
    const port = await freePort();
    await expect(launchWithSecretFiles(base({
      args: (paths) => [fakeServer, '--config', paths.config!, '--exit', '5'],
      ready: tcpReady({ port }),
    }))).rejects.toThrowError(/exited before it was ready/);
    expect(await readdir(dir)).toEqual([]);
    expect(logs()).not.toContain(password);
  });

  it('service: deletes the file when the program cannot be started', async () => {
    await expect(launchWithSecretFiles(base({ command: join(dir, 'missing.exe'), ready: tcpReady({ port: 1 }) })))
      .rejects.toThrowError(/could not start/);
    expect(await readdir(dir)).toEqual([]);
  });

  it('service: stops the program and deletes the file when it never becomes ready', async () => {
    const port = await freePort();
    await expect(launchWithSecretFiles(base({
      // The program runs, but the check never passes.
      args: (paths) => [fakeServer, '--config', paths.config!, '--port', String(port)],
      ready: async ({ signal }) => { await new Promise((done) => signal.addEventListener('abort', done)); },
      readyTimeoutMs: 500,
    }))).rejects.toThrowError(/not ready within 500 ms/);
    expect(await readdir(dir)).toEqual([]);
  });

  it('does not write a file and masks the message when rendering fails', async () => {
    const attempt = launchWithSecretFiles({
      ...base({ files: [{ key: 'config', render: (secrets) => { throw new Error(`bad value ${secrets.TEST_LAUNCH_PASSWORD}`); } }] }),
      mode: 'once',
    });
    await expect(attempt).rejects.toThrowError(REDACTED);
    await expect(attempt).rejects.not.toThrowError(password);
    expect(await readdir(dir)).toEqual([]);
  });

  it('once: feeds stdin and hands raw stdout bytes over unredacted, then deletes the file', async () => {
    const script = 'process.stdin.on("data",(c)=>process.stdout.write(Buffer.from(c).reverse()));process.stdin.on("end",()=>process.stdout.write(Buffer.from([0,255])))';
    const raw = new PassThrough();
    const bytes = collectBytes(raw);
    const result = await launchWithSecretFiles({
      ...base({ args: () => ['-e', script] }),
      mode: 'once',
      stdin: Readable.from([Buffer.from([1, 2, 3])]),
      rawStdout: raw,
    });
    expect(result.code).toBe(0);
    expect([...await bytes]).toEqual([3, 2, 1, 0, 255]);
    expect(await readdir(dir)).toEqual([]);
  });

  it('once: stops the program when the stdin source fails', async () => {
    const source = new PassThrough();
    const run = launchWithSecretFiles({
      ...base({ args: () => ['-e', 'process.stdin.resume();setTimeout(()=>{},60000)'] }),
      mode: 'once',
      stdin: source,
    });
    setTimeout(() => source.destroy(new Error('source failed')), 200);
    const result = await run;
    expect(result.code === 0 && result.signal === null).toBe(false);
    expect(await readdir(dir)).toEqual([]);
  });

  it('refuses stdin / rawStdout in service mode', async () => {
    await expect(launchWithSecretFiles(base({ ready: tcpReady({ port: 1 }), rawStdout: new PassThrough() }))).rejects.toThrow(/once mode/);
  });

  it('removes a file left by a launch that was killed, before writing a new one', async () => {
    await ensurePrivateDir(dir);
    await writeSecretFile(dir, 'password=left-over', '.conf');
    const result = await launchWithSecretFiles({ ...base({ args: (paths) => [fakeServer, '--config', paths.config!, '--exit', '0'] }), mode: 'once' });
    expect(result.swept).toEqual({ removed: 1, failed: 0 });
    expect(err.text()).toMatch(/removed 1 secret file/);
    expect(await readdir(dir)).toEqual([]);
  });
});

describe.skipIf(!isWindows)('launcher process (end to end)', () => {
  it('keeps the password off every command line and out of the logs, and leaves no file', async () => {
    const root = await mkdtemp(join(tmpdir(), 'secret-launch-e2e-'));
    const dir = join(root, 'secrets');
    const password = newPassword();
    const port = await freePort();
    const launcher = spawn(process.execPath, ['--import', 'tsx', join(fixtures, 'run-launch.ts'), dir, String(port)], {
      env: { ...process.env, TEST_LAUNCH_PASSWORD: password }, windowsHide: true,
    });
    let output = '';
    launcher.stdout.on('data', (chunk) => { output += chunk; });
    launcher.stderr.on('data', (chunk) => { output += chunk; });
    try {
      const childPid = await new Promise<number>((resolve, reject) => {
        const timer = setTimeout(() => reject(new Error(`launcher not ready: ${output}`)), 30_000);
        launcher.stdout.on('data', () => {
          const match = output.match(/child pid (\d+)/);
          if (match) { clearTimeout(timer); resolve(Number(match[1])); }
        });
        launcher.once('exit', (code) => reject(new Error(`launcher exited ${code}: ${output}`)));
      });
      // Positive control: the probe can read command lines (the child's holds the file path).
      expect(commandLineOf(childPid)).toContain('--config');
      expect(processesWithValueOnCommandLine(password)).toBe('');
      expect(await readdir(dir)).toEqual([]);
      expect(output).toContain('secret env visible: false');
      expect(output).toContain('ready; secret files deleted');
      expect(output).not.toContain(password);
    } finally {
      execFileSync(system32('taskkill.exe'), ['/PID', String(launcher.pid), '/T', '/F'], { stdio: 'ignore' });
      await rm(root, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 });
    }
  }, 60_000);
});
