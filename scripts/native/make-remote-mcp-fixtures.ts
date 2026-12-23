// native/tests/fixtures/remote-mcp.json: a session with the Node remote MCP server (src/remote-mcp/), step by step: what was asked, what
// came back, what the audit log and Excubitor / Concordia saw. native/tests/remote_mcp_test.cpp asks the C++ one the same.
//   npx tsx scripts/native/make-remote-mcp-fixtures.ts
import { createHash } from 'node:crypto';
import { createServer, request, type Server } from 'node:http';
import type { AddressInfo } from 'node:net';
import { writeFileSync } from 'node:fs';
import { serve } from '@hono/node-server';
import { buildRemoteMcpApp } from '../../src/remote-mcp/app.js';
import { parseRemoteMcpSection } from '../../src/remote-mcp/config.js';
import { createDownstream } from '../../src/remote-mcp/downstream.js';
import { TokenStore } from '../../src/remote-mcp/token-store.js';

const SECRET = 'test-client-secret-0123456789abcdef';
const EMAIL = 'owner@example.com';
const section = {
  public_base_url: 'https://mcp.example.com', client_id: 'duet-claude-ai', allowed_emails: [EMAIL],
  redirect_uris: ['https://claude.ai/api/mcp/auth_callback', 'https://claude.ai/cb?keep=1&state=old'],
  access: { team_domain: 'team.cloudflareaccess.com', audience: 'a'.repeat(64) },
  allowed_services: { memoria: ['start', 'restart'], actio: ['start'], excubitor: ['restart'] },
  spawn: { templates: ['grok-consult'], projects: ['Memoria'] },
  rate_limits: { read: 60, control: 60, spawn: 3, oauth: 60 },
};
/** What Excubitor and Concordia answer: [status, body]. The C++ test has the same table. */
const ANSWERS: Record<string, [number, string]> = {
  'GET /api/v1/services': [200, JSON.stringify({ services: [
    { code: 'memoria', name: 'Memoria', state: 'running', health_ok: true, pid: 5, env: { S: 'x' }, catalog_snapshot: { tier: 'personal', cwd: '/x' } },
    { code: 'actio' }, { code: 'excubitor', state: 'running', health_ok: null, catalog_snapshot: null },
  ] })],
  'GET /api/v1/services/memoria': [200, JSON.stringify({ code: 'memoria', name: 'Memoria', state: 'running', health_ok: false, health_detail: 'HTTP 500', port: 5180, git_branch: 'main', git_hash: 'abc', package_version: '1.0', updated_at: 1767225600123, catalog_snapshot: { tier: 'personal', disabled: true } })],
  'GET /api/v1/services/actio': [200, JSON.stringify({ code: 'actio' })],
  'GET /api/v1/services/none': [404, '{"error":"not_found"}'],
  'GET /api/v1/services/broken': [500, 'oops'],
  'POST /api/v1/services/memoria/control': [200, JSON.stringify({ ok: true, exit_code: 0, stdout: `${'あ'.repeat(1990)}${'b'.repeat(20)}`, stderr: '', command: 'secret command line' })],
  'POST /api/v1/services/actio/control': [409, JSON.stringify({ ok: false, exit_code: 'no', error: 'busy', stderr: 'why' })],
  'POST /v1/admin/spawn-session': [200, JSON.stringify({ session_id: 'S1' })],
};
let calls: unknown[] = [];
const others = createServer((req, res) => {
  let body = '';
  req.on('data', (chunk) => { body += chunk; });
  req.on('end', () => {
    calls.push({ method: req.method, path: req.url, actor: req.headers['x-excubitor-actor'] ?? null, caller: req.headers['x-concordia-remote-caller'] ?? null, authorization: req.headers.authorization ?? null, body });
    const [status, text] = ANSWERS[`${req.method} ${req.url}`] ?? [404, ''];
    res.statusCode = status;
    res.end(text);
  });
});
const listening = (server: Server) => new Promise<number>((done) => server.listen(0, '127.0.0.1', () => done((server.address() as AddressInfo).port)));
const base = `http://127.0.0.1:${await listening(others)}`;

const T0 = 1_767_225_600_000;
let now = T0;
let audits: unknown[] = [];
const store = new TokenStore(':memory:', { accessTtlSec: 600, refreshTtlSec: 3600, now: () => now });
const app = buildRemoteMcpApp({
  config: { ...parseRemoteMcpSection(section), clientSecret: SECRET }, store, now: () => now,
  identity: { verify: async (jwt) => (jwt === 'owner-jwt' ? { ok: true, email: EMAIL } : { ok: false, reason: jwt ? 'access_jwt_bad_signature' : 'access_jwt_missing' }) },
  downstream: createDownstream({ excubitorUrl: base, concordiaUrl: base, concordiaCallerToken: 'c'.repeat(32) }),
  audit: { record: (event) => { audits.push(event); } },
});
const port = await new Promise<number>((done) => { serve({ fetch: app.fetch, port: 0, hostname: '127.0.0.1' }, (info) => done(info.port)); });

interface Step { method: string; path: string; headers?: Record<string, string>; body?: string; /** after the start */ at?: number; disabled?: boolean; /** name -> regex with one group, in the body or the location */ capture?: Record<string, string> }
const found: Record<string, string> = {};
const filled = (text: string) => text.replace(/\{\{(\w+)\}\}/g, (_, name: string) => found[name] ?? '');
const masked = (text: string) => Object.entries(found).reduce((out, [name, value]) => out.replaceAll(value, `{{${name}}}`), text);
const ask = (step: Step) => new Promise<{ status: number; headers: Record<string, unknown>; body: string }>((done, fail) => {
  const req = request({ host: '127.0.0.1', port, method: step.method, path: filled(step.path), headers: Object.fromEntries(Object.entries(step.headers ?? {}).map(([name, value]) => [name, filled(value)])) }, (res) => {
    let body = '';
    res.setEncoding('utf8');
    res.on('data', (chunk) => { body += chunk; });
    res.on('end', () => done({ status: res.statusCode!, headers: res.headers, body }));
  });
  req.on('error', fail);
  req.end(filled(step.body ?? ''));
});

const VERIFIER = 'v'.repeat(64);
const CHALLENGE = createHash('sha256').update(VERIFIER).digest('base64url');
const REDIRECT = section.redirect_uris[0]!;
const owner = { 'cf-access-jwt-assertion': 'owner-jwt' };
const query = (more: Record<string, string | null> = {}) => {
  const all: Record<string, string | null> = { response_type: 'code', client_id: 'duet-claude-ai', redirect_uri: REDIRECT, state: 'st 1&あ', code_challenge: CHALLENGE, code_challenge_method: 'S256', resource: 'https://mcp.example.com/mcp', ...more };
  return new URLSearchParams(Object.entries(all).filter((one): one is [string, string] => one[1] !== null)).toString();
};
const form = { 'content-type': 'application/x-www-form-urlencoded' };
const basic = (id: string, secret: string) => ({ authorization: `Basic ${Buffer.from(`${id}:${secret}`).toString('base64')}` });
const client = { ...form, ...basic('duet-claude-ai', SECRET) };
const authorize = (more: Record<string, string | null> = {}, rest: Partial<Step> = {}): Step => ({ method: 'GET', path: `/oauth/authorize?${query(more)}`, headers: owner, ...rest });
const page = (more: Record<string, string | null> = {}): Step => authorize(more, { capture: { consent: 'name="request_id" value="([^"]+)"' } });
const decide = (decision: string, rest: Partial<Step> = {}): Step => ({ method: 'POST', path: '/oauth/authorize', headers: { ...form, ...owner }, body: `request_id={{consent}}&decision=${decision}`, ...rest });
const approve = decide('approve', { capture: { code: '[?&]code=([^&]+)' } });
const token = (body: Record<string, string>, headers: Record<string, string> = client): Step => ({ method: 'POST', path: '/oauth/token', headers, body: new URLSearchParams(body).toString().replace(/%7B%7B(\w+)%7D%7D/g, '{{$1}}') });
const exchange = (more: Record<string, string> = {}, headers = client): Step => token({ grant_type: 'authorization_code', code: '{{code}}', redirect_uri: REDIRECT, code_verifier: VERIFIER, ...more }, headers);
const keep = (step: Step): Step => ({ ...step, capture: { access: '"access_token":"([^"]+)"', refresh: '"refresh_token":"([^"]+)"' } });
const refresh = (name = 'refresh') => token({ grant_type: 'refresh_token', refresh_token: `{{${name}}}` });
const mcp = (message: unknown, headers: Record<string, string> = {}, rest: Partial<Step> = {}): Step => ({
  method: 'POST', path: '/mcp', headers: { 'content-type': 'application/json', accept: 'application/json, text/event-stream', authorization: 'Bearer {{access}}', ...headers }, body: JSON.stringify(message), ...rest,
});
const tool = (name: string, args?: unknown, rest: Partial<Step> = {}): Step => mcp({ jsonrpc: '2.0', id: 1, method: 'tools/call', params: { name, ...(args === undefined ? {} : { arguments: args }) } }, {}, rest);
const CONFIRM = { capture: { confirm: 'confirm_token\\\\": \\\\"([^"\\\\]+)' } };

const steps: Step[] = [
  { method: 'GET', path: '/health' }, { method: 'HEAD', path: '/health' }, { method: 'GET', path: '/.well-known/oauth-protected-resource' }, { method: 'GET', path: '/.well-known/oauth-protected-resource/mcp' }, { method: 'GET', path: '/.well-known/oauth-authorization-server' },
  { method: 'GET', path: '/' }, { method: 'POST', path: '/health' }, { method: 'GET', path: '/oauth/token' }, { method: 'POST', path: '/oauth/register', headers: { 'content-type': 'application/json' }, body: '{}' },
  { method: 'GET', path: '/mcp' }, { method: 'DELETE', path: '/mcp' }, { method: 'POST', path: '/mcp', headers: { 'content-type': 'application/json' }, body: '{}' },
  mcp({}, { authorization: 'Bearer exrm_at_unknown' }), mcp({}, { authorization: 'Basic x' }), mcp({}, { origin: 'https://claude.ai' }),
  authorize({}, { headers: {} }), authorize({}, { headers: { 'cf-access-jwt-assertion': 'forged' } }), authorize({ client_id: 'other' }), authorize({ redirect_uri: 'https://evil.example/cb' }), authorize({ redirect_uri: null }),
  authorize({ response_type: 'token' }), authorize({ code_challenge_method: 'plain' }), authorize({ code_challenge: 'short' }), authorize({ code_challenge: null, state: null }), authorize({ scope: 'excubitor.read admin' }), authorize({ resource: 'https://other.example/mcp' }),
  authorize({ response_type: 'token', redirect_uri: section.redirect_uris[1]! }),
  page({ scope: 'excubitor.read excubitor.read  excubitor.control', resource: null }), decide('deny'), decide('approve'),
  page(), decide('approve', { headers: form }), decide('approve', { headers: { ...form, 'cf-access-jwt-assertion': 'forged' } }), approve, decide('approve'),
  exchange({}, { ...form, ...basic('duet-claude-ai', 'nope') }), exchange({}, { ...form, ...basic('other', SECRET) }), exchange({}, { 'content-type': 'application/json' } as never), exchange({ resource: 'https://other.example' }), token({ grant_type: 'password' }), token({}), token({ grant_type: 'refresh_token' }, form),
  exchange({ code_verifier: 'w'.repeat(64) }), exchange(),
  page(), approve, exchange({ redirect_uri: 'https://evil.example/cb' }), page(), approve, { ...exchange(), at: 61_001 }, { ...page(), at: 0 }, approve, { ...page(), at: 0 }, { ...approve, at: 600_001 },
  { ...page({ state: null, redirect_uri: section.redirect_uris[1]! }), at: 0 }, approve, keep(exchange({ redirect_uri: section.redirect_uris[1]!, resource: 'https://mcp.example.com/mcp', client_id: 'duet-claude-ai', client_secret: SECRET }, form as never)),
  mcp({ jsonrpc: '2.0', id: 1, method: 'ping' }), mcp({ jsonrpc: '2.0', id: 1, method: 'ping' }, { authorization: 'bearer   {{access}} ' }), mcp({ jsonrpc: '2.0', id: 1, method: 'ping' }, { authorization: 'Bearer {{refresh}}' }), mcp({ jsonrpc: '2.0', id: 1, method: 'ping' }, { accept: 'application/json' }), mcp({ jsonrpc: '2.0', method: 'notifications/initialized' }),
  tool('ex_list_services'), tool('ex_list_services', { extra: 1 }), tool('ex_service_status', { code: 'memoria' }), tool('ex_service_status', { code: 'actio' }), tool('ex_service_status', { code: 'none' }), tool('ex_service_status', { code: 'broken' }), tool('ex_service_status', { code: 'No' }), tool('ex_service_status', {}), tool('ex_service_status'), tool('nothing'),
  tool('ex_start_service', { code: 'memoria' }), tool('ex_start_service', { code: 'actio' }), tool('ex_start_service', { code: 'cernere' }), tool('ex_start_service', { code: 'excubitor' }), tool('ex_start_service', { code: 'my-cloudflared' }), tool('ex_restart_service', { code: 'actio' }), tool('ex_restart_service', { code: 'excubitor-viewer-dmz' }),
  tool('ex_restart_service', { code: 'memoria' }, CONFIRM), tool('ex_restart_service', { code: 'memoria', confirm_token: 'cfm_wrong' }), tool('ex_restart_service', { code: 'memoria', confirm_token: '{{confirm}}' }), tool('ex_restart_service', { code: 'memoria', confirm_token: '{{confirm}}' }),
  tool('ex_restart_service', { code: 'memoria' }, CONFIRM), tool('ex_restart_service', { code: 'memoria', confirm_token: '{{confirm}}' }, { at: 60_001 }), tool('ex_restart_service', { code: 'memoria', confirm_token: 'x'.repeat(129) }, { at: 0 }),
  tool('cc_spawn_session', { template: 'other', project: 'Memoria', prompt: 'secret plan あ' }), tool('cc_spawn_session', { template: 'grok-consult', project: 'Other', prompt: 'secret plan' }), tool('cc_spawn_session', { template: 'grok-consult', project: 'Memoria', prompt: 'secret plan', model: 'm' }), tool('cc_spawn_session', { template: 'grok-consult', project: 'Memoria', prompt: 'x' }), tool('cc_spawn_session', { template: '', project: 'Memoria' }),
  tool('cc_spawn_session', { template: 'grok-consult', project: 'Memoria', prompt: 'x' }, { at: 60_001 }),
  mcp({ jsonrpc: '2.0', id: 1, method: 'ping' }, {}, { at: 600_001 }),
  { ...refresh(), at: 0, capture: { access2: '"access_token":"([^"]+)"', refresh2: '"refresh_token":"([^"]+)"' } }, mcp({ jsonrpc: '2.0', id: 1, method: 'ping' }), mcp({ jsonrpc: '2.0', id: 1, method: 'ping' }, { authorization: 'Bearer {{access2}}' }),
  refresh(), mcp({ jsonrpc: '2.0', id: 1, method: 'ping' }, { authorization: 'Bearer {{access2}}' }), refresh('refresh2'), { ...refresh('refresh2'), at: 0 },
  page({ scope: 'excubitor.read' }), approve, keep(exchange()), tool('ex_start_service', { code: 'memoria' }), tool('cc_spawn_session', { template: 'grok-consult', project: 'Memoria', prompt: 'hi' }), tool('ex_service_status', { code: 'memoria' }),
  { method: 'POST', path: '/oauth/revoke', headers: { ...form, ...basic('duet-claude-ai', 'nope') }, body: 'token={{access}}' }, { method: 'POST', path: '/oauth/revoke', headers: { 'content-type': 'text/plain' }, body: 'token={{access}}' }, mcp({ jsonrpc: '2.0', id: 1, method: 'ping' }),
  { method: 'POST', path: '/oauth/revoke', headers: client, body: 'token=unknown' }, { method: 'POST', path: '/oauth/revoke', headers: client, body: 'token={{refresh}}' }, mcp({ jsonrpc: '2.0', id: 1, method: 'ping' }), { ...refresh() },
  page(), approve, keep(exchange()), { ...refresh(), at: 3_600_001 }, { ...mcp({ jsonrpc: '2.0', id: 1, method: 'ping' }), at: 0, disabled: true }, authorize({}, { disabled: true }), decide('approve', { disabled: true }), { ...refresh(), disabled: true }, { method: 'GET', path: '/health', disabled: true }, { method: 'GET', path: '/.well-known/oauth-authorization-server', disabled: true },
  ...Array.from({ length: 62 }, () => authorize({ client_id: 'other' }, { at: 7_200_000 })), { ...refresh(), at: 7_200_000 }, { method: 'POST', path: '/oauth/revoke', headers: client, body: 'token=x', at: 7_200_000 },
];
const HEADERS = ['content-type', 'location', 'cache-control', 'pragma', 'www-authenticate', 'x-frame-options', 'content-security-policy', 'referrer-policy', 'allow'];
const rows = [];
for (const step of steps) {
  now = T0 + (step.at ?? 0);
  store.setDisabled(step.disabled === true);
  audits = [];
  calls = [];
  const answer = await ask(step);
  for (const [name, pattern] of Object.entries(step.capture ?? {})) {
    const value = new RegExp(pattern).exec(`${String(answer.headers.location ?? '')}\n${answer.body}`)?.[1];
    if (value) found[name] = value;
  }
  const headers = Object.fromEntries(HEADERS.filter((name) => answer.headers[name] !== undefined).map((name) => [name, masked(String(answer.headers[name]))]));
  rows.push({ step, answer: { status: answer.status, headers, body: masked(answer.body) }, audits: JSON.parse(masked(JSON.stringify(audits))), calls });
}
writeFileSync('native/tests/fixtures/remote-mcp.json', `${JSON.stringify({ section, answers: ANSWERS, start: T0, rows }, null, 1).replaceAll(base, 'http://127.0.0.1:1')}\n`);
console.log(rows.length, 'steps');
process.exit(0);
