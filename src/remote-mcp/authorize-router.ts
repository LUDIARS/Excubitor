/**
 * `/oauth/authorize` (GET: 要求の検証と同意画面、POST: 本人の承認と code の発行)。
 *
 * 本人確認は Cloudflare Access の JWT と email の許可リスト (access-identity.ts)。GET と POST の
 * 両方で確かめる。client_id / redirect_uri が不正なときは redirect せずエラー画面を出す
 * (RFC 6749 §4.1.2.1、不正な redirect 先へ code やエラーを送らない)。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import { Hono, type Context } from 'hono';

import type { AuditSink } from './audit-log.js';
import { resourceUrl, type RemoteMcpSection } from './config.js';
import { CONSENT_PAGE_HEADERS, renderConsentPage, renderErrorPage } from './consent-page.js';
import type { ConsentRequests, ValidatedAuthorizeRequest } from './consent-requests.js';
import { ACCESS_JWT_HEADER, type AccessIdentityVerifier } from './access-identity.js';
import { AUTHORIZE_PATH } from './oauth-metadata.js';
import { parseRequestedScopes } from './scopes.js';
import { isValidCodeChallenge } from './secrets.js';
import type { TokenStore } from './token-store.js';

export interface AuthorizeDeps {
  config: Pick<RemoteMcpSection, 'public_base_url' | 'client_id' | 'redirect_uris'>;
  identity: AccessIdentityVerifier;
  consents: ConsentRequests;
  store: TokenStore;
  audit: AuditSink;
  /** 回数制限。超過なら false。 */
  takeOAuthQuota: () => boolean;
}

type Validation =
  | { kind: 'ok'; request: ValidatedAuthorizeRequest }
  | { kind: 'page'; message: string }
  | { kind: 'redirect'; redirectUri: string; state: string | null; error: string; description: string };

function errorRedirect(redirectUri: string, state: string | null, error: string, description: string): string {
  const url = new URL(redirectUri);
  url.searchParams.set('error', error);
  url.searchParams.set('error_description', description);
  if (state != null) url.searchParams.set('state', state);
  return url.toString();
}

export function validateAuthorizeQuery(
  config: AuthorizeDeps['config'],
  query: URLSearchParams,
): Validation {
  const clientId = query.get('client_id');
  const redirectUri = query.get('redirect_uri');
  if (clientId !== config.client_id) return { kind: 'page', message: '登録されていない client です。' };
  if (!redirectUri || !config.redirect_uris.includes(redirectUri)) {
    return { kind: 'page', message: '登録されていない redirect_uri です。' };
  }
  const state = query.get('state');
  const fail = (error: string, description: string): Validation => ({ kind: 'redirect', redirectUri, state, error, description });
  if (query.get('response_type') !== 'code') return fail('unsupported_response_type', 'response_type must be code');
  const challenge = query.get('code_challenge') ?? '';
  if (query.get('code_challenge_method') !== 'S256' || !isValidCodeChallenge(challenge)) {
    return fail('invalid_request', 'PKCE S256 code_challenge is required');
  }
  const scopes = parseRequestedScopes(query.get('scope'));
  if (!scopes) return fail('invalid_scope', 'unknown scope');
  const expectedResource = resourceUrl(config);
  const resource = query.get('resource');
  if (resource != null && resource !== expectedResource) return fail('invalid_target', 'unknown resource');
  return {
    kind: 'ok',
    request: { clientId, redirectUri, state, codeChallenge: challenge, scopes, resource: expectedResource },
  };
}

function htmlPage(c: Context, body: string, status: 200 | 400 | 403 | 429 | 503) {
  return c.body(body, status, CONSENT_PAGE_HEADERS);
}

export function buildAuthorizeRouter(deps: AuthorizeDeps): Hono {
  const app = new Hono();

  app.get(AUTHORIZE_PATH, async (c) => {
    if (deps.store.isDisabled()) return htmlPage(c, renderErrorPage('リモート MCP は停止中です。'), 503);
    if (!deps.takeOAuthQuota()) return htmlPage(c, renderErrorPage('しばらく待ってから試してください。'), 429);
    const identity = await deps.identity.verify(c.req.header(ACCESS_JWT_HEADER));
    if (!identity.ok) {
      deps.audit.record({ event: 'oauth.authorize', outcome: 'denied', reason: identity.reason });
      return htmlPage(c, renderErrorPage('本人確認 (Cloudflare Access) を通っていません。'), 403);
    }
    const validation = validateAuthorizeQuery(deps.config, new URL(c.req.url).searchParams);
    if (validation.kind === 'page') {
      deps.audit.record({ event: 'oauth.authorize', subject: identity.email, outcome: 'denied', reason: validation.message });
      return htmlPage(c, renderErrorPage(validation.message), 400);
    }
    if (validation.kind === 'redirect') {
      deps.audit.record({ event: 'oauth.authorize', subject: identity.email, outcome: 'denied', reason: validation.error });
      return c.redirect(errorRedirect(validation.redirectUri, validation.state, validation.error, validation.description), 302);
    }
    const requestId = deps.consents.put(identity.email, validation.request);
    return htmlPage(c, renderConsentPage({
      requestId,
      email: identity.email,
      redirectUri: validation.request.redirectUri,
      scopes: validation.request.scopes,
    }), 200);
  });

  app.post(AUTHORIZE_PATH, async (c) => {
    if (deps.store.isDisabled()) return htmlPage(c, renderErrorPage('リモート MCP は停止中です。'), 503);
    const identity = await deps.identity.verify(c.req.header(ACCESS_JWT_HEADER));
    if (!identity.ok) {
      deps.audit.record({ event: 'oauth.consent', outcome: 'denied', reason: identity.reason });
      return htmlPage(c, renderErrorPage('本人確認 (Cloudflare Access) を通っていません。'), 403);
    }
    const form = new URLSearchParams(await c.req.text());
    const request = deps.consents.take(form.get('request_id') ?? '', identity.email);
    if (!request) {
      deps.audit.record({ event: 'oauth.consent', subject: identity.email, outcome: 'denied', reason: 'consent_request_unknown' });
      return htmlPage(c, renderErrorPage('同意の要求が見つからないか、期限が切れています。最初からやり直してください。'), 400);
    }
    if (form.get('decision') !== 'approve') {
      deps.audit.record({ event: 'oauth.consent', subject: identity.email, outcome: 'denied', reason: 'user_denied' });
      return c.redirect(errorRedirect(request.redirectUri, request.state, 'access_denied', 'the user denied the request'), 302);
    }
    const code = deps.store.issueAuthorizationCode({
      clientId: request.clientId,
      redirectUri: request.redirectUri,
      codeChallenge: request.codeChallenge,
      scopes: request.scopes,
      subject: identity.email,
      resource: request.resource,
    });
    deps.audit.record({ event: 'oauth.consent', subject: identity.email, outcome: 'ok', scopes: request.scopes });
    const url = new URL(request.redirectUri);
    url.searchParams.set('code', code);
    if (request.state != null) url.searchParams.set('state', request.state);
    url.searchParams.set('iss', deps.config.public_base_url);
    return c.redirect(url.toString(), 302);
  });

  return app;
}
