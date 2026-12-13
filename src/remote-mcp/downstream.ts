/**
 * 下流 (Ex 本体 / Concordia) への loopback HTTP クライアント。
 *
 * Duet から受けた OAuth token は渡さない (token passthrough 禁止)。誰の依頼かは
 * `x-excubitor-actor: remote-mcp:<email>` で注記する。Ex の管理 API 認証
 * (spec/feature/admin-caller-auth.md) が入ったら、remote-mcp 自身の主体 token をここで付ける。
 * Concordia の起動口には remote-mcp 自身のリモート呼び出し元トークン (`x-concordia-remote-caller`) を付ける
 * (Concordia はこれで起動を本人の操作として受ける。spec §15)。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import type { ControlAction } from './config.js';

const READ_TIMEOUT_MS = 10_000;
/** claude.ai の tool 呼び出しは 240 秒で切れるので、それより短くする。 */
const CONTROL_TIMEOUT_MS = 200_000;
const SPAWN_TIMEOUT_MS = 60_000;

export interface DownstreamResponse {
  status: number;
  body: unknown;
}

export interface ServiceRecord {
  code: string;
  name?: string;
  state?: string;
  health_ok?: boolean | null;
  health_detail?: string | null;
  port?: number | null;
  git_branch?: string | null;
  git_hash?: string | null;
  package_version?: string | null;
  updated_at?: number | null;
  catalog_snapshot?: { tier?: string; disabled?: boolean } | null;
}

export interface Downstream {
  listServices(): Promise<ServiceRecord[]>;
  getService(code: string): Promise<ServiceRecord | null>;
  controlService(code: string, action: ControlAction, actor: string): Promise<DownstreamResponse>;
  spawnSession(input: SpawnInput, actor: string): Promise<DownstreamResponse>;
}

export interface SpawnInput {
  template: string;
  project: string;
  prompt: string;
  model?: string;
}

async function request(
  url: string,
  init: RequestInit & { timeoutMs: number },
): Promise<DownstreamResponse> {
  let response: Response;
  try {
    response = await fetch(url, { ...init, redirect: 'error', signal: AbortSignal.timeout(init.timeoutMs) });
  } catch (err) {
    throw new Error(`downstream unreachable: ${new URL(url).origin} (${(err as Error).message})`);
  }
  const text = await response.text();
  try {
    return { status: response.status, body: JSON.parse(text) as unknown };
  } catch {
    return { status: response.status, body: text.slice(0, 2000) };
  }
}

/** Concordia が起動の起点を確かめるヘッダー (Concordia の src/shared/remote-caller-token.ts)。 */
export const CONCORDIA_REMOTE_CALLER_HEADER = 'x-concordia-remote-caller';

export function createDownstream(urls: {
  excubitorUrl: string;
  concordiaUrl: string | null;
  concordiaCallerToken: string | null;
}): Downstream {
  const ex = urls.excubitorUrl;
  return {
    async listServices() {
      const res = await request(`${ex}/api/v1/services`, { method: 'GET', timeoutMs: READ_TIMEOUT_MS });
      if (res.status !== 200) throw new Error(`Excubitor GET /api/v1/services → ${res.status}`);
      const services = (res.body as { services?: unknown }).services;
      if (!Array.isArray(services)) throw new Error('Excubitor returned no services array');
      return services as ServiceRecord[];
    },
    async getService(code) {
      const res = await request(`${ex}/api/v1/services/${encodeURIComponent(code)}`, { method: 'GET', timeoutMs: READ_TIMEOUT_MS });
      if (res.status === 404) return null;
      if (res.status !== 200) throw new Error(`Excubitor GET /api/v1/services/${code} → ${res.status}`);
      return res.body as ServiceRecord;
    },
    async controlService(code, action, actor) {
      return request(`${ex}/api/v1/services/${encodeURIComponent(code)}/control`, {
        method: 'POST',
        headers: { 'content-type': 'application/json', 'x-excubitor-actor': actor },
        body: JSON.stringify({ action }),
        timeoutMs: CONTROL_TIMEOUT_MS,
      });
    },
    async spawnSession(input, actor) {
      if (!urls.concordiaUrl) throw new Error('Concordia URL is not configured (remote_mcp.spawn.templates is empty)');
      if (!urls.concordiaCallerToken) throw new Error('CONCORDIA_REMOTE_CALLER_TOKEN is not configured');
      return request(`${urls.concordiaUrl}/v1/admin/spawn-session`, {
        method: 'POST',
        headers: {
          'content-type': 'application/json',
          'x-excubitor-actor': actor,
          [CONCORDIA_REMOTE_CALLER_HEADER]: urls.concordiaCallerToken,
        },
        body: JSON.stringify({
          template: input.template,
          project: input.project,
          prompt: input.prompt,
          ...(input.model ? { model: input.model } : {}),
          mode: 'tab',
        }),
        timeoutMs: SPAWN_TIMEOUT_MS,
      });
    },
  };
}
