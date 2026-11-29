import { readFile, writeFile } from 'node:fs/promises';
import { isAbsolute, join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { Writable } from 'node:stream';
import { z } from 'zod';
import type { Catalog } from '../catalog/loader.js';
import { BuildEnvironment, BuildRequest, sha256 } from './protocol.js';
import { runBuildProcess, type BuildInvocation } from './process.js';

export interface BuildTest {
  name: string;
  cwd: string;
  command: string;
  args: string[];
  timeoutMs: number;
}

const SiteConfig = z.object({
  environment: BuildEnvironment,
  repositories: z.record(z.array(z.object({
    name: z.string().min(1),
    cwd: z.string().refine((value) => value === '.' || value.split('/').every((part) => /^[A-Za-z0-9_.-]+$/.test(part) && part !== '..')),
    command: z.string().refine(isAbsolute),
    args: z.array(z.string()),
    timeoutMs: z.number().int().positive().max(60 * 60_000),
  })).min(1)),
});
export type SiteConfig = z.infer<typeof SiteConfig>;

export function revisorRoot(catalog: Pick<Catalog, 'services'>): string {
  const service = catalog.services.find((entry) => entry.code === 'revisor' && !entry.disabled);
  if (!service?.cwd || !isAbsolute(service.cwd)) throw new Error('revisor_checkout_unavailable');
  return service.cwd;
}

async function installedModule<T>(root: string, path: string): Promise<T> {
  return import(pathToFileURL(join(root, 'src', path)).href) as Promise<T>;
}

export interface BuildFormat {
  digestOf: (value: unknown) => string;
  normalizeInputPath: (value: string) => string;
}

export async function loadBuildFormat(root: string): Promise<BuildFormat> {
  const [canonical, policy] = await Promise.all([
    installedModule<Pick<BuildFormat, 'digestOf'>>(root, 'cloud-build/canonical.mjs'),
    installedModule<Pick<BuildFormat, 'normalizeInputPath'>>(root, 'cloud-build/input-policy.mjs'),
  ]);
  return { digestOf: canonical.digestOf, normalizeInputPath: policy.normalizeInputPath };
}

export async function readSiteConfig(path: string): Promise<SiteConfig> {
  if (!isAbsolute(path)) throw new Error('build_site_config_must_be_absolute');
  return SiteConfig.parse(JSON.parse(await readFile(path, 'utf8')));
}

export async function selectBuildTests(root: string, config: SiteConfig, request: BuildRequest,
  platform = process.platform, arch = process.arch): Promise<BuildTest[]> {
  if (platform !== 'darwin' || config.environment.os !== 'macos' ||
      !([arch, arch === 'x64' ? 'x86_64' : arch === 'arm64' ? 'aarch64' : arch].includes(config.environment.arch))) {
    throw new Error('macos_executor_environment_unavailable');
  }
  const { environmentMismatches } = await installedModule<{
    environmentMismatches: (required: BuildRequest['environment'], actual: BuildRequest['environment']) => string[];
  }>(root, 'cloud-build/environment.mjs');
  if (environmentMismatches(request.environment, config.environment).length) throw new Error('build_environment_mismatch');
  const allowed = config.repositories[request.pullRequest.repository] ?? [];
  if (new Set(request.tests).size !== request.tests.length) throw new Error('invalid_build_tests');
  return request.tests.map((name) => {
    const matches = allowed.filter((test) => test.name === name);
    if (matches.length !== 1) throw new Error('build_test_not_registered_on_site');
    return matches[0]!;
  });
}

interface TestOutcome {
  name: string;
  status: 'passed' | 'failed';
  exitCode: number;
  durationMs: number;
}

export async function runRevisorBuild(root: string, directory: string, request: BuildRequest, digest: string,
  environment: BuildRequest['environment'], tests: BuildTest[], now: () => number = Date.now, signal?: AbortSignal): Promise<void> {
  const { runRegisteredTests } = await installedModule<{
    runRegisteredTests: (input: {
      worktreePath: string; testCases: BuildTest[]; execute: ReturnType<typeof runBuildProcess>;
      env: NodeJS.ProcessEnv; now: () => number;
    }) => Promise<TestOutcome[]>;
  }>(root, 'ci.mjs');
  const started = now();
  const deadline = Date.parse(request.expiresAt);
  if (started >= deadline) throw new Error('request_expired_before_execution');
  const chunks: Buffer[] = [];
  const execute = runBuildProcess(chunks, deadline, now, signal);
  const outcomes = await runRegisteredTests({
    worktreePath: join(directory, 'inputs'), testCases: tests, execute,
    env: buildEnvironment(), now,
  });
  const finished = now();
  if (finished > deadline) throw new Error('request_expired_during_execution');
  const log = Buffer.concat(chunks);
  const failure = outcomes.find((test) => test.status !== 'passed');
  const result = {
    schema: 'revisor.cloud-build.result/1',
    requestId: request.requestId,
    shardId: request.shardId,
    headSha: request.headSha,
    requestDigest: digest,
    nonce: request.nonce,
    environment,
    startedAt: new Date(started).toISOString(),
    finishedAt: new Date(finished).toISOString(),
    durationMs: finished - started,
    status: failure ? 'failed' : 'passed',
    exitCode: failure?.exitCode ?? 0,
    tests: outcomes.map(({ name, status, exitCode, durationMs }) => ({ name, status, exitCode, durationMs })),
    log: { file: 'build.log', size: log.length, sha256: sha256(log) },
  };
  await writeFile(join(directory, 'build.log'), log, { flag: 'wx', mode: 0o600 });
  await writeFile(join(directory, 'result.json'), JSON.stringify(result), { flag: 'wx', mode: 0o600 });
}

function buildEnvironment(): BuildInvocation['env'] {
  const env: NodeJS.ProcessEnv = {};
  for (const key of ['PATH', 'LANG', 'LC_ALL', 'TMPDIR', 'DEVELOPER_DIR', 'SDKROOT']) {
    if (process.env[key] !== undefined) env[key] = process.env[key];
  }
  return env;
}

export async function ingestRevisorBuild(root: string, exchange: string, directory: string): Promise<unknown> {
  const { runCloudBuildCommand } = await installedModule<{
    runCloudBuildCommand: (args: string[], deps: { stdout: Writable }) => Promise<number | null>;
  }>(root, 'cloud-build/command.mjs');
  let output = '';
  const stdout = new Writable({
    write(chunk: Buffer, _encoding, done) {
      output += chunk.toString('utf8');
      done();
    },
  });
  try {
    const code = await runCloudBuildCommand(['cloud-build', 'ingest', '--exchange', exchange, '--result', directory], { stdout });
    if (code !== 0 && code !== 2) throw new Error('revisor_ingest_failed');
    return JSON.parse(output) as unknown;
  } finally {
    stdout.destroy();
  }
}
