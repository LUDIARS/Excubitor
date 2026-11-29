import { rm } from 'node:fs/promises';
import { join } from 'node:path';
import type { Catalog } from '../catalog/loader.js';
import type { ExecutionOutcome } from '../federation/operations/context.js';
import type { OperationRecord } from '../federation/operations/store.js';
import { readBuildFile } from './files.js';
import { BuildRequest, buildOperationId } from './protocol.js';
import { loadBuildFormat, readSiteConfig, revisorRoot, runRevisorBuild, selectBuildTests } from './revisor.js';
import { createNamedLogger } from '../shared/logger.js';

const logger = createNamedLogger('excubitor.revisor-build');

export async function executeBuildOperation(op: OperationRecord, catalog: Catalog, signal?: AbortSignal): Promise<ExecutionOutcome> {
  const directory = op.meta.build_directory;
  const digest = op.meta.build_digest;
  const siteConfig = process.env.EXCUBITOR_REVISOR_BUILD_SITE_CONFIG;
  if (!siteConfig || typeof directory !== 'string' || typeof digest !== 'string') {
    return { kind: 'finished', ok: false, error: 'macos_executor_not_configured' };
  }
  try {
    const raw: unknown = JSON.parse((await readBuildFile(join(directory, 'request.json'), 8 * 1024 * 1024)).toString('utf8'));
    const request = BuildRequest.parse(raw);
    const root = revisorRoot(catalog);
    const format = await loadBuildFormat(root);
    if (buildOperationId(request.requestId) !== op.id || format.digestOf(raw) !== digest) {
      throw new Error('request_identity_conflict');
    }
    const config = await readSiteConfig(siteConfig);
    const tests = await selectBuildTests(root, config, request);
    await runRevisorBuild(root, directory, request, digest, config.environment, tests, Date.now, signal);
    return { kind: 'finished', ok: true, error: null };
  } catch (error) {
    const reason = error instanceof Error ? error.message : '';
    const knownReason = /^(?:request_expired_(?:before|during)_execution|request_identity_conflict|build_environment_mismatch|build_test_(?:not_registered_on_site|start_failed|interrupted|timed_out)|build_log_too_large)$/;
    if (!knownReason.test(reason)) logger.warn({ operation_id: op.id }, 'Revisor build execution failed');
    return { kind: 'finished', ok: false, error: knownReason.test(reason) ? reason : 'macos_executor_unavailable' };
  } finally {
    // Preserve the receipt and result. Build inputs and generated files are temporary.
    await rm(join(directory, 'inputs'), { recursive: true, force: true }).catch(() => {
      logger.warn({ operation_id: op.id }, 'failed to remove staged build inputs');
    });
  }
}
