import { describe, expect, it } from 'vitest';

import { memoryStore, PKCE_CHALLENGE } from './test-fixtures.js';

const GRANT = {
  clientId: 'duet-claude-ai',
  redirectUri: 'https://claude.ai/api/mcp/auth_callback',
  codeChallenge: PKCE_CHALLENGE,
  scopes: ['excubitor.read'],
  subject: 'owner@example.com',
  resource: 'https://mcp.example.com/mcp',
};

describe('TokenStore', () => {
  it('consumes an authorization code once', () => {
    const store = memoryStore();
    const code = store.issueAuthorizationCode(GRANT);
    expect(store.consumeAuthorizationCode(code)?.subject).toBe('owner@example.com');
    expect(store.consumeAuthorizationCode(code)).toBeNull();
  });

  it('rejects an expired authorization code', () => {
    let now = 1_000_000;
    const store = memoryStore(() => now);
    const code = store.issueAuthorizationCode(GRANT);
    now += 61_000;
    expect(store.consumeAuthorizationCode(code)).toBeNull();
  });

  it('verifies access tokens and expires them', () => {
    let now = 1_000_000;
    const store = memoryStore(() => now);
    const tokens = store.issueTokens(GRANT);
    expect(store.verifyAccessToken(tokens.accessToken)?.resource).toBe(GRANT.resource);
    expect(store.verifyAccessToken(tokens.refreshToken)).toBeNull();
    now += 601_000;
    expect(store.verifyAccessToken(tokens.accessToken)).toBeNull();
  });

  it('rotates refresh tokens and revokes the family on reuse', () => {
    const store = memoryStore();
    const first = store.issueTokens(GRANT);
    const rotated = store.rotateRefreshToken(first.refreshToken, GRANT.clientId);
    expect(rotated.ok).toBe(true);
    if (!rotated.ok) return;
    // 旧 access は rotation で失効する。
    expect(store.verifyAccessToken(first.accessToken)).toBeNull();
    expect(store.verifyAccessToken(rotated.tokens.accessToken)).not.toBeNull();

    expect(store.rotateRefreshToken(first.refreshToken, GRANT.clientId)).toEqual({ ok: false, reason: 'reused' });
    expect(store.verifyAccessToken(rotated.tokens.accessToken)).toBeNull();
    expect(store.rotateRefreshToken(rotated.tokens.refreshToken, GRANT.clientId)).toEqual({ ok: false, reason: 'revoked' });
  });

  it('rejects a refresh token presented by another client', () => {
    const store = memoryStore();
    const tokens = store.issueTokens(GRANT);
    expect(store.rotateRefreshToken(tokens.refreshToken, 'other')).toEqual({ ok: false, reason: 'client_mismatch' });
  });

  it('revokes everything and keeps the kill switch', () => {
    const store = memoryStore();
    const tokens = store.issueTokens(GRANT);
    expect(store.revokeAll()).toBe(2);
    expect(store.verifyAccessToken(tokens.accessToken)).toBeNull();
    expect(store.isDisabled()).toBe(false);
    store.setDisabled(true);
    expect(store.isDisabled()).toBe(true);
  });
});
