/**
 * Ex のサービス記録から、リモートへ返す最小の形を作る (パス・env・pid などは出さない)。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import type { ControlAction, RemoteMcpSection } from './config.js';
import type { DownstreamResponse, ServiceRecord } from './downstream.js';
import { allowedActions } from './policy.js';

type PolicyConfig = Pick<RemoteMcpSection, 'allowed_services'>;

export function serviceSummary(config: PolicyConfig, service: ServiceRecord) {
  return {
    code: service.code,
    name: service.name ?? null,
    tier: service.catalog_snapshot?.tier ?? null,
    state: service.state ?? 'unknown',
    health_ok: service.health_ok ?? null,
    allowed_actions: allowedActions(config, service.code),
  };
}

export function serviceDetail(config: PolicyConfig, service: ServiceRecord) {
  return {
    ...serviceSummary(config, service),
    disabled: service.catalog_snapshot?.disabled ?? false,
    health_detail: service.health_detail ?? null,
    port: service.port ?? null,
    git_branch: service.git_branch ?? null,
    git_hash: service.git_hash ?? null,
    package_version: service.package_version ?? null,
    updated_at: service.updated_at != null ? new Date(service.updated_at).toISOString() : null,
  };
}

const TAIL_CHARS = 2000;

function tail(value: unknown): string | null {
  if (typeof value !== 'string' || value === '') return null;
  return value.length > TAIL_CHARS ? `…${value.slice(-TAIL_CHARS)}` : value;
}

/** Ex の control 応答から、結果の判断に要る部分だけを返す (command 行は出さない)。 */
export function controlResultView(code: string, action: ControlAction, response: DownstreamResponse) {
  const body = (response.body && typeof response.body === 'object' ? response.body : {}) as Record<string, unknown>;
  return {
    code,
    action,
    ok: body.ok === true,
    http_status: response.status,
    exit_code: typeof body.exit_code === 'number' ? body.exit_code : null,
    error: typeof body.error === 'string' ? body.error : null,
    stdout_tail: tail(body.stdout),
    stderr_tail: tail(body.stderr),
  };
}
