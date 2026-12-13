/**
 * Duet に公開する MCP ツール。要求ごとに、認証済みの主体と scope を閉じ込めて組み立てる。
 *
 * 各ツールの順序: scope → 回数制限 → 許可リスト → (停止・再起動は確認 token) → 下流 → 監査。
 * 既存の `src/mcp/tools.ts` (loopback 用、terminal / update / federation などを含む) は使わない。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import { McpServer } from '@modelcontextprotocol/sdk/server/mcp.js';
import { z } from 'zod';

import { summarizePrompt, type AuditSink } from './audit-log.js';
import type { ControlAction, RemoteMcpSection } from './config.js';
import type { ConfirmTokens } from './confirm-tokens.js';
import type { Downstream } from './downstream.js';
import { decideControl, decideSpawn } from './policy.js';
import type { RateLimiter } from './rate-limit.js';
import { hasScope, type ScopeKind } from './scopes.js';
import { controlResultView, serviceDetail, serviceSummary } from './service-view.js';

export interface ToolDeps {
  config: Pick<RemoteMcpSection, 'allowed_services' | 'spawn'>;
  downstream: Downstream;
  confirms: ConfirmTokens;
  limiter: RateLimiter<'read' | 'control' | 'spawn' | 'oauth'>;
  audit: AuditSink;
}

export interface CallerContext {
  subject: string;
  scopes: readonly string[];
}

const SERVICE_CODE = z.string().regex(/^[a-z0-9][a-z0-9._-]{0,63}$/).describe('サービスコード (例: concordia)');

function json(data: unknown) {
  return { content: [{ type: 'text' as const, text: JSON.stringify(data, null, 2) }] };
}

function refuse(message: string) {
  return { content: [{ type: 'text' as const, text: `refused: ${message}` }], isError: true };
}

function failure(err: unknown) {
  return { content: [{ type: 'text' as const, text: `error: ${(err as Error).message}` }], isError: true };
}

export function buildRemoteMcpServer(deps: ToolDeps, caller: CallerContext): McpServer {
  const server = new McpServer({ name: 'excubitor-remote', version: '0.1.0' });
  const actor = `remote-mcp:${caller.subject}`;

  /** scope と回数制限を確かめる。通らなければ拒否の理由。 */
  const gate = (tool: string, kind: ScopeKind): string | null => {
    if (!hasScope(caller.scopes, kind)) {
      deps.audit.record({ event: 'tool', tool, subject: caller.subject, outcome: 'denied', reason: 'insufficient_scope' });
      return `this connection was not granted the ${kind} scope`;
    }
    if (!deps.limiter.take(kind)) {
      deps.audit.record({ event: 'tool', tool, subject: caller.subject, outcome: 'denied', reason: 'rate_limited' });
      return 'rate limit exceeded; wait a minute';
    }
    return null;
  };

  server.registerTool('ex_list_services', {
    title: 'サービス一覧',
    description: 'Excubitor が管理するサービスの一覧と死活 (state / health_ok)、リモートから許可されている操作 (allowed_actions)。',
    annotations: { readOnlyHint: true, openWorldHint: false },
  }, async () => {
    const denied = gate('ex_list_services', 'read');
    if (denied) return refuse(denied);
    try {
      const services = await deps.downstream.listServices();
      deps.audit.record({ event: 'tool', tool: 'ex_list_services', subject: caller.subject, outcome: 'ok' });
      return json({ services: services.map((service) => serviceSummary(deps.config, service)) });
    } catch (err) {
      deps.audit.record({ event: 'tool', tool: 'ex_list_services', subject: caller.subject, outcome: 'error', reason: (err as Error).message });
      return failure(err);
    }
  });

  server.registerTool('ex_service_status', {
    title: 'サービスの状態',
    description: '1 つのサービスの状態 (state / health / port / git / version) と、リモートから許可されている操作。',
    inputSchema: { code: SERVICE_CODE },
    annotations: { readOnlyHint: true, openWorldHint: false },
  }, async ({ code }) => {
    const denied = gate('ex_service_status', 'read');
    if (denied) return refuse(denied);
    try {
      const service = await deps.downstream.getService(code);
      deps.audit.record({ event: 'tool', tool: 'ex_service_status', subject: caller.subject, outcome: 'ok', code });
      return service ? json(serviceDetail(deps.config, service)) : refuse(`unknown service: ${code}`);
    } catch (err) {
      deps.audit.record({ event: 'tool', tool: 'ex_service_status', subject: caller.subject, outcome: 'error', code, reason: (err as Error).message });
      return failure(err);
    }
  });

  const runControl = async (tool: string, code: string, action: ControlAction) => {
    try {
      const response = await deps.downstream.controlService(code, action, actor);
      const view = controlResultView(code, action, response);
      deps.audit.record({
        event: 'tool', tool, subject: caller.subject, code, action,
        outcome: view.ok ? 'ok' : 'error', http_status: response.status,
      });
      return { ...json(view), ...(view.ok ? {} : { isError: true }) };
    } catch (err) {
      // 結果が分からない。再送させず、状態を見てから判断させる。
      deps.audit.record({ event: 'tool', tool, subject: caller.subject, code, action, outcome: 'error', reason: (err as Error).message });
      return failure(new Error(`${(err as Error).message}. The outcome is unknown: check ex_service_status before retrying.`));
    }
  };

  server.registerTool('ex_start_service', {
    title: 'サービスを起動',
    description: 'サービスを起動する。許可リストにあるサービスだけ。',
    inputSchema: { code: SERVICE_CODE },
    annotations: { readOnlyHint: false, destructiveHint: false, idempotentHint: true, openWorldHint: false },
  }, async ({ code }) => {
    const denied = gate('ex_start_service', 'control');
    if (denied) return refuse(denied);
    const decision = decideControl(deps.config, code, 'start');
    if (!decision.allowed) {
      deps.audit.record({ event: 'tool', tool: 'ex_start_service', subject: caller.subject, code, outcome: 'denied', reason: decision.reason });
      return refuse(decision.reason);
    }
    return runControl('ex_start_service', code, 'start');
  });

  const registerConfirmed = (tool: string, action: 'stop' | 'restart', title: string) => {
    server.registerTool(tool, {
      title,
      description: `サービスを${action === 'stop' ? '停止' : '再起動'}する。2 段階: confirm_token 無しで呼ぶと対象と確認 token (60 秒・1 回限り) を返す。`
        + 'ユーザに確認してから、その token を付けてもう一度呼ぶと実行する。',
      inputSchema: {
        code: SERVICE_CODE,
        confirm_token: z.string().max(128).optional().describe('1 回目の呼び出しで返った確認 token'),
      },
      annotations: { readOnlyHint: false, destructiveHint: true, idempotentHint: false, openWorldHint: false },
    }, async ({ code, confirm_token }) => {
      const denied = gate(tool, 'control');
      if (denied) return refuse(denied);
      const decision = decideControl(deps.config, code, action);
      if (!decision.allowed) {
        deps.audit.record({ event: 'tool', tool, subject: caller.subject, code, outcome: 'denied', reason: decision.reason });
        return refuse(decision.reason);
      }
      if (!confirm_token) {
        let state: string | null = null;
        try {
          state = (await deps.downstream.getService(code))?.state ?? null;
        } catch { /* 状態が取れなくても確認は出せる。state は null のまま返す */ }
        const issued = deps.confirms.issue(caller.subject, code, action);
        deps.audit.record({ event: 'tool', tool, subject: caller.subject, code, action, outcome: 'pending_confirmation' });
        return json({
          confirmation_required: true,
          code,
          action,
          current_state: state,
          confirm_token: issued.token,
          expires_in_sec: issued.expiresInSec,
          next: `Ask the user to confirm ${action} of ${code}, then call ${tool} again with this confirm_token.`,
        });
      }
      if (!deps.confirms.consume(confirm_token, caller.subject, code, action)) {
        deps.audit.record({ event: 'tool', tool, subject: caller.subject, code, action, outcome: 'denied', reason: 'confirm_token_invalid' });
        return refuse('confirm_token is invalid, expired, already used, or for a different service/action');
      }
      return runControl(tool, code, action);
    });
  };
  registerConfirmed('ex_stop_service', 'stop', 'サービスを停止');
  registerConfirmed('ex_restart_service', 'restart', 'サービスを再起動');

  server.registerTool('cc_spawn_session', {
    title: 'AI セッションを起動 (Concordia)',
    description: 'Concordia のテンプレートから AI セッション (grok / Gemini など、provider はテンプレートが決める) を起動する。'
      + `使えるテンプレート: ${deps.config.spawn.templates.join(', ') || '(なし)'}。プロジェクト: ${deps.config.spawn.projects.join(', ') || '(なし)'}。`,
    inputSchema: {
      template: z.string().min(1).max(128).describe('Concordia の spawn テンプレート名'),
      project: z.string().min(1).max(128).describe('プロジェクト名'),
      prompt: z.string().min(1).max(20_000).describe('セッションへの最初の指示'),
      model: z.string().min(1).max(128).optional().describe('テンプレート既定から変えるときのモデル名'),
    },
    annotations: { readOnlyHint: false, destructiveHint: false, idempotentHint: false, openWorldHint: true },
  }, async ({ template, project, prompt, model }) => {
    const denied = gate('cc_spawn_session', 'spawn');
    if (denied) return refuse(denied);
    const decision = decideSpawn(deps.config, template, project);
    const promptSummary = summarizePrompt(prompt);
    if (!decision.allowed) {
      deps.audit.record({ event: 'tool', tool: 'cc_spawn_session', subject: caller.subject, template, project, outcome: 'denied', reason: decision.reason, ...promptSummary });
      return refuse(decision.reason);
    }
    try {
      const response = await deps.downstream.spawnSession({ template, project, prompt, ...(model ? { model } : {}) }, actor);
      const ok = response.status >= 200 && response.status < 300;
      deps.audit.record({ event: 'tool', tool: 'cc_spawn_session', subject: caller.subject, template, project, model: model ?? null,
        outcome: ok ? 'ok' : 'error', http_status: response.status, ...promptSummary });
      return { ...json({ ok, http_status: response.status, result: response.body }), ...(ok ? {} : { isError: true }) };
    } catch (err) {
      deps.audit.record({ event: 'tool', tool: 'cc_spawn_session', subject: caller.subject, template, project, outcome: 'error', reason: (err as Error).message, ...promptSummary });
      return failure(new Error(`${(err as Error).message}. The outcome is unknown: do not resend; check Concordia first.`));
    }
  });

  return server;
}
