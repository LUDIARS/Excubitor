import { describe, expect, it } from 'vitest';

import { authenticateClient } from './client-auth.js';
import { ConfirmTokens } from './confirm-tokens.js';
import { allowedActions, decideControl, decideSpawn } from './policy.js';
import { parseRequestedScopes } from './scopes.js';
import { verifyPkceS256 } from './secrets.js';
import { PKCE_CHALLENGE, PKCE_VERIFIER, TEST_SECRET, testConfig } from './test-fixtures.js';

describe('policy', () => {
  const config = testConfig();

  it('allows only listed services and actions', () => {
    expect(decideControl(config, 'memoria', 'stop')).toEqual({ allowed: true });
    expect(decideControl(config, 'actio', 'stop')).toEqual({ allowed: false, reason: 'action_not_in_allowlist' });
    expect(decideControl(config, 'unknown', 'start')).toEqual({ allowed: false, reason: 'service_not_in_allowlist' });
  });

  it('always denies Excubitor itself and cloudflared even when listed', () => {
    expect(decideControl(config, 'excubitor', 'restart')).toEqual({ allowed: false, reason: 'service_always_denied' });
    expect(decideControl(config, 'excubitor-remote-mcp', 'stop').allowed).toBe(false);
    expect(allowedActions(config, 'excubitor')).toEqual([]);
    expect(allowedActions({ allowed_services: { cloudflared: ['stop'] } }, 'cloudflared')).toEqual([]);
  });

  it('uses the "*" entry for services without their own entry, but still denies Excubitor and cloudflared', () => {
    const wildcard = { allowed_services: { '*': ['start', 'stop', 'restart'] as Array<'start' | 'stop' | 'restart'>, actio: ['start'] as Array<'start'> } };
    expect(decideControl(wildcard, 'cernere', 'restart')).toEqual({ allowed: true });
    expect(decideControl(wildcard, 'actio', 'stop')).toEqual({ allowed: false, reason: 'action_not_in_allowlist' });
    expect(decideControl(wildcard, 'excubitor', 'restart').allowed).toBe(false);
    expect(decideControl(wildcard, 'cloudflared', 'stop').allowed).toBe(false);
    expect(allowedActions(wildcard, 'excubitor-remote-mcp')).toEqual([]);
  });

  it('allows spawn only for listed template and project', () => {
    expect(decideSpawn(config, 'grok-consult', 'Memoria')).toEqual({ allowed: true });
    expect(decideSpawn(config, 'gemini-any', 'Memoria').allowed).toBe(false);
    expect(decideSpawn(config, 'grok-consult', 'Excubitor').allowed).toBe(false);
  });
});

describe('ConfirmTokens', () => {
  it('binds a token to subject, service and action, once', () => {
    const tokens = new ConfirmTokens(() => 0);
    const { token } = tokens.issue('me', 'memoria', 'stop');
    expect(tokens.consume(token, 'me', 'memoria', 'restart')).toBe(false);
    const second = tokens.issue('me', 'memoria', 'stop').token;
    expect(tokens.consume(second, 'me', 'memoria', 'stop')).toBe(true);
    expect(tokens.consume(second, 'me', 'memoria', 'stop')).toBe(false);
  });

  it('expires after the ttl', () => {
    let now = 0;
    const tokens = new ConfirmTokens(() => now);
    const { token } = tokens.issue('me', 'memoria', 'stop');
    now = 61_000;
    expect(tokens.consume(token, 'me', 'memoria', 'stop')).toBe(false);
  });
});

describe('scopes / PKCE / client auth', () => {
  it('parses scopes and rejects unknown ones', () => {
    expect(parseRequestedScopes(undefined)).toHaveLength(3);
    expect(parseRequestedScopes('excubitor.read')).toEqual(['excubitor.read']);
    expect(parseRequestedScopes('excubitor.read admin')).toBeNull();
  });

  it('verifies S256 only', () => {
    expect(verifyPkceS256(PKCE_VERIFIER, PKCE_CHALLENGE)).toBe(true);
    expect(verifyPkceS256('w'.repeat(64), PKCE_CHALLENGE)).toBe(false);
    expect(verifyPkceS256('short', PKCE_CHALLENGE)).toBe(false);
  });

  it('accepts basic and post client auth for the registered client only', () => {
    const client = { clientId: 'duet-claude-ai', clientSecret: TEST_SECRET };
    const basic = `Basic ${Buffer.from(`duet-claude-ai:${TEST_SECRET}`).toString('base64')}`;
    expect(authenticateClient(client, basic, new URLSearchParams()).ok).toBe(true);
    const post = new URLSearchParams({ client_id: 'duet-claude-ai', client_secret: TEST_SECRET });
    expect(authenticateClient(client, undefined, post).ok).toBe(true);
    const wrong = new URLSearchParams({ client_id: 'duet-claude-ai', client_secret: 'nope' });
    expect(authenticateClient(client, undefined, wrong).ok).toBe(false);
    expect(authenticateClient(client, undefined, new URLSearchParams({ client_id: 'duet-claude-ai' })).ok).toBe(false);
  });
});
