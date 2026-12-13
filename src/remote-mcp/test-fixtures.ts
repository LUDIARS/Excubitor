/**
 * リモート MCP のテスト用の設定・依存の組み立て (テストからだけ使う)。
 */

import { createHash } from 'node:crypto';

import type { AccessIdentityVerifier } from './access-identity.js';
import type { AuditEvent, AuditSink } from './audit-log.js';
import { parseRemoteMcpSection } from './config.js';
import type { Downstream, DownstreamResponse, ServiceRecord } from './downstream.js';
import { TokenStore } from './token-store.js';

export const TEST_EMAIL = 'owner@example.com';
export const TEST_SECRET = 'test-client-secret-0123456789abcdef';
export const TEST_ACCESS_JWT = 'valid-access-jwt';

export function testConfig() {
  const section = parseRemoteMcpSection({
    public_base_url: 'https://mcp.example.com',
    client_id: 'duet-claude-ai',
    allowed_emails: [TEST_EMAIL],
    access: { team_domain: 'team.cloudflareaccess.com', audience: 'a'.repeat(64) },
    allowed_services: { memoria: ['start', 'stop', 'restart'], actio: ['start'], excubitor: ['restart'] },
    spawn: { templates: ['grok-consult'], projects: ['Memoria'] },
  });
  return { ...section, clientSecret: TEST_SECRET };
}

/** Access の検証の代わり: 決まった文字列だけを本人として通す。 */
export const fakeIdentity: AccessIdentityVerifier = {
  async verify(jwt) {
    return jwt === TEST_ACCESS_JWT ? { ok: true, email: TEST_EMAIL } : { ok: false, reason: 'access_jwt_missing' };
  },
};

export class RecordingAudit implements AuditSink {
  readonly events: AuditEvent[] = [];
  record(event: AuditEvent): void {
    this.events.push(event);
  }
}

export class FakeDownstream implements Downstream {
  readonly controls: Array<{ code: string; action: string; actor: string }> = [];
  readonly spawns: Array<{ template: string; project: string; prompt: string; actor: string }> = [];
  services: ServiceRecord[] = [
    { code: 'memoria', name: 'Memoria', state: 'running', health_ok: true, catalog_snapshot: { tier: 'personal' } },
    { code: 'actio', name: 'Actio', state: 'stopped', health_ok: false, catalog_snapshot: { tier: 'personal' } },
  ];

  async listServices() { return this.services; }
  async getService(code: string) { return this.services.find((s) => s.code === code) ?? null; }
  async controlService(code: string, action: 'start' | 'stop' | 'restart', actor: string): Promise<DownstreamResponse> {
    this.controls.push({ code, action, actor });
    return { status: 200, body: { ok: true, exit_code: 0, stdout: 'done', stderr: '', command: 'secret command line' } };
  }
  async spawnSession(input: { template: string; project: string; prompt: string }, actor: string): Promise<DownstreamResponse> {
    this.spawns.push({ ...input, actor });
    return { status: 200, body: { session_id: 'S1' } };
  }
}

export function memoryStore(now?: () => number): TokenStore {
  return new TokenStore(':memory:', { accessTtlSec: 600, refreshTtlSec: 3600, ...(now ? { now } : {}) });
}

export const PKCE_VERIFIER = 'v'.repeat(64);
export const PKCE_CHALLENGE = createHash('sha256').update(PKCE_VERIFIER).digest('base64url');
