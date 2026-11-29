import { rm } from 'node:fs/promises';
import { isAbsolute } from 'node:path';
import { Hono, type MiddlewareHandler } from 'hono';
import { bodyLimit } from 'hono/body-limit';
import type { Catalog } from '../catalog/loader.js';
import type { FederationEnv } from '../federation/peer-auth.js';
import { acceptOperation } from '../federation/operations/accept.js';
import { requestDigest } from '../federation/operations/reauthorize-queued.js';
import type { OperationRunner } from '../federation/operations/runner.js';
import { getOperation, toSummary } from '../federation/operations/store.js';
import { permitsMeshAction } from '../federation/security/grants.js';
import { operationScope } from '../federation/security/operation-scope.js';
import { readBuildResult, stageBuild } from './files.js';
import { BUILD_ACTION, BUILD_TARGET, BuildPayload, BuildRequest, MAX_BUILD_BODY_BYTES, MESH_BUILD_PATH, buildOperationId } from './protocol.js';
import { loadBuildFormat, readSiteConfig, revisorRoot, selectBuildTests } from './revisor.js';

const operation = { target: BUILD_TARGET, action: BUILD_ACTION };

export function buildRevisorMeshRoutes(deps: {
  auth: MiddlewareHandler<FederationEnv>;
  getCatalog: () => Catalog;
  runner: OperationRunner;
  platform?: NodeJS.Platform;
}): Hono<FederationEnv> {
  const app = new Hono<FederationEnv>();
  app.post(MESH_BUILD_PATH, async (c, next) => {
    const siteConfig = process.env.EXCUBITOR_REVISOR_BUILD_SITE_CONFIG;
    const state = process.env.EXCUBITOR_REVISOR_BUILD_STATE;
    if (!siteConfig || !state || !isAbsolute(state) || (deps.platform ?? process.platform) !== 'darwin') {
      return c.json({ error: 'macos_executor_not_configured' }, 503);
    }
    await next();
  }, bodyLimit({ maxSize: MAX_BUILD_BODY_BYTES }), deps.auth, async (c) => {
    const caller = c.get('federationCaller');
    const scope = operationScope(operation);
    if (!permitsMeshAction({ caller, ...scope })) return c.json({ error: 'operation_grant_required' }, 403);
    const siteConfig = process.env.EXCUBITOR_REVISOR_BUILD_SITE_CONFIG!;
    const state = process.env.EXCUBITOR_REVISOR_BUILD_STATE!;
    const raw = await c.req.text();
    const payload = BuildPayload.safeParse(await c.req.json().catch(() => null));
    const request = BuildRequest.safeParse(payload.data?.request);
    if (!payload.success || !request.success || request.data.environment.os !== 'macos') {
      return c.json({ error: 'invalid_macos_build_request' }, 400);
    }
    const id = buildOperationId(request.data.requestId);
    const catalog = deps.getCatalog();
    let directory: string | null = null;
    try {
      const root = revisorRoot(catalog);
      const format = await loadBuildFormat(root);
      if (format.digestOf(payload.data.request) !== payload.data.digest) return c.json({ error: 'request_digest_mismatch' }, 400);
      const existing = getOperation(id);
      if (existing) {
        return existing.action === BUILD_ACTION && existing.requester_peer_id === caller.peerId &&
          existing.meta.build_digest === payload.data.digest
          ? c.json({ operation: toSummary(existing) }, 202)
          : c.json({ error: 'request_identity_conflict' }, 409);
      }
      const now = Date.now();
      if (Date.parse(request.data.expiresAt) <= now) return c.json({ error: 'request_expired' }, 410);
      if (Date.parse(request.data.issuedAt) > now) return c.json({ error: 'request_not_yet_valid' }, 400);
      const config = await readSiteConfig(siteConfig);
      await selectBuildTests(root, config, request.data);
      directory = await stageBuild(state, request.data, payload.data, format.normalizeInputPath);
      const result = await acceptOperation(operation, catalog, deps.runner, {
        requestedBy: caller.subject ?? caller.peerName,
        requesterPeerId: caller.peerId,
        requestDigest: requestDigest(raw),
        build: { id, directory, digest: payload.data.digest },
        permit: {
          expiresAt: caller.expiresAt ?? 0,
          authorize: async () => caller.reauthorize !== undefined && permitsMeshAction({ caller: await caller.reauthorize(), ...scope }),
        },
      });
      return result.ok ? c.json({ operation: result.operation }, 202) : c.json({ error: result.error }, result.status);
    } catch (error) {
      const reason = error instanceof Error ? error.message : '';
      if (reason === 'build_environment_mismatch' || reason === 'build_test_not_registered_on_site') {
        return c.json({ error: reason }, 409);
      }
      if (/^(?:invalid_build_|build_input_mismatch|build_inputs_too_large|build_file_too_large)/.test(reason)) {
        return c.json({ error: 'invalid_build_inputs' }, 400);
      }
      return c.json({ error: 'macos_executor_unavailable' }, 503);
    } finally {
      if (directory && getOperation(id)?.meta.build_directory !== directory) {
        await rm(directory, { recursive: true, force: true });
      }
    }
  });

  app.get(MESH_BUILD_PATH + '/:id', deps.auth, async (c) => {
    const caller = c.get('federationCaller');
    if (!permitsMeshAction({ caller, action: 'monitor', resource: `node:${caller.audience}` })) {
      return c.json({ error: 'forbidden' }, 403);
    }
    const id = c.req.param('id');
    const record = id ? getOperation(id) : null;
    if (!record || record.action !== BUILD_ACTION || record.requester_peer_id !== caller.peerId) {
      return c.json({ error: 'not_found' }, 404);
    }
    const summary = toSummary(record);
    const interrupted = record.status === 'failed' && record.error?.startsWith('interrupted:');
    if (record.status !== 'succeeded' && !interrupted) return c.json({ operation: summary });
    if (typeof record.meta.build_directory !== 'string') return c.json({ error: 'build_result_unavailable' }, 503);
    try {
      return c.json({ operation: summary, artifact: await readBuildResult(record.meta.build_directory) });
    } catch {
      return interrupted ? c.json({ operation: summary }) : c.json({ error: 'build_result_unavailable' }, 503);
    }
  });
  return app;
}
