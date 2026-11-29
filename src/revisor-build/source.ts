import { rm, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { z } from 'zod';
import { fetchRevisorBuild, requestRevisorBuild } from '../federation/client.js';
import { recordOutboundApproval } from '../federation/operations/outbound-approvals.js';
import { requestDigest } from '../federation/operations/reauthorize-queued.js';
import { operationScope } from '../federation/security/operation-scope.js';
import { getPeer } from '../federation/store.js';
import { planBuildDispatch } from './dispatch-policy.js';
import { claimDispatch, decodeBuildBytes, privateDirectory, readBuildFile, readOutbox, readReceipt } from './files.js';
import {
  BUILD_ACTION, BUILD_TARGET, BuildRequest, BuildResultPayload, MAX_BUILD_BODY_BYTES, MAX_LOG_BYTES, RequestId,
  bindBuildResult, buildOperationId,
} from './protocol.js';
import { ingestRevisorBuild, loadBuildFormat } from './revisor.js';

const ReceiptResponse = z.object({
  operation: z.object({
    id: z.string(),
    action: z.literal(BUILD_ACTION),
    status: z.enum(['queued', 'running', 'failed', 'succeeded']),
    error: z.string().nullable(),
  }),
  artifact: BuildResultPayload.optional(),
});

const dependencies = {
  now: Date.now, findPeer: getPeer, submit: requestRevisorBuild, fetchResult: fetchRevisorBuild,
  loadFormat: loadBuildFormat, ingest: ingestRevisorBuild, approve: recordOutboundApproval,
};

type BuildReply = {
  status: 'accepted' | 'pending' | 'unknown' | 'failed' | 'rejected' | 'ingested';
  reason?: string | null;
  operationId?: string;
  verdict?: unknown;
};

function failed(reason: string): BuildReply {
  return { status: 'failed', reason };
}

/** @implements SPEC-REVISOR-OS-BUILD */
export async function dispatchBuild(input: {
  requestId: string; exchange: string; revisor: string; peerId: string | null; reconcileOnly: boolean;
}, deps = dependencies): Promise<BuildReply> {
  const id = RequestId.parse(input.requestId);
  const operationId = buildOperationId(id);
  const raw: unknown = JSON.parse((await readBuildFile(join(input.exchange, 'requests', id + '.json'), 8 * 1024 * 1024)).toString('utf8'));
  const request = BuildRequest.parse(raw);
  if (request.requestId !== id) return failed('request_identity_conflict');
  const expiresAt = Date.parse(request.expiresAt);
  const receipt = await readReceipt(input.exchange, id);
  if (!receipt) {
    const admission = planBuildDispatch(request.environment.os, expiresAt, deps.now(), input.peerId, null, '');
    if (admission.kind === 'failed') return failed(admission.reason);
    if (input.reconcileOnly) return failed('request_not_dispatched');
  }
  const format = await deps.loadFormat(input.revisor);
  const digest = format.digestOf(raw);
  const plan = planBuildDispatch(request.environment.os, expiresAt, deps.now(), input.peerId, receipt, digest);
  if (plan.kind === 'failed') return failed(plan.reason);
  const peer = deps.findPeer(plan.peerId);
  if (!peer?.enabled) {
    const reason = receipt && expiresAt <= deps.now() ? 'expired_result_unknown' : 'macos_peer_unavailable';
    return { status: receipt ? 'unknown' : 'failed', reason, operationId };
  }

  if (plan.kind === 'submit') {
    if (Date.parse(request.issuedAt) > deps.now()) return failed('request_not_yet_valid');
    const payload = await readOutbox(input.exchange, request, raw, digest, format.normalizeInputPath);
    const body = JSON.stringify(payload);
    if (Buffer.byteLength(body, 'utf8') > MAX_BUILD_BODY_BYTES) return failed('build_payload_too_large');
    if (expiresAt <= deps.now()) return failed('request_expired');
    if (!await claimDispatch(input.exchange, id, { peerId: peer.id, digest })) {
      return dispatchBuild({ ...input, reconcileOnly: true }, deps);
    }
    deps.approve(peer.id, {
      operationId, ...operationScope({ action: BUILD_ACTION, target: BUILD_TARGET }),
      requestDigest: requestDigest(body),
    });
    const reply = await deps.submit(peer, body);
    const received = ReceiptResponse.safeParse(reply.data);
    if (reply.ok && received.success && received.data.operation.id === operationId) {
      return { status: 'accepted', operationId };
    }
    if (reply.status && reply.status >= 400 && reply.status < 500) {
      return { status: 'failed', reason: reply.error, operationId };
    }
    return { status: 'unknown', reason: reply.error ?? 'invalid_build_receipt', operationId };
  }

  const reply = await deps.fetchResult(peer, operationId);
  const received = ReceiptResponse.safeParse(reply.data);
  if (!reply.ok || !received.success || received.data.operation.id !== operationId) {
    return { status: 'unknown', reason: expiresAt <= deps.now() ? 'expired_result_unknown' : reply.error ?? 'invalid_build_receipt', operationId };
  }
  const { operation, artifact } = received.data;
  const interrupted = operation.status === 'failed' && operation.error?.startsWith('interrupted:');
  if (operation.status === 'failed' && !interrupted) return { status: 'failed', reason: operation.error, operationId };
  if (interrupted && !artifact) {
    return { status: 'unknown', reason: expiresAt <= deps.now() ? 'expired_result_unknown' : 'build_execution_interrupted', operationId };
  }
  if (operation.status !== 'succeeded' && !interrupted) {
    return expiresAt <= deps.now()
      ? { status: 'unknown', reason: 'expired_result_unknown', operationId }
      : { status: 'pending', operationId };
  }
  if (!artifact || !bindBuildResult(request, digest, artifact.result)) {
    return { status: 'rejected', reason: 'build_result_identity_mismatch', operationId };
  }
  const directory = await privateDirectory(join(input.exchange, 'inbox'));
  try {
    await writeFile(join(directory, 'result.json'), JSON.stringify(artifact.result), { mode: 0o600 });
    await writeFile(join(directory, 'build.log'), decodeBuildBytes(artifact.log, MAX_LOG_BYTES), { mode: 0o600 });
    const verdict = await deps.ingest(input.revisor, input.exchange, directory);
    const classification = z.object({ classification: z.string() }).parse(verdict).classification;
    return { status: classification === 'invalid' || classification === 'rejected' ? 'rejected' : 'ingested', operationId, verdict };
  } finally {
    await rm(directory, { recursive: true });
  }
}
