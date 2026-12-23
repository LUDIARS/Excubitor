/**
 * Writes native/tests/fixtures/cloudflare.json: requests to the Cloudflare broker's routes, what a made-up Cloudflare
 * answers, and what the Node routes then answer and ask of Cloudflare. native/tests/cf_tunnel_test.cpp plays them to the C++ routes.
 *
 *   npx tsx scripts/native/make-cloudflare-fixtures.ts
 */
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

const folder = mkdtempSync(join(tmpdir(), 'ex-cf-fixtures-'));
process.env.EXCUBITOR_CONFIG_PATH = join(folder, 'config.enc');
process.env.EXCUBITOR_MASTER_KEY = 'made-up-key-for-fixtures-only-0123456789';
process.env.EXCUBITOR_CF_API_TOKEN = 'made-up-token';
process.env.EXCUBITOR_CF_ACCOUNT_ID = 'a'.repeat(32);
process.env.EXCUBITOR_CF_TUNNEL_ALLOWED_HOSTNAMES = 'app.example.com, Deep.Sub.Example.com';
process.env.LOG_LEVEL = 'silent';

const account = `/accounts/${'a'.repeat(32)}`;
const audience = 'B'.repeat(64);
const policyRules = {
  id: 'p1', name: 'Friends', decision: 'allow', reusable: true,
  include: [{ email: { email: 'One@example.com' } }], require: [{ login_method: { id: 'idp1' } }], exclude: [],
};
const appConfig = {
  id: 'app1', uid: 'u', aud: audience, created_at: 'x', updated_at: 'y', name: 'App', domain: 'app.example.com', type: 'self_hosted',
  session_duration: '24h', policies: [{ id: 'p1', precedence: 1, name: 'Friends', include: [] }, { id: 'p2' }, 'odd'], read_service_tokens_from_header: 'X-Old',
};
const ingress = [
  { hostname: 'app.example.com', service: 'http://localhost:1', path: '/api', originRequest: { access: { required: true, teamName: 't', audTag: ['x'] } } },
  { hostname: 'other.example.com', service: 'http://localhost:2' },
  { service: 'http_status:404' },
];

/** Results by "METHOD path"; a list is answered one after the other, a {status, text} as it is. */
type Raw = { status: number; text: string };
type Answers = Record<string, unknown>;
const base: Answers = {
  [`GET ${account}/cfd_tunnel?is_deleted=false`]: [{ id: 't1', name: 'home', status: 'down' }],
  [`GET ${account}/cfd_tunnel/t1/configurations`]: { config: { ingress, 'warp-routing': { enabled: false } } },
  [`PUT ${account}/cfd_tunnel/t1/configurations`]: { config: null },
  [`DELETE ${account}/cfd_tunnel/t1`]: { id: 't1' },
  [`GET /zones?name=example.com&account.id=${'a'.repeat(32)}`]: [{ id: 'z1', name: 'Example.com' }],
  [`GET /zones?name=sub.example.com&account.id=${'a'.repeat(32)}`]: [],
  'GET /zones/z1/dns_records?name=app.example.com': [],
  'POST /zones/z1/dns_records': { id: 'r1', type: 'CNAME', name: 'app.example.com', content: 't1.cfargotunnel.com', proxied: true },
  'DELETE /zones/z1/dns_records/r1': { id: 'r1' },
  [`GET ${account}/access/policies`]: [{ id: 'p1', name: 'Friends', decision: 'allow' }, { id: 'p2', name: 'No', decision: 'deny' }, { id: 'p3' }],
  [`GET ${account}/access/policies/p1`]: policyRules,
  [`PUT ${account}/access/policies/p1`]: {},
  [`GET ${account}/access/identity_providers`]: [{ id: 'idp1', name: 'Google', type: 'google', config: { client_secret: 's' } }, { id: 'idp2' }],
  [`GET ${account}/access/organizations`]: { auth_domain: 'Team.cloudflareaccess.com' },
  [`GET ${account}/access/apps`]: [
    { id: 'app1', name: 'App', domain: 'app.example.com', aud: audience, type: 'self_hosted' },
    { id: 'app2', name: 'Path', domain: 'deep.sub.example.com/oauth', aud: audience, type: 'self_hosted' },
  ],
  [`POST ${account}/access/apps`]: { id: 'app9', aud: audience },
  [`GET ${account}/access/apps/app1`]: appConfig,
  [`PUT ${account}/access/apps/app1`]: {},
  [`DELETE ${account}/access/apps/app1`]: {},
};

interface Case { name: string; method: string; path: string; body?: unknown; text?: string; answers?: Record<string, unknown> }
const post = (name: string, path: string, body: unknown, answers?: Answers): Case => ({ name, method: 'POST', path, body, answers });
const put = (name: string, path: string, body: unknown, answers?: Answers): Case => ({ name, method: 'PUT', path, body, answers });
const get = (name: string, path: string, answers?: Answers): Case => ({ name, method: 'GET', path, answers });
const tunnels = `GET ${account}/cfd_tunnel?is_deleted=false`;
const config = `GET ${account}/cfd_tunnel/t1/configurations`;
const records = 'GET /zones/z1/dns_records?name=app.example.com';
const apps = `GET ${account}/access/apps`;
const cname = { id: 'r1', type: 'CNAME', name: 'app.example.com', content: 'T1.cfargotunnel.com', proxied: true };
const raw = (status: number, text: string): Raw => ({ status, text });

const cases: Case[] = [
  get('routes', '/api/v1/cf-tunnel/routes'),
  get('routes by name', '/api/v1/cf-tunnel/routes?tunnel=home'),
  get('routes of an unknown tunnel', '/api/v1/cf-tunnel/routes?tunnel=else'),
  get('routes with two tunnels', '/api/v1/cf-tunnel/routes', { [tunnels]: [{ id: 't1', name: 'home' }, { id: 't2', name: 'x' }] }),
  get('routes refused by Cloudflare', '/api/v1/cf-tunnel/routes', { [tunnels]: raw(403, '{"success":false,"errors":[{"code":10000,"message":"Authentication error"},{}]}') }),
  get('routes without JSON', '/api/v1/cf-tunnel/routes', { [tunnels]: raw(502, '<html>') }),
  get('routes without details', '/api/v1/cf-tunnel/routes', { [tunnels]: raw(500, '{"success":false}') }),
  get('no configuration', '/api/v1/cf-tunnel/routes', { [config]: { config: null } }),
  post('add', '/api/v1/cf-tunnel/routes', { hostname: ' App.example.com', service: ' http://localhost:3 ' }),
  post('add with a path and Access', '/api/v1/cf-tunnel/routes', { hostname: 'app.example.com', service: 'http://localhost:3', path: '/x', require_access: true }),
  post('add with Access but no application', '/api/v1/cf-tunnel/routes', { hostname: 'deep.sub.example.com', service: 'http://localhost:3', require_access: true }),
  post('add twice', '/api/v1/cf-tunnel/routes', { hostname: 'app.example.com', service: 'http://localhost:3', path: ' /api ' }),
  post('add outside the list', '/api/v1/cf-tunnel/routes', { hostname: 'other.example.com', service: 'http://localhost:3' }),
  post('add without a last rule', '/api/v1/cf-tunnel/routes', { hostname: 'app.example.com', service: 'x' }, { [config]: { config: { ingress: [{ service: 'a' }, { hostname: 'b', service: 'c' }] } } }),
  post('add without a service', '/api/v1/cf-tunnel/routes', { hostname: 'app.example.com' }),
  post('add a blank service', '/api/v1/cf-tunnel/routes', { hostname: 'app.example.com', service: ' ' }),
  { name: 'add without JSON', method: 'POST', path: '/api/v1/cf-tunnel/routes', text: 'no' },
  post('add, and Cloudflare tells the new state', '/api/v1/cf-tunnel/routes', { hostname: 'app.example.com', service: 'x' }, { [`PUT ${account}/cfd_tunnel/t1/configurations`]: { config: { ingress: [{ service: 'only' }] } } }),
  post('remove', '/api/v1/cf-tunnel/routes/remove', { hostname: 'APP.example.com', path: '/api' }),
  post('remove another path', '/api/v1/cf-tunnel/routes/remove', { hostname: 'app.example.com' }),
  post('remove nothing', '/api/v1/cf-tunnel/routes/remove', {}),
  post('dns', '/api/v1/cf-tunnel/dns', { hostname: 'App.example.com' }),
  post('dns is there', '/api/v1/cf-tunnel/dns', { hostname: 'app.example.com' }, { [records]: [cname] }),
  post('dns is not proxied', '/api/v1/cf-tunnel/dns', { hostname: 'app.example.com' }, { [records]: [{ ...cname, proxied: false }] }),
  post('dns points elsewhere', '/api/v1/cf-tunnel/dns', { hostname: 'app.example.com' }, { [records]: [{ ...cname, content: 'x' }, { ...cname, type: 'A' }] }),
  post('dns without a route', '/api/v1/cf-tunnel/dns', { hostname: 'deep.sub.example.com' }),
  post('dns outside the list', '/api/v1/cf-tunnel/dns', { hostname: 'x.example.com' }),
  post('dns removed', '/api/v1/cf-tunnel/dns/remove', { hostname: 'app.example.com' }, { [records]: [{ ...cname, type: 'TXT' }, cname] }),
  post('dns was not there', '/api/v1/cf-tunnel/dns/remove', { hostname: 'app.example.com' }),
  post('dns of something else', '/api/v1/cf-tunnel/dns/remove', { hostname: 'app.example.com' }, { [records]: [{ ...cname, content: 'x' }] }),
  post('dns without a zone', '/api/v1/cf-tunnel/dns/remove', { hostname: 'deep.sub.example.com' }, { [`GET /zones?name=example.com&account.id=${'a'.repeat(32)}`]: [] }),
  post('tunnel removed', '/api/v1/cf-tunnel/tunnels/remove', { tunnel: 't1', confirm: ' home ' }, { [config]: { config: { ingress: [{ service: 'x' }] } } }),
  post('tunnel with routes', '/api/v1/cf-tunnel/tunnels/remove', { tunnel: 't1', confirm: 'home' }),
  post('tunnel without its name', '/api/v1/cf-tunnel/tunnels/remove', { tunnel: 'home' }),
  post('tunnel in use', '/api/v1/cf-tunnel/tunnels/remove', { tunnel: 'home', confirm: 'home' }, { [config]: { config: {} }, [tunnels]: [{ id: 't1', name: 'home', status: 'healthy' }] }),
  post('tunnel not named', '/api/v1/cf-tunnel/tunnels/remove', { confirm: 'home' }),
  get('policies', '/api/v1/cf-access/policies'),
  get('identity providers', '/api/v1/cf-access/identity-providers'),
  get('policy', '/api/v1/cf-access/policies/p1'),
  get('policy with other rules', '/api/v1/cf-access/policies/p1', { [`GET ${account}/access/policies/p1`]: { id: 'p1', include: [{ group: { id: 'g' } }, { everyone: {} }], require: [{ geo: {} }, { login_method: { id: 'gone' } }], exclude: [{ email: { email: 'a@b.c' } }] } }),
  put('members as they are', '/api/v1/cf-access/policies/p1/members', { emails: ['ONE@example.com', ' one@example.com '], login_method_ids: ['idp1'], apply: true }),
  put('members planned', '/api/v1/cf-access/policies/p1/members', { emails: ['two@example.com'] }),
  put('members applied', '/api/v1/cf-access/policies/p1/members', { emails: ['two@example.com', 'one@example.com'], login_method_ids: ['idp2', 'idp1'], apply: true }),
  put('members over other rules', '/api/v1/cf-access/policies/p1/members', { emails: ['one@example.com'] }, { [`GET ${account}/access/policies/p1`]: { ...policyRules, exclude: [{ geo: { country_code: 'X' } }] } }),
  put('members replacing other rules', '/api/v1/cf-access/policies/p1/members', { emails: ['one@example.com'], login_method_ids: ['idp1'], replace_other_rules: true, apply: true }, { [`GET ${account}/access/policies/p1`]: { ...policyRules, exclude: [{ geo: { country_code: 'X' } }] } }),
  put('members of a deny policy', '/api/v1/cf-access/policies/p1/members', { emails: ['one@example.com'] }, { [`GET ${account}/access/policies/p1`]: { ...policyRules, decision: 'deny' } }),
  put('no members', '/api/v1/cf-access/policies/p1/members', { emails: [' '] }),
  put('members that are none', '/api/v1/cf-access/policies/p1/members', { emails: ['a b@c.d', 'x@y', 'ok@example.com'] }),
  put('members by an unknown way', '/api/v1/cf-access/policies/p1/members', { emails: ['a@example.com'], login_method_ids: ['idp9'] }),
  put('members without a list', '/api/v1/cf-access/policies/p1/members', { emails: 'a@example.com' }),
  put('too many members', '/api/v1/cf-access/policies/p1/members', { emails: Array.from({ length: 51 }, (_, i) => `u${i}@example.com`) }),
  { name: 'members without JSON', method: 'PUT', path: '/api/v1/cf-access/policies/p1/members', text: '' },
  post('application found', '/api/v1/cf-access/apps', { hostname: 'app.example.com', name: 'App', policy_id: 'p1', service: 'web' }),
  post('application made for a path', '/api/v1/cf-access/apps', { hostname: 'app.example.com', name: ' My App ', policy_id: ' p1 ', service: 'web', path: '/oauth/authorize' }),
  post('application with a deny policy', '/api/v1/cf-access/apps', { hostname: 'app.example.com', name: 'App', policy_id: 'p2', service: 'web', path: '/x' }),
  post('application without a policy', '/api/v1/cf-access/apps', { hostname: 'app.example.com', name: 'App', policy_id: 'p9', service: 'web', path: '/x' }),
  post('application with a bad path', '/api/v1/cf-access/apps', { hostname: 'app.example.com', name: 'App', policy_id: 'p1', service: 'web', path: '/a/../b' }),
  post('application with a bad name', '/api/v1/cf-access/apps', { hostname: 'app.example.com', name: '<b>', policy_id: 'p1', service: 'web' }),
  post('application without a team', '/api/v1/cf-access/apps', { hostname: 'app.example.com', name: 'App', policy_id: 'p1', service: 'web' }, { [`GET ${account}/access/organizations`]: {} }),
  post('application incomplete', '/api/v1/cf-access/apps', { hostname: 'app.example.com', name: 'App', service: 'web' }),
  post('application removed', '/api/v1/cf-access/apps/remove', { hostname: 'app.example.com', service: 'web' }),
  post('application removed alone', '/api/v1/cf-access/apps/remove', { hostname: 'app.example.com' }),
  post('application not there', '/api/v1/cf-access/apps/remove', { hostname: 'app.example.com', path: '/none' }),
  get('token header', '/api/v1/cf-access/apps/token-header?hostname=App.example.com'),
  get('token header of a path', '/api/v1/cf-access/apps/token-header?hostname=deep.sub.example.com'),
  get('token header outside the list', '/api/v1/cf-access/apps/token-header?hostname=X.example.com'),
  get('token header of nothing', '/api/v1/cf-access/apps/token-header'),
  get('token header of two', '/api/v1/cf-access/apps/token-header?hostname=app.example.com', { [apps]: [1, 2].map((id) => ({ id: `${id}`, domain: 'app.example.com', type: 'self_hosted' })) }),
  get('token header of none', '/api/v1/cf-access/apps/token-header?hostname=app.example.com', { [apps]: [] }),
  put('token header planned', '/api/v1/cf-access/apps/token-header', { hostname: 'app.example.com', header: 'X-New' }),
  put('token header set', '/api/v1/cf-access/apps/token-header', { hostname: 'app.example.com', header: 'X-New', apply: true }, { [`GET ${account}/access/apps/app1`]: { sequence: [appConfig, { ...appConfig, read_service_tokens_from_header: 'X-New' }] } }),
  put('token header not taken', '/api/v1/cf-access/apps/token-header', { hostname: 'app.example.com', header: null, apply: true }),
  put('token header as it is', '/api/v1/cf-access/apps/token-header', { hostname: 'app.example.com', header: 'X-Old', apply: true }),
  put('token header wrong', '/api/v1/cf-access/apps/token-header', { hostname: 'app.example.com', header: 'a b' }),
  put('token header missing', '/api/v1/cf-access/apps/token-header', { hostname: 'app.example.com' }),
];

const { Hono } = await import('hono');
const { buildCfTunnelRouter } = await import('../../src/cf-tunnel/router.js');
const { buildCfAccessRouter } = await import('../../src/cf-tunnel/access-router.js');
const { buildCfAccessPolicyRouter } = await import('../../src/cf-tunnel/access-policy-router.js');
const { buildCfAccessTokenHeaderRouter } = await import('../../src/cf-tunnel/access-token-header-router.js');
const { buildCfRemovalRouter } = await import('../../src/cf-tunnel/removal-router.js');
const app = new Hono();
for (const router of [buildCfTunnelRouter(), buildCfAccessRouter(), buildCfAccessPolicyRouter(), buildCfAccessTokenHeaderRouter(), buildCfRemovalRouter()]) app.route('/', router);

const isRaw = (value: unknown): value is Raw => typeof value === 'object' && value !== null && 'text' in value;
const isSequence = (value: unknown): value is { sequence: unknown[] } => typeof value === 'object' && value !== null && 'sequence' in value;
const out: unknown[] = [];
for (const item of cases) {
  const answers: Answers = { ...base, ...item.answers };
  const asked: Record<string, number> = {};
  const calls: unknown[] = [];
  globalThis.fetch = (async (url: string, init: { method: string; body?: string }) => {
    const key = `${init.method} ${url.replace('https://api.cloudflare.com/client/v4', '')}`;
    calls.push({ call: key, body: init.body === undefined ? null : JSON.parse(init.body) });
    if (!(key in answers)) throw new Error(`no answer for ${key} (${item.name})`);
    let answer = answers[key];
    if (isSequence(answer)) answer = answer.sequence[Math.min(asked[key] = (asked[key] ?? -1) + 1, answer.sequence.length - 1)];
    return isRaw(answer) ? new Response(answer.text, { status: answer.status }) : Response.json({ success: true, result: answer });
  }) as typeof fetch;
  const text = item.text ?? (item.body === undefined ? undefined : JSON.stringify(item.body));
  const response = await app.request(item.path, { method: item.method, headers: { 'content-type': 'application/json' }, body: text });
  const answer = await response.json();
  if (JSON.stringify(answer).includes('no answer for')) throw new Error(JSON.stringify(answer));
  out.push({ name: item.name, method: item.method, path: item.path, body: text ?? '', answers: item.answers ?? {}, status: response.status, answer, calls });
}
rmSync(folder, { recursive: true, force: true });
writeFileSync(resolve('native/tests/fixtures/cloudflare.json'), `${JSON.stringify({ base, cases: out }, null, 1)}\n`);
console.log(`${out.length} cases`);
