import { createHash } from 'node:crypto';
import { z } from 'zod';
import { contract } from '@ludiars/log-weaver'; /* augur-inject:import:9cd49c4b */
import augurContract_0780d6c4 from './input.contract.js'; /* augur-inject:contract-predicate:ffc4376e */
import augurContract_92b41b4e from './result.contract.js'; /* augur-inject:contract-predicate:f70cc156 */

export const BUILD_ACTION = 'revisor-build';
export const BUILD_TARGET = { kind: 'service', code: 'revisor' } as const;
export const MESH_BUILD_PATH = '/api/v1/federation/operations/revisor-build';
export const MAX_INPUT_BYTES = 64 * 1024 * 1024;
export const MAX_LOG_BYTES = 16 * 1024 * 1024;
export const MAX_BUILD_BODY_BYTES = Math.ceil(MAX_INPUT_BYTES / 3) * 4 + 1024 * 1024;
export const MAX_BUILD_RESULT_BODY_BYTES = Math.ceil(MAX_LOG_BYTES / 3) * 4 + 512 * 1024;

export const RequestId = z.string().regex(/^[A-Za-z0-9_-][A-Za-z0-9._-]{0,119}$/);
export const Digest = z.string().regex(/^[a-f0-9]{64}$/);
const Timestamp = z.string().datetime();
const Name = z.string().min(1).max(200);
const ExchangeId = z.string().regex(/^[A-Za-z0-9._-]{1,80}$/);
export const BuildEnvironment = z.object({
  os: z.enum(['windows', 'linux', 'macos']),
  arch: z.string().regex(/^[a-z0-9_]{2,16}$/),
  toolchain: z.object({ name: Name, version: Name }).strict(),
  cmake: Name.optional(),
}).strict();
const ManifestEntry = z.object({
  path: z.string().min(1).max(1024),
  size: z.number().int().min(0).max(MAX_INPUT_BYTES),
  sha256: Digest,
  gitBlob: z.string().regex(/^[a-f0-9]{40}([a-f0-9]{24})?$/),
}).strict();
// Match the exchange version explicitly so an added field cannot travel unnoticed.
export const BuildRequest = z.object({
  schema: z.literal('revisor.cloud-build.request/1'),
  requestId: RequestId,
  pullRequest: z.object({
    id: ExchangeId, number: z.number().int().positive(), repository: z.string().regex(/^[\w.-]+\/[\w.-]+$/),
  }).strict(),
  headSha: z.string().regex(/^[a-f0-9]{40}$/),
  runId: ExchangeId,
  shardId: Name,
  shard: z.object({ index: z.number().int().min(0), count: z.number().int().min(1).max(1000) }).strict(),
  nonce: z.string().regex(/^[a-f0-9]{32}$/),
  tests: z.array(Name).min(1).max(100),
  environment: BuildEnvironment,
  inputs: z.array(ManifestEntry).min(1).max(4096),
  issuedAt: Timestamp,
  expiresAt: Timestamp,
}).strict();
export type BuildRequest = z.infer<typeof BuildRequest>;
export const BuildPayload = z.object({ request: z.unknown(), digest: Digest, files: z.array(z.string()).max(4096) });
export type BuildPayload = z.infer<typeof BuildPayload>;
export const BuildResultPayload = z.object({ result: z.record(z.unknown()), log: z.string() });

export function sha256(bytes: Buffer | string): string {
  return createHash('sha256').update(bytes).digest('hex');
}

export function buildOperationId(requestId: string): string {
  return 'revisor-build-' + sha256(requestId);
}

/** @implements SPEC-REVISOR-OS-BUILD C-49 */
export function verifyBuildInput(file: { size: number; sha256: string }, bytes: Buffer): boolean {
  return bytes.length === file.size && sha256(bytes) === file.sha256;
}
// @ts-expect-error augur-inject
verifyBuildInput = contract(verifyBuildInput, { ...augurContract_0780d6c4, contractId: 'C-49', mode: 'observe', sample: 1, where: 'src/revisor-build/protocol.ts:55', rule: 'contract-wrap', id: '0780d6c4' }); /* augur-inject:contract-wrap:0780d6c4 */

/** @implements SPEC-REVISOR-OS-BUILD C-50 */
export function bindBuildResult(request: BuildRequest, digest: string, result: Record<string, unknown>): boolean {
  return result.requestId === request.requestId && result.headSha === request.headSha &&
    result.shardId === request.shardId && result.nonce === request.nonce && result.requestDigest === digest;
}
// @ts-expect-error augur-inject
bindBuildResult = contract(bindBuildResult, { ...augurContract_92b41b4e, contractId: 'C-50', mode: 'observe', sample: 1, where: 'src/revisor-build/protocol.ts:60', rule: 'contract-wrap', id: '92b41b4e' }); /* augur-inject:contract-wrap:92b41b4e */
