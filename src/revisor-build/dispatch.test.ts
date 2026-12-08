import { mkdtemp, mkdir, readFile, realpath, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import type { MiddlewareHandler } from 'hono';
import type { Catalog } from '../catalog/loader.js';
import { resetDbClientForTests } from '../db/client.js';
import { closeDb, openDb } from '../db/index.js';
import type { PeerCallResult } from '../federation/client.js';
import { createOperationRunner, type OperationRunner } from '../federation/operations/runner.js';
import { listRecentOperations } from '../federation/operations/store.js';
import type { FederationCaller, FederationEnv } from '../federation/peer-auth.js';
import type { RemotePeer } from '../federation/store.js';
import { buildRevisorMeshRoutes } from './mesh-routes.js';
import { BUILD_ACTION, BuildRequest, MESH_BUILD_PATH, buildOperationId, sha256 } from './protocol.js';
import { dispatchBuild } from './source.js';

vi.mock('./revisor.js', async (original) => ({
  ...await original<typeof import('./revisor.js')>(),
  selectBuildTests: vi.fn(async () => [{
    name: 'build', cwd: '.', command: process.execPath,
    args: ['-e', 'process.stdout.write(require("node:fs").readFileSync("source.txt"))'], timeoutMs: 10_000,
  }]),
}));

const peer: RemotePeer = {
  id: 'macos', name: 'macOS', base_url: 'https://example.test', token: '', enabled: true,
  cf_access_id: null, cf_access_secret: null, last_ok_at: null, last_error: null, created_at: 0, updated_at: 0,
};
const sourceBytes = Buffer.from('build source\n', 'utf8');
const digestOf = (value: unknown): string => sha256(JSON.stringify(value));
const issuedAt = Date.now() - 10_000;
const expiresAt = issuedAt + 10 * 60_000;
const requestId = 'pr-head-run-1of1';
const environment = { os: 'macos', arch: 'arm64', toolchain: { name: 'clang', version: '17' } };

let root: string;
let runner: OperationRunner | undefined;
const put = async (file: string, value: string | Buffer): Promise<void> => {
  await mkdir(dirname(file), { recursive: true });
  await writeFile(file, value);
};

async function exchange(os = 'macos', deadline = expiresAt): Promise<void> {
  const request = {
    schema: 'revisor.cloud-build.request/1', requestId, headSha: 'a'.repeat(40), shardId: '1of1',
    runId: 'run', shard: { index: 0, count: 1 },
    nonce: 'b'.repeat(32), pullRequest: { id: 'pr', number: 1, repository: 'LUDIARS/Example' },
    tests: ['build'], environment: { ...environment, os },
    issuedAt: new Date(issuedAt).toISOString(), expiresAt: new Date(deadline).toISOString(),
    inputs: [{ path: 'source.txt', size: sourceBytes.length, sha256: sha256(sourceBytes), gitBlob: 'c'.repeat(40) }],
  };
  await put(join(root, 'requests', requestId + '.json'), JSON.stringify(request));
  await put(join(root, 'outbox', requestId, 'inputs', 'source.txt'), sourceBytes);
}

function input(reconcileOnly = false) {
  return { requestId, exchange: root, revisor: root, peerId: peer.id, reconcileOnly };
}

function stubs() {
  return {
    now: () => issuedAt + 1, findPeer: vi.fn((): RemotePeer | null => peer), approve: vi.fn(),
    loadFormat: vi.fn(async () => ({ digestOf, normalizeInputPath: (path: string) => path })),
    submit: vi.fn(async (_peer: RemotePeer, _body: string): Promise<PeerCallResult<unknown>> => ({
      ok: false, status: null, data: null, error: 'timeout',
    })),
    fetchResult: vi.fn(async (_peer: RemotePeer, _id: string): Promise<PeerCallResult<unknown>> => ({
      ok: false, status: 404, data: null, error: 'not_found',
    })),
    ingest: vi.fn(async (_root: string, _exchange: string, _directory: string): Promise<unknown> => ({
      classification: 'passed',
    })),
  };
}

beforeEach(async () => {
  // A short (8.3) TEMP such as C:\Users\ABCDEF~1 becomes %7E in the module URL and the import fails; use the long path.
  root = await realpath(await mkdtemp(join(tmpdir(), 'revisor-build-unit-')));
});

afterEach(async () => {
  runner?.stop();
  await runner?.idle();
  runner = undefined;
  closeDb();
  resetDbClientForTests();
  vi.unstubAllEnvs();
  await rm(root, { recursive: true, force: true });
});

describe('Revisor build exchange', () => {
  it('accepts a macOS build through federation operations and passes result and log to the origin Revisor verifier', async () => {
    openDb(':memory:');
    await exchange();
    const config = join(root, 'site.json');
    vi.stubEnv('EXCUBITOR_REVISOR_BUILD_SITE_CONFIG', config);
    vi.stubEnv('EXCUBITOR_REVISOR_BUILD_STATE', join(root, 'site'));
    await put(config, JSON.stringify({ environment, repositories: {} }));
    await put(join(root, 'src/cloud-build/canonical.mjs'),
      'import { createHash } from "node:crypto"; export const digestOf = value => createHash("sha256").update(JSON.stringify(value)).digest("hex");');
    await put(join(root, 'src/cloud-build/input-policy.mjs'), 'export const normalizeInputPath = value => value;');
    await put(join(root, 'src/ci.mjs'), `
      export async function runRegisteredTests({ worktreePath, testCases, env, execute }) {
        const [test] = testCases;
        const result = await execute({ ...test, cwd: worktreePath, env });
        return [{ name: test.name, status: result.ok ? 'passed' : 'failed', exitCode: result.exitCode, durationMs: 1 }];
      }
    `);
    const catalog = { services: [{ code: 'revisor', cwd: root }] } as Catalog;
    const getCatalog = () => catalog;
    runner = createOperationRunner({ getCatalog, findPeer: () => null });
    const hq: FederationCaller = {
      peerId: 'hq', peerName: 'HQ', claimedNode: null, subject: 'hq/excubitor', audience: 'macos/excubitor',
      authMode: 'cr-v1', expiresAt: Date.now() + 60_000, grants: [
        { action: 'operation:revisor-build', resource: 'service:revisor' },
        { action: 'monitor', resource: 'node:macos/excubitor' },
      ],
      // 実行直前の再認可 (consumeOperationPermit) が同じ許可を返す本物の caller と同じ形にする。
      reauthorize: async () => hq,
    };
    const auth: MiddlewareHandler<FederationEnv> = async (context, next) => {
      context.set('federationCaller', context.req.header('x-test-other-peer') ? { ...hq, peerId: 'other' } : hq);
      await next();
    };
    const app = buildRevisorMeshRoutes({ getCatalog, runner, auth, platform: 'darwin' });
    const call = async (path: string, body?: string): Promise<PeerCallResult<unknown>> => {
      const response = await app.request(path, body ? { method: 'POST', body } : undefined);
      return { ok: response.ok, status: response.status, data: await response.json(), error: null };
    };
    const deps = stubs();
    deps.submit.mockImplementation((_peer, body) => call(MESH_BUILD_PATH, body));
    deps.fetchResult.mockImplementation((_peer, id) => call(MESH_BUILD_PATH + '/' + id));
    const raw: unknown = JSON.parse(await readFile(join(root, 'requests', requestId + '.json'), 'utf8'));
    const request = BuildRequest.parse(raw);
    deps.ingest.mockImplementation(async (_revisor, exchangeRoot, directory) => {
      expect(exchangeRoot).toBe(root);
      const result = JSON.parse(await readFile(join(directory, 'result.json'), 'utf8'));
      const log = await readFile(join(directory, 'build.log'));
      expect(log).toEqual(sourceBytes);
      expect(result).toMatchObject({
        schema: 'revisor.cloud-build.result/1', requestId, headSha: request.headSha, shardId: request.shardId,
        nonce: request.nonce, environment, requestDigest: digestOf(raw), status: 'passed', exitCode: 0,
        log: { file: 'build.log', size: log.length, sha256: sha256(log) }, tests: [{ name: 'build', status: 'passed' }],
      });
      return { classification: 'passed', guarantee: 'executor-reported' };
    });
    const id = buildOperationId(requestId);
    await expect(dispatchBuild(input(), deps)).resolves.toMatchObject({ status: 'accepted', operationId: id });
    await runner.idle();
    const duplicate = await call(MESH_BUILD_PATH, deps.submit.mock.calls[0]![1]);
    expect(duplicate.status).toBe(202);
    expect(listRecentOperations(10)).toHaveLength(1);
    const forbidden = await app.request(MESH_BUILD_PATH + '/' + id, { headers: { 'x-test-other-peer': '1' } });
    expect(forbidden.status).toBe(404);
    await expect(dispatchBuild(input(true), deps)).resolves.toMatchObject({
      status: 'ingested', operationId: id, verdict: { classification: 'passed' },
    });
    expect(deps.ingest).toHaveBeenCalledOnce();
  });

  it('pins an uncertain submission to its original peer and never resends across calls', async () => {
    await exchange();
    const deps = stubs();
    await expect(dispatchBuild(input(), deps)).resolves.toMatchObject({ status: 'unknown', reason: 'timeout' });
    deps.now = () => expiresAt + 1;
    await expect(dispatchBuild({ ...input(), peerId: 'other' }, deps)).resolves.toMatchObject({
      status: 'unknown', reason: 'expired_result_unknown',
    });
    expect(deps.findPeer).toHaveBeenLastCalledWith(peer.id);
    expect(deps.submit).toHaveBeenCalledOnce();
    expect(deps.fetchResult).toHaveBeenCalledWith(peer, buildOperationId(requestId));
  });

  it('reports Linux, expiry and peer absence without sending a build', async () => {
    const deps = stubs();
    await exchange('linux');
    await expect(dispatchBuild(input(), deps)).resolves.toMatchObject({ reason: 'codex_cloud_transport_unavailable' });
    await exchange('macos', issuedAt);
    await expect(dispatchBuild(input(), deps)).resolves.toMatchObject({ reason: 'request_expired' });
    await exchange();
    deps.findPeer.mockReturnValue(null);
    await expect(dispatchBuild(input(), deps)).resolves.toMatchObject({ reason: 'macos_peer_unavailable' });
    expect(deps.submit).not.toHaveBeenCalled();
  });

  it('rejects changed input and mismatched result identity', async () => {
    await exchange();
    const deps = stubs();
    const outbox = join(root, 'outbox', requestId, 'inputs', 'source.txt');
    await writeFile(outbox, Buffer.alloc(sourceBytes.length));
    await expect(dispatchBuild(input(), deps)).rejects.toThrow('build_input_mismatch');
    expect(deps.submit).not.toHaveBeenCalled();
    await writeFile(outbox, sourceBytes);
    await dispatchBuild(input(), deps);
    deps.fetchResult.mockResolvedValue({
      ok: true, status: 200, error: null,
      data: { operation: { id: buildOperationId(requestId), action: BUILD_ACTION, status: 'succeeded', error: null },
        artifact: { result: { requestId: 'different-request' }, log: '' } },
    });
    await expect(dispatchBuild(input(true), deps)).resolves.toMatchObject({ status: 'rejected', reason: 'build_result_identity_mismatch' });
    expect(deps.ingest).not.toHaveBeenCalled();
  });
});
