/**
 * リモート MCP の HTTP アプリを組み立てる (メタデータ / health / OAuth / MCP)。
 *
 * 依存はすべて引数で受ける (テストで差し替える)。`/health` は DB にも下流にも触れない
 * (SPEC-EX-HEALTH-CACHE-ONLY)。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import { Hono } from 'hono';

import type { AccessIdentityVerifier } from './access-identity.js';
import type { AuditSink } from './audit-log.js';
import { buildAuthorizeRouter } from './authorize-router.js';
import type { RemoteMcpSection } from './config.js';
import { ConfirmTokens } from './confirm-tokens.js';
import { ConsentRequests } from './consent-requests.js';
import type { Downstream } from './downstream.js';
import { buildMcpRoute } from './mcp-route.js';
import {
  AS_METADATA_PATH,
  authorizationServerMetadata,
  PRM_PATH,
  protectedResourceMetadata,
} from './oauth-metadata.js';
import { RateLimiter } from './rate-limit.js';
import type { TokenStore } from './token-store.js';
import { buildTokenRouter } from './token-router.js';

/** /mcp の本文の上限。ツールの入力は小さいので 1 MiB で足りる。 */
const MCP_BODY_LIMIT_BYTES = 1024 * 1024;

export interface RemoteMcpAppDeps {
  config: RemoteMcpSection & { clientSecret: string };
  store: TokenStore;
  identity: AccessIdentityVerifier;
  downstream: Downstream;
  audit: AuditSink;
  now?: () => number;
  startedAt?: number;
}

export function buildRemoteMcpApp(deps: RemoteMcpAppDeps): Hono {
  const now = deps.now ?? Date.now;
  const startedAt = deps.startedAt ?? now();
  const limiter = new RateLimiter(deps.config.rate_limits, now);
  const takeOAuthQuota = () => limiter.take('oauth');
  const app = new Hono();

  app.get('/health', (c) => c.json({ ok: true, service: 'excubitor-remote-mcp', started_at: new Date(startedAt).toISOString() }));

  const prm = protectedResourceMetadata(deps.config);
  app.get(PRM_PATH, (c) => c.json(prm));
  app.get(`${PRM_PATH}/mcp`, (c) => c.json(prm));
  const asMetadata = authorizationServerMetadata(deps.config);
  app.get(AS_METADATA_PATH, (c) => c.json(asMetadata));

  app.route('/', buildAuthorizeRouter({
    config: deps.config,
    identity: deps.identity,
    consents: new ConsentRequests(now),
    store: deps.store,
    audit: deps.audit,
    takeOAuthQuota,
  }));
  app.route('/', buildTokenRouter({
    config: deps.config,
    client: { clientId: deps.config.client_id, clientSecret: deps.config.clientSecret },
    store: deps.store,
    audit: deps.audit,
    takeOAuthQuota,
  }));
  app.route('/', buildMcpRoute({
    config: deps.config,
    store: deps.store,
    audit: deps.audit,
    maxBodyBytes: MCP_BODY_LIMIT_BYTES,
    tools: {
      config: deps.config,
      downstream: deps.downstream,
      confirms: new ConfirmTokens(now),
      limiter,
      audit: deps.audit,
    },
  }));

  app.notFound((c) => c.json({ error: 'not_found' }, 404));
  return app;
}
