/**
 * `/oauth/token` (authorization_code / refresh_token) と `/oauth/revoke` (RFC 7009)。
 *
 * - 本文は application/x-www-form-urlencoded。
 * - client は事前登録の 1 件 (client_secret_basic / client_secret_post)。
 * - code の交換は PKCE S256・redirect_uri の一致・resource の一致を確かめる。
 * - 応答は Cache-Control: no-store。無効な code / refresh token は `invalid_grant`。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import { Hono, type Context } from 'hono';

import type { AuditSink } from './audit-log.js';
import { authenticateClient, type RegisteredClient } from './client-auth.js';
import { resourceUrl, type RemoteMcpSection } from './config.js';
import { REVOKE_PATH, TOKEN_PATH } from './oauth-metadata.js';
import { verifyPkceS256 } from './secrets.js';
import type { IssuedTokens, TokenStore } from './token-store.js';

export interface TokenDeps {
  config: Pick<RemoteMcpSection, 'public_base_url'>;
  client: RegisteredClient;
  store: TokenStore;
  audit: AuditSink;
  takeOAuthQuota: () => boolean;
}

const NO_STORE = { 'cache-control': 'no-store', pragma: 'no-cache' };

function oauthError(c: Context, status: 400 | 401 | 429 | 503, error: string, description?: string) {
  const headers: Record<string, string> = { ...NO_STORE };
  if (status === 401) headers['www-authenticate'] = 'Basic realm="excubitor-remote-mcp"';
  return c.json({ error, ...(description ? { error_description: description } : {}) }, status, headers);
}

function tokenResponse(c: Context, tokens: IssuedTokens) {
  return c.json({
    access_token: tokens.accessToken,
    token_type: 'Bearer',
    expires_in: tokens.expiresInSec,
    refresh_token: tokens.refreshToken,
    scope: tokens.scopes.join(' '),
  }, 200, NO_STORE);
}

async function readForm(c: Context): Promise<URLSearchParams | null> {
  const type = c.req.header('content-type') ?? '';
  if (!type.toLowerCase().startsWith('application/x-www-form-urlencoded')) return null;
  return new URLSearchParams(await c.req.text());
}

export function buildTokenRouter(deps: TokenDeps): Hono {
  const app = new Hono();
  const expectedResource = resourceUrl(deps.config);

  app.post(TOKEN_PATH, async (c) => {
    if (deps.store.isDisabled()) return oauthError(c, 503, 'temporarily_unavailable');
    if (!deps.takeOAuthQuota()) return oauthError(c, 429, 'slow_down');
    const form = await readForm(c);
    if (!form) return oauthError(c, 400, 'invalid_request', 'body must be application/x-www-form-urlencoded');
    const client = authenticateClient(deps.client, c.req.header('authorization'), form);
    if (!client.ok) {
      deps.audit.record({ event: 'oauth.token', outcome: 'denied', reason: 'invalid_client' });
      return oauthError(c, 401, 'invalid_client');
    }
    const resource = form.get('resource');
    if (resource != null && resource !== expectedResource) return oauthError(c, 400, 'invalid_target');

    const grantType = form.get('grant_type');
    if (grantType === 'authorization_code') {
      const grant = deps.store.consumeAuthorizationCode(form.get('code') ?? '');
      const valid = grant != null
        && grant.clientId === client.clientId
        && grant.redirectUri === form.get('redirect_uri')
        && verifyPkceS256(form.get('code_verifier') ?? '', grant.codeChallenge);
      if (!grant || !valid) {
        deps.audit.record({ event: 'oauth.token', subject: grant?.subject ?? null, outcome: 'denied', reason: 'invalid_code' });
        return oauthError(c, 400, 'invalid_grant');
      }
      const tokens = deps.store.issueTokens(grant);
      deps.audit.record({ event: 'oauth.token', subject: grant.subject, outcome: 'ok', grant: 'authorization_code' });
      return tokenResponse(c, tokens);
    }
    if (grantType === 'refresh_token') {
      const result = deps.store.rotateRefreshToken(form.get('refresh_token') ?? '', client.clientId);
      if (!result.ok) {
        deps.audit.record({ event: 'oauth.refresh', outcome: 'denied', reason: result.reason });
        return oauthError(c, 400, 'invalid_grant');
      }
      deps.audit.record({ event: 'oauth.refresh', outcome: 'ok' });
      return tokenResponse(c, result.tokens);
    }
    return oauthError(c, 400, 'unsupported_grant_type');
  });

  app.post(REVOKE_PATH, async (c) => {
    if (!deps.takeOAuthQuota()) return oauthError(c, 429, 'slow_down');
    const form = await readForm(c);
    if (!form) return oauthError(c, 400, 'invalid_request');
    const client = authenticateClient(deps.client, c.req.header('authorization'), form);
    if (!client.ok) return oauthError(c, 401, 'invalid_client');
    deps.store.revokeToken(form.get('token') ?? '', client.clientId);
    deps.audit.record({ event: 'oauth.revoke', outcome: 'ok' });
    // RFC 7009 §2.2: 未知の token でも 200。
    return c.body(null, 200, NO_STORE);
  });

  return app;
}
