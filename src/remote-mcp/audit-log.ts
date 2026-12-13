/**
 * リモート MCP の監査ログ (OAuth の出来事と tool 呼び出し)。
 *
 * token・client secret・Access JWT・prompt 本文は書かない。prompt は長さと SHA-256 だけ。
 * 書き先は共有ロガー (pino) で、Ex が起動したプロセスの stdout は `data/process-logs/` の
 * ファイルに向くので、そこに 1 行 1 件の JSON で残る。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import { createHash } from 'node:crypto';

import { createNamedLogger } from '../shared/logger.js';

export interface AuditEvent {
  event: string;
  subject?: string | null;
  outcome: 'ok' | 'denied' | 'error' | 'pending_confirmation';
  reason?: string;
  [key: string]: unknown;
}

export interface AuditSink {
  record(event: AuditEvent): void;
}

export function createAuditLog(): AuditSink {
  const logger = createNamedLogger('excubitor.remote-mcp.audit');
  return {
    record(event: AuditEvent): void {
      logger.info({ audit: true, ...event }, `remote-mcp ${event.event} ${event.outcome}`);
    },
  };
}

/** prompt 本文の代わりに記録する要約。 */
export function summarizePrompt(prompt: string): { prompt_length: number; prompt_sha256: string } {
  return {
    prompt_length: prompt.length,
    prompt_sha256: createHash('sha256').update(prompt, 'utf8').digest('hex'),
  };
}
