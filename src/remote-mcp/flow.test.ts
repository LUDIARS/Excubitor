/**
 * OAuth の一連の流れ (authorize → 同意 → token → /mcp → refresh) と、ツールの安全策を、
 * loopback の一時サーバ (port 0) で確かめる。下流と Access 検証は fake。
 */

import type { AddressInfo } from 'node:net';
import { serve, type ServerType } from '@hono/node-server';
import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { StreamableHTTPClientTransport } from '@modelcontextprotocol/sdk/client/streamableHttp.js';
import { afterEach, beforeEach, describe, expect, it } from 'vitest';

import { buildRemoteMcpApp } from './app.js';
import type { TokenStore } from './token-store.js';
import {
  fakeIdentity, FakeDownstream, memoryStore, PKCE_CHALLENGE, PKCE_VERIFIER,
  RecordingAudit, TEST_ACCESS_JWT, TEST_SECRET, testConfig,
} from './test-fixtures.js';

const REDIRECT = 'https://claude.ai/api/mcp/auth_callback';
const RESOURCE = 'https://mcp.example.com/mcp';
const BASIC = `Basic ${Buffer.from(`duet-claude-ai:${TEST_SECRET}`).toString('base64')}`;

let server: ServerType;
let base: string;
let store: TokenStore;
let downstream: FakeDownstream;
let audit: RecordingAudit;

beforeEach(async () => {
  store = memoryStore();
  downstream = new FakeDownstream();
  audit = new RecordingAudit();
  const app = buildRemoteMcpApp({ config: testConfig(), store, identity: fakeIdentity, downstream, audit });
  await new Promise<void>((resolve) => {
    server = serve({ fetch: app.fetch, hostname: '127.0.0.1', port: 0 }, () => resolve());
  });
  base = `http://127.0.0.1:${(server.address() as AddressInfo).port}`;
});

afterEach(async () => {
  await new Promise<void>((resolve) => server.close(() => resolve()));
  store.close();
});

function authorizeUrl(extra: Record<string, string> = {}): string {
  const params = new URLSearchParams({
    response_type: 'code', client_id: 'duet-claude-ai', redirect_uri: REDIRECT, state: 'st-1',
    code_challenge: PKCE_CHALLENGE, code_challenge_method: 'S256', resource: RESOURCE, ...extra,
  });
  return `${base}/oauth/authorize?${params}`;
}

async function obtainCode(scope?: string): Promise<string> {
  const page = await fetch(authorizeUrl(scope ? { scope } : {}), { headers: { 'cf-access-jwt-assertion': TEST_ACCESS_JWT } });
  expect(page.status).toBe(200);
  const requestId = /name="request_id" value="([^"]+)"/.exec(await page.text())?.[1] ?? '';
  const decision = await fetch(`${base}/oauth/authorize`, {
    method: 'POST',
    redirect: 'manual',
    headers: { 'cf-access-jwt-assertion': TEST_ACCESS_JWT, 'content-type': 'application/x-www-form-urlencoded' },
    body: new URLSearchParams({ request_id: requestId, decision: 'approve' }),
  });
  expect(decision.status).toBe(302);
  const location = new URL(decision.headers.get('location') ?? '');
  expect(location.origin + location.pathname).toBe(REDIRECT);
  expect(location.searchParams.get('state')).toBe('st-1');
  return location.searchParams.get('code') ?? '';
}

async function exchange(body: Record<string, string>) {
  return fetch(`${base}/oauth/token`, {
    method: 'POST',
    headers: { authorization: BASIC, 'content-type': 'application/x-www-form-urlencoded' },
    body: new URLSearchParams(body),
  });
}

async function accessToken(scope?: string): Promise<{ access: string; refresh: string }> {
  const code = await obtainCode(scope);
  const res = await exchange({ grant_type: 'authorization_code', code, redirect_uri: REDIRECT, code_verifier: PKCE_VERIFIER, resource: RESOURCE });
  expect(res.status).toBe(200);
  const json = await res.json() as { access_token: string; refresh_token: string };
  return { access: json.access_token, refresh: json.refresh_token };
}

async function connect(token: string): Promise<Client> {
  const client = new Client({ name: 'test', version: '0' });
  await client.connect(new StreamableHTTPClientTransport(new URL(`${base}/mcp`), {
    requestInit: { headers: { authorization: `Bearer ${token}` } },
  }));
  return client;
}

function textOf(result: unknown): string {
  return ((result as { content: Array<{ text: string }> }).content[0]?.text) ?? '';
}

describe('discovery', () => {
  it('serves PRM and AS metadata and a 401 that points at the PRM', async () => {
    const prm = await (await fetch(`${base}/.well-known/oauth-protected-resource/mcp`)).json() as Record<string, unknown>;
    expect(prm.resource).toBe(RESOURCE);
    expect(prm.authorization_servers).toEqual(['https://mcp.example.com']);
    const as = await (await fetch(`${base}/.well-known/oauth-authorization-server`)).json() as Record<string, unknown>;
    expect(as.code_challenge_methods_supported).toEqual(['S256']);
    expect(as).not.toHaveProperty('registration_endpoint');

    const res = await fetch(`${base}/mcp`, { method: 'POST', headers: { 'content-type': 'application/json' }, body: '{}' });
    expect(res.status).toBe(401);
    expect(res.headers.get('www-authenticate'))
      .toBe('Bearer resource_metadata="https://mcp.example.com/.well-known/oauth-protected-resource/mcp"');
  });
});

describe('authorize', () => {
  it('refuses without the Access identity and never redirects for a bad redirect_uri', async () => {
    expect((await fetch(authorizeUrl())).status).toBe(403);
    const bad = await fetch(authorizeUrl({ redirect_uri: 'https://evil.example/cb' }), {
      redirect: 'manual', headers: { 'cf-access-jwt-assertion': TEST_ACCESS_JWT },
    });
    expect(bad.status).toBe(400);
  });

  it('redirects with an error when PKCE is missing', async () => {
    const res = await fetch(authorizeUrl({ code_challenge_method: 'plain' }), {
      redirect: 'manual', headers: { 'cf-access-jwt-assertion': TEST_ACCESS_JWT },
    });
    expect(res.status).toBe(302);
    expect(new URL(res.headers.get('location') ?? '').searchParams.get('error')).toBe('invalid_request');
  });
});

describe('token', () => {
  it('rejects a wrong verifier, a replayed code and a wrong client', async () => {
    const code = await obtainCode();
    const wrong = await exchange({ grant_type: 'authorization_code', code, redirect_uri: REDIRECT, code_verifier: 'w'.repeat(64) });
    expect(wrong.status).toBe(400);
    expect(await wrong.json()).toEqual({ error: 'invalid_grant' });
    // 失敗した交換でも code は消費済み。
    const replay = await exchange({ grant_type: 'authorization_code', code, redirect_uri: REDIRECT, code_verifier: PKCE_VERIFIER });
    expect(replay.status).toBe(400);

    const badClient = await fetch(`${base}/oauth/token`, {
      method: 'POST',
      headers: { 'content-type': 'application/x-www-form-urlencoded' },
      body: new URLSearchParams({ grant_type: 'refresh_token', refresh_token: 'x', client_id: 'duet-claude-ai', client_secret: 'nope' }),
    });
    expect(badClient.status).toBe(401);
  });

  it('rotates refresh tokens and answers invalid_grant on reuse', async () => {
    const { refresh } = await accessToken();
    const first = await exchange({ grant_type: 'refresh_token', refresh_token: refresh });
    expect(first.status).toBe(200);
    const reuse = await exchange({ grant_type: 'refresh_token', refresh_token: refresh });
    expect(await reuse.json()).toEqual({ error: 'invalid_grant' });
  });
});

describe('mcp tools', () => {
  it('lists the tools and services, with only the summary fields', async () => {
    const client = await connect((await accessToken()).access);
    const tools = (await client.listTools()).tools.map((tool) => tool.name).sort();
    expect(tools).toEqual(['cc_spawn_session', 'ex_list_services', 'ex_restart_service', 'ex_service_status', 'ex_start_service', 'ex_stop_service']);
    const listed = JSON.parse(textOf(await client.callTool({ name: 'ex_list_services', arguments: {} }))) as { services: Array<Record<string, unknown>> };
    expect(listed.services[0]).toEqual({ code: 'memoria', name: 'Memoria', tier: 'personal', state: 'running', health_ok: true, allowed_actions: ['start', 'stop', 'restart'] });
    await client.close();
  });

  it('requires a confirm token for stop and binds it to the service', async () => {
    const client = await connect((await accessToken()).access);
    const first = JSON.parse(textOf(await client.callTool({ name: 'ex_stop_service', arguments: { code: 'memoria' } }))) as { confirm_token: string };
    expect(downstream.controls).toHaveLength(0);

    const misuse = await client.callTool({ name: 'ex_restart_service', arguments: { code: 'memoria', confirm_token: first.confirm_token } });
    expect(misuse.isError).toBe(true);
    expect(downstream.controls).toHaveLength(0);

    const again = JSON.parse(textOf(await client.callTool({ name: 'ex_stop_service', arguments: { code: 'memoria' } }))) as { confirm_token: string };
    const done = JSON.parse(textOf(await client.callTool({ name: 'ex_stop_service', arguments: { code: 'memoria', confirm_token: again.confirm_token } }))) as Record<string, unknown>;
    expect(done.ok).toBe(true);
    expect(done).not.toHaveProperty('command');
    expect(downstream.controls).toEqual([{ code: 'memoria', action: 'stop', actor: 'remote-mcp:owner@example.com' }]);
    await client.close();
  });

  it('refuses services outside the allowlist and Excubitor itself', async () => {
    const client = await connect((await accessToken()).access);
    expect((await client.callTool({ name: 'ex_start_service', arguments: { code: 'cernere' } })).isError).toBe(true);
    expect((await client.callTool({ name: 'ex_restart_service', arguments: { code: 'excubitor' } })).isError).toBe(true);
    expect(downstream.controls).toHaveLength(0);
    await client.close();
  });

  it('enforces scopes granted at consent', async () => {
    const client = await connect((await accessToken('excubitor.read')).access);
    expect((await client.callTool({ name: 'ex_start_service', arguments: { code: 'memoria' } })).isError).toBe(true);
    expect((await client.callTool({ name: 'cc_spawn_session', arguments: { template: 'grok-consult', project: 'Memoria', prompt: 'hi' } })).isError).toBe(true);
    expect(downstream.controls).toHaveLength(0);
    expect(downstream.spawns).toHaveLength(0);
    await client.close();
  });

  it('spawns only allowlisted templates and never logs the prompt', async () => {
    const client = await connect((await accessToken()).access);
    expect((await client.callTool({ name: 'cc_spawn_session', arguments: { template: 'other', project: 'Memoria', prompt: 'secret plan' } })).isError).toBe(true);
    const ok = await client.callTool({ name: 'cc_spawn_session', arguments: { template: 'grok-consult', project: 'Memoria', prompt: 'secret plan' } });
    expect(ok.isError).toBeFalsy();
    expect(downstream.spawns).toHaveLength(1);
    expect(JSON.stringify(audit.events)).not.toContain('secret plan');
    await client.close();
  });

  it('rejects browser origins and honours the kill switch', async () => {
    const { access } = await accessToken();
    const browser = await fetch(`${base}/mcp`, {
      method: 'POST', headers: { origin: 'https://evil.example', authorization: `Bearer ${access}`, 'content-type': 'application/json' }, body: '{}',
    });
    expect(browser.status).toBe(403);
    store.setDisabled(true);
    const disabled = await fetch(`${base}/mcp`, {
      method: 'POST', headers: { authorization: `Bearer ${access}`, 'content-type': 'application/json' }, body: '{}',
    });
    expect(disabled.status).toBe(503);
  });
});
