/**
 * Writes native/tests/fixtures/intrusion.json: what the Node version of the public entrance's guard, the daily defense watch and
 * the security reports make of made-up requests, settings, tunnels and records. native/tests/intrusion_test.cpp and
 * native/tests/security_defense_test.cpp give the same to the C++ version.
 *
 *   npx tsx scripts/native/make-intrusion-fixtures.ts
 */
import { mkdtempSync, readFileSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { createServer as createTcpServer, connect, type AddressInfo } from 'node:net';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

process.env.LOG_LEVEL = 'silent';
const target = resolve('native/tests/fixtures/intrusion.json');
const folder = mkdtempSync(join(tmpdir(), 'ex-intrusion-fixtures-'));

import { intrusionConfigSchema, type IntrusionConfig } from '../../src/intrusion/config.js';
import { IntrusionDetector, type AccessEvidence } from '../../src/intrusion/detection.js';
import { forwardedReason, safeRouteCategory, type AccessDecision } from '../../src/intrusion/decision.js';
import { compileForeignCountrySources } from '../../src/intrusion/foreign-country-sources.js';
import { decodeRequestPath } from '../../src/intrusion/foreign-country-exemption.js';
import { containTunnels } from '../../src/intrusion/containment.js';
import { verifyCoverage } from '../../src/intrusion/coverage.js';
import { planGatewayRoutes } from '../../src/intrusion/route-plan.js';
import { publicRuleHash, verifyExistingOrigins } from '../../src/intrusion/origin-adoption.js';
import { OriginApprovals } from '../../src/intrusion/origin-approvals.js';
import { validateOriginTargets } from '../../src/intrusion/origin-policy.js';
import { accessEvidenceWriter } from '../../src/intrusion/evidence-log.js';
import { UserAccessLog } from '../../src/intrusion/user-access-log.js';
import { userAccessWriter } from '../../src/intrusion/user-access-writer.js';
import { userAccessMetadata } from '../../src/intrusion/user-access-metadata.js';
import { incidentMessage, reportRequestDenial } from '../../src/intrusion/discord.js';
import { startIntrusionGateway } from '../../src/intrusion/gateway.js';
import { RequestFilter } from '../../src/intrusion/request-filter.js';
import { defenseConfigSchema } from '../../src/security-defense/config.js';
import { RequestPolicy } from '../../src/security-defense/request-policy.js';
import { DefenseStore } from '../../src/security-defense/store.js';
import { Baseline } from '../../src/security-defense/baseline.js';
import { dailyMessage } from '../../src/security-defense/report.js';
import { networkEvidence } from '../../src/security-defense/network-evidence.js';
import { jstDay, reportDay } from '../../src/security-defense/dates.js';
import { parseSshMessage } from '../../src/security-defense/native-observation.js';
import { reportInput } from '../../src/security-reports/schema.js';
import type { AssessedDestination } from '../../src/netwatch/types.js';

type Json = Record<string, unknown>;
const tunnelId = 'a4e50a50-1a8e-4ca0-a4bc-b394e95f1271';
const otherTunnel = 'b4e50a50-1a8e-4ca0-a4bc-b394e95f1272';
const route = { hostname: 'app.example.com', service: 'app', origin: 'http://127.0.0.1:8080' };
const base = { site: 'headquarters', requestsPerMinute: 10, authFailuresPerMinute: 2, routes: [route], tunnels: [{ id: tunnelId, hostnames: ['app.example.com'] }] };
const failure = (error: unknown): string => (error instanceof Error ? error.message : String(error));

// --- Settings ---
const hash = 'a'.repeat(64);
const adopted = { ...route, routeKey: 'r-app.intrusion.invalid', adoptExisting: { tunnelId, sourceHash: hash } };
const withRoute = (extra: Json): Json => ({ ...base, routes: [{ ...route, ...extra }] });
const sources = { source: 'https://example.com/ips', cidrs: ['160.79.104.0/21', '2001:db8::/32'], paths: ['/mcp'] };
const configs: Json[] = [
  base, { ...base, extra: 1 }, { ...base, site: 'a b' }, { ...base, site: 'ok\n' }, { ...base, allowedCountries: ['JP', 'US'] },
  { ...base, allowedCountries: [] }, { ...base, allowedCountries: ['XX'] }, { ...base, allowedCountries: ['jp'] }, { ...base, enforcement: 'request-filter' },
  { ...base, enforcement: 'off' }, { ...base, enforcement: null }, { ...base, requestsPerMinute: 9 }, { ...base, requestsPerMinute: 10.5 }, { ...base, authFailuresPerMinute: 1001 },
  { ...base, routes: [] }, { ...base, tunnels: [] }, { ...base, tunnels: [{ id: 'x', hostnames: ['app.example.com'] }] },
  { ...base, tunnels: [{ id: tunnelId, hostnames: ['app.example.com', 'more.example.com'] }] },
  { ...base, tunnels: [{ id: tunnelId, hostnames: ['app.example.com'] }, { id: tunnelId, hostnames: ['app.example.com'] }] },
  { ...base, routes: [route, route] }, { ...base, routes: [route, { ...route, path: '^/x', routeKey: 'r-x.intrusion.invalid' }] },
  withRoute({ path: '^/x' }), withRoute({ path: '' }), withRoute({ routeKey: 'app.example.com' }), withRoute({ hostname: 'App.example.com' }), withRoute({ hostname: '-a' }),
  withRoute({ hostname: 'a.'.repeat(126) + 'aa' }), withRoute({ service: 'App' }), withRoute({ forwardHost: 'internal:8080' }), withRoute({ forwardHost: 'a/b' }),
  withRoute({ origin: 'http://localhost:8080' }), withRoute({ origin: 'http://127.0.0.1' }), withRoute({ origin: 'HTTP://10.0.0.1:80/' }), withRoute({ origin: 'http://172.32.0.1:80' }),
  withRoute({ origin: 'http://100.64.0.1:80' }), withRoute({ origin: 'http://127.0.0.1:70000' }), withRoute({ origin: 'http://127.0.0.1:0' }), withRoute({ origin: 'http://8.8.8.8:80' }),
  withRoute({ origin: 'http://127.0.0.1:80/x' }), withRoute({ origin: 'https://abc.cloudfront.net' }), { ...base, routes: [{ ...adopted, origin: 'https://abc.cloudfront.net:443/' }] },
  { ...base, routes: [{ ...adopted, origin: 'https://cloudfront.net.evil.test' }] }, { ...base, routes: [adopted] }, { ...base, routes: [{ ...adopted, routeKey: undefined }] },
  { ...base, routes: [{ ...adopted, adoptExisting: { tunnelId: otherTunnel, sourceHash: hash } }] }, { ...base, routes: [{ ...adopted, adoptExisting: { tunnelId, sourceHash: 'A'.repeat(64) } }] },
  withRoute({ foreignCountryPaths: ['/v1'] }), withRoute({ foreignCountryRequiredHeaders: ['authorization'] }), withRoute({ foreignCountryPaths: ['/v1'], foreignCountryRequiredHeaders: ['authorization'] }),
  ...['/', '/v1/', '/v1//a', '/a/../b', '/a/.', '/%41', '/a*', 'a', '/a?b', '/a.b~c!$&\'()+,;=:@-'].map(path => withRoute({ foreignCountryPaths: [path], foreignCountryRequiredHeaders: ['x-key'] })),
  ...['Host', 'host', 'cf-ray', 'accept', 'accept-language', 'cookie', 'x-forwarded-for', 'content-type', 'x key', 'x-key'].map(name =>
    withRoute({ foreignCountryPaths: ['/v1'], foreignCountryRequiredHeaders: [name] })),
  withRoute({ foreignCountrySources: sources }), withRoute({ foreignCountrySources: { ...sources, source: 'nowhere' } }), withRoute({ foreignCountrySources: { ...sources, more: 1 } }),
  ...['160.0.0.0/15', '0.0.0.0/0', '160.79.104.1', '160.79.104.0/33', '2001:db8::/31', '2001:db8::1/128', '::1/129', 'x/20', '160.79.104.0/ 21'].map(cidr =>
    withRoute({ foreignCountrySources: { ...sources, cidrs: [cidr] } })),
];
const out: Json = {};
out.configs = configs.map(document => {
  const parsed = intrusionConfigSchema.safeParse(document);
  return { document, accepted: parsed.success, allowedCountries: parsed.success ? parsed.data.allowedCountries : null };
});
const policyBase = { services: [{ service: 'app', authPaths: ['/login'] }] };
out.defenseConfigs = ([
  {}, policyBase, { mode: 'enforce', dailyHourJst: 0, blockSeconds: 10 }, { mode: 'on' }, { dailyHourJst: 24 }, { blockSeconds: 9 }, { extra: 1 }, { watchPaths: [''] }, { watchPaths: ['a'] },
  { services: [{ service: 'app' }, { service: 'app' }] }, { services: [{ service: 'App' }] }, { services: [{ service: 'app', authPaths: ['login'] }] },
  { services: [{ service: 'app', authPaths: ['/a?b'] }] }, { services: [{ service: 'app', authPaths: ['/a#b'] }] }, { services: [{ service: 'app', notFoundPerMinute: 4 }] },
  { services: [{ service: 'app', extra: 1 }] },
] as Json[]).map(document => ({ document, accepted: defenseConfigSchema.safeParse(document).success }));

// --- Judging requests ---
const event = { at: 1000, service: 'app', hostname: 'app.example.com', clientIp: '203.0.113.1', country: 'JP', method: 'GET', path: '/' };
const steps: Json[] = [];
{
  const detector = new IntrusionDetector(intrusionConfigSchema.parse(base));
  const inspect = (extra: Partial<AccessEvidence>, own = false): void => {
    const access = { ...event, ...extra };
    steps.push({ inspect: access, own, reason: detector.inspect(access, own) });
  };
  const response = (extra: Partial<AccessEvidence>, status: number): void => {
    const access = { ...event, ...extra };
    steps.push({ response: access, status, reason: detector.response(access, status) });
  };
  for (const country of ['JP', 'US', 'XX', '', 'T1', 'jp', 'JPN']) inspect({ country, clientIp: '203.0.113.9' });
  for (const clientIp of ['', 'x', '1.2.3', '2001:db8::1', 'fe80::1%eth0', '1.2.3.4, 5.6.7.8']) inspect({ clientIp });
  for (const path of ['/../x', '/a/..', '/a..b', '/..a', '/a\\..\\b', '/%2e%2e/x', '/%252e%252e/x', '/%25252e%25252e/x', '/%', '/%ff', '/%00', '/.env', '/.ENV.local', '/.environment', '/x/.env/y',
    '/.git', '/.git/config', '/.gitignore', '/x.git', '/etc/passwd', '/x/etc/passwd/', '/etc/passwdx', '/ETC/PASSWD', '/proc/self/environ', '/%E3%81%82', '/\u00e9', '/a%20b']) {
    inspect({ path, clientIp: '203.0.113.8' }, true);
  }
  const foreign = { country: 'US', foreignCountryPaths: ['/v1/instructions'], clientIp: '203.0.113.7' };
  for (const path of ['/v1/instructions', '/v1/instructions/a', '/v1/instructionsX', '/v1%2Finstructions', '/v1/instructions/../x', '/v1/instructions/%']) {
    inspect({ ...foreign, path, foreignCountryHeaderPresent: true });
    inspect({ ...foreign, path, foreignCountryHeaderPresent: false });
  }
  inspect({ ...foreign, path: '/v1/instructions', foreignCountryHeaderPresent: true, country: 'T1' });
  inspect({ ...foreign, path: '/v1/instructions', foreignCountryHeaderPresent: true, country: 'XX' });
  inspect({ country: 'US', path: '/mcp', foreignSourcePaths: ['/mcp'], foreignSourceMatched: true });
  inspect({ country: 'US', path: '/mcp', foreignSourcePaths: ['/mcp'], foreignSourceMatched: false });
  for (let i = 0; i < 12; i++) inspect({ at: 2000 + i, clientIp: '198.51.100.1' });
  inspect({ at: 2000, clientIp: '198.51.100.1', service: 'other' });
  inspect({ at: 62001, clientIp: '198.51.100.1' });
  for (const status of [200, 401, 403, 401]) response({ at: 3000, clientIp: '198.51.100.2' }, status);
  response({ at: 63000, clientIp: '198.51.100.2' }, 401);
}
out.detection = steps;
out.categories = ['/', '', '/api', '/API/x', '/apix', '/graphql', '/a.css', '/a.css/b', '/a.js?x', '/a.json', '/a.woff', '/a.woff2', '/a.woff3', '/a.PNG', '/a.jpg.x', '/index.html'].map(path =>
  ({ path, category: safeRouteCategory({ ...event, path }) }));
out.forwarded = ['JP', 'US'].map(country => ({ country, reason: forwardedReason({ allowedCountries: ['JP'] }, { ...event, country }) }));
out.decoded = ['/a%20b', '/%2541', '/%25252541', '/%zz', '/%e3', '/%E3%81%82', '/a+b', '/%c3%a9'].map(path => ({ path, decoded: decodeRequestPath(path) }));
const matcher = compileForeignCountrySources({ ...sources, cidrs: ['160.79.104.0/21', '153.61.208.7/20', '2001:db8::/32'] });
out.sources = { cidrs: ['160.79.104.0/21', '153.61.208.7/20', '2001:db8::/32'],
  addresses: ['160.79.104.0', '160.79.111.255', '160.79.112.0', '153.61.208.0', '153.61.224.0', '2001:db8:1::5', '2001:db9::1', 'x', ''].map(address => ({ address, matched: matcher.matches(address) })) };

out.policies = (['observe', 'enforce'] as const).map(mode => {
  const document = { mode, blockSeconds: 30, services: [{ service: 'app', authPaths: ['/login'], requestsPerMinute: 10, authFailuresPerMinute: 2, notFoundPerMinute: 5 }] };
  const policy = new RequestPolicy(defenseConfigSchema.parse(document));
  const rows: Json[] = [];
  const inspect = (extra: Partial<AccessEvidence>): void => { const access = { ...event, ...extra }; rows.push({ inspect: access, decision: policy.inspect(access) }); };
  const response = (extra: Partial<AccessEvidence>, status: number): void => { const access = { ...event, ...extra }; rows.push({ response: access, status, decision: policy.response(access, status) }); };
  for (let i = 0; i < 12; i++) inspect({ at: 1000 + i });
  inspect({ at: 31000 }); inspect({ at: 31010 }); inspect({ at: 31011 }); inspect({ at: 61500 }); inspect({ service: 'other' }); inspect({ at: 500 });
  for (let i = 0; i < 6; i++) response({ at: 100000 + i, clientIp: '203.0.113.5' }, 404);
  inspect({ at: 100010, clientIp: '203.0.113.5' }); inspect({ at: 130005, clientIp: '203.0.113.5' });
  for (const status of [401, 403, 200, 401]) response({ at: 200000, clientIp: '203.0.113.6', path: '/login' }, status);
  response({ at: 200001, clientIp: '203.0.113.6', path: '/other' }, 401);
  return { document, rows };
});

// --- Tunnels and origins ---
type Tunnel = { ingress?: { hostname?: string; path?: string; service: string; originRequest?: unknown }[]; originRequest?: unknown };
const catchAll = { service: 'http_status:404' };
const access = { access: { required: true, audTag: ['aud'], teamName: 'team' } };
function control(tunnels: Record<string, Tunnel>, frozen = false): { api: { getConfiguration(id: string): Promise<never>; putConfiguration(id: string, config: never): Promise<never> }; writes: Json[] } {
  const now = structuredClone(tunnels);
  const writes: Json[] = [];
  return { writes, api: {
    getConfiguration: async id => { if (!now[id]) throw new Error('no such tunnel'); return structuredClone(now[id]) as never; },
    putConfiguration: async (id, config) => { writes.push({ id, config: structuredClone(config) }); if (!frozen) now[id] = config; return config; },
  } };
}
const twoTunnels = { ...base, routes: [route, { ...route, hostname: 'b.example.com', service: 'b', origin: 'http://127.0.0.1:8081' }],
  tunnels: [{ id: tunnelId, hostnames: ['app.example.com'] }, { id: otherTunnel, hostnames: ['b.example.com'] }] };
const contained: [string, Json, Record<string, Tunnel>, string[], boolean][] = [
  ['one tunnel', base, { [tunnelId]: { ingress: [{ hostname: 'App.example.com', service: 'http://localhost:8080', originRequest: access }, { hostname: 'x.example.com', service: 'http://localhost:1' }, catchAll], originRequest: { a: 1 } } }, ['app.example.com'], false],
  ['already closed', base, { [tunnelId]: { ingress: [{ hostname: 'app.example.com', service: 'http_status:503' }, catchAll] } }, ['app.example.com'], false],
  ['not allowed', base, { [tunnelId]: { ingress: [{ hostname: 'app.example.com', service: 'http://localhost:8080' }, catchAll] } }, [], false],
  ['nothing changes', base, { [tunnelId]: { ingress: [{ hostname: 'app.example.com', service: 'http://localhost:8080' }, catchAll] } }, ['app.example.com'], true],
  ['no catch-all', base, { [tunnelId]: { ingress: [{ hostname: 'app.example.com', service: 'http://localhost:8080' }] } }, ['app.example.com'], false],
  ['host missing', base, { [tunnelId]: { ingress: [catchAll] } }, ['app.example.com'], false],
  ['the second goes on', twoTunnels, { [otherTunnel]: { ingress: [{ hostname: 'b.example.com', service: 'http://localhost:8081' }, catchAll] } }, ['app.example.com', 'b.example.com'], false],
];
out.containment = await Promise.all(contained.map(async ([name, document, tunnels, allowed, frozen]) => {
  const { api, writes } = control(tunnels, frozen);
  const kept: Json[] = [];
  let error: string | null = null;
  try { await containTunnels(api, intrusionConfigSchema.parse(document), allowed, (id, before) => kept.push({ id, before: structuredClone(before) })); }
  catch (caught) { error = failure(caught); }
  return { name, document, tunnels, allowed, frozen, kept, writes, error };
}));

const gateway = { hostname: 'app.example.com', service: 'http://127.0.0.1:9000/', originRequest: {} };
const keyed = { ...base, routes: [{ ...route, routeKey: 'r-a.intrusion.invalid', path: '^/a' }, { ...route, routeKey: 'r-b.intrusion.invalid', path: '^/b' }] };
const keyedRules = ['a', 'b'].map(name => ({ hostname: 'app.example.com', path: `^/${name}`, service: 'http://127.0.0.1:9000', originRequest: { httpHostHeader: `r-${name}.intrusion.invalid` } }));
const covered: [string, Json, Tunnel][] = [
  ['all through the gateway', base, { ingress: [gateway, catchAll] }],
  ['not the gateway', base, { ingress: [{ ...gateway, service: 'http://127.0.0.1:8080' }, catchAll] }],
  ['another header', base, { ingress: [{ ...gateway, originRequest: { httpHostHeader: 'x' } }, catchAll] }],
  ['a general header', base, { ingress: [gateway, catchAll], originRequest: { httpHostHeader: 'x' } }],
  ['a path nobody configured', base, { ingress: [{ ...gateway, path: '^/a' }, catchAll] }],
  ['twice', base, { ingress: [gateway, gateway, catchAll] }],
  ['uncovered and an open end', base, { ingress: [gateway, { hostname: 'x.example.com', service: 'http://localhost:1' }, { service: 'http://localhost:2' }] }],
  ['another host closed', base, { ingress: [gateway, { hostname: 'x.example.com', service: 'http_status:503' }, { service: 'http_status:503' }] }],
  ['empty', base, {}],
  ['two keys', keyed, { ingress: [...keyedRules, catchAll] }],
  ['keys swapped', keyed, { ingress: [{ ...keyedRules[0]!, path: '^/b' }, { ...keyedRules[1]!, path: '^/a' }, catchAll] }],
  ['options that are none', base, { ingress: [{ ...gateway, originRequest: 'x' }, catchAll] }],
];
out.coverage = await Promise.all(covered.map(async ([name, document, tunnel]) => {
  const { api } = control({ [tunnelId]: tunnel });
  let result: unknown = null; let error: string | null = null;
  try { result = await verifyCoverage(api, intrusionConfigSchema.parse(document), 9000); } catch (caught) { error = failure(caught); }
  return { name, document, tunnel, result, error };
}));

const original: Tunnel = { ingress: [{ hostname: 'app.example.com', path: '^/allowed/', service: 'http://localhost:8080', originRequest: access }, catchAll], 'warp-routing': { enabled: false } } as Tunnel;
const adoption = (tunnel: Tunnel, extra: Json = {}): Json => ({ ...base, routes: [{ ...route, path: '^/allowed/', routeKey: 'r-app.intrusion.invalid',
  adoptExisting: { tunnelId, sourceHash: publicRuleHash(tunnel.ingress![0]! as never, tunnel as never) }, ...extra }] });
const variant = (rule: Json, general?: unknown): Tunnel => ({ ...original, ingress: [{ ...original.ingress![0]!, ...rule }, catchAll] as never, ...(general === undefined ? {} : { originRequest: general }) });
const ownPage = ['r-app.intrusion.invalid'];
const adoptions: [string, Json, Tunnel[], string[], boolean][] = [
  ['taken over, then again', adoption(original), [original, original], [], true],
  ['through the gateway afterwards', adoption(original), [original, planGatewayRoutes(original as never, intrusionConfigSchema.parse(adoption(original)), tunnelId, 9000) as Tunnel], ownPage, true],
  ['closed afterwards', adoption(original), [original, variant({ service: 'http_status:503' })], [], true],
  ['changed afterwards', adoption(original), [original, variant({ service: 'http://localhost:8081' })], [], true],
  ['only asked', adoption(original), [original], [], false],
  ['not the proven rule', adoption(variant({ path: '^/allowed/', service: 'http://localhost:1' })), [original], [], true],
  ['another port', adoption(original, { origin: 'http://127.0.0.1:8081' }), [original], [], true],
  ['no rule', adoption(original), [{ ingress: [catchAll] }], [], true],
  ['own page without Access', adoption(variant({ originRequest: {} })), [variant({ originRequest: {} })], ownPage, true],
  ['own page, Access from the general options', adoption(variant({ originRequest: {} }, access)), [variant({ originRequest: {} }, access)], ownPage, true],
  ['http2', adoption(variant({ originRequest: { http2Origin: true } })), [variant({ originRequest: { http2Origin: true } })], [], true],
  ['another server name', adoption(variant({ service: 'https://abc.cloudfront.net', originRequest: { originServerName: 'x', httpHostHeader: 'abc.cloudfront.net' } }), { origin: 'https://abc.cloudfront.net', forwardHost: 'abc.cloudfront.net' }),
    [variant({ service: 'https://abc.cloudfront.net', originRequest: { originServerName: 'x', httpHostHeader: 'abc.cloudfront.net' } })], [], true],
  ['cloudfront', adoption(variant({ service: 'https://abc.cloudfront.net', originRequest: { originServerName: 'abc.cloudfront.net', httpHostHeader: 'abc.cloudfront.net' } }), { origin: 'https://abc.cloudfront.net/', forwardHost: 'abc.cloudfront.net' }),
    [variant({ service: 'https://abc.cloudfront.net', originRequest: { originServerName: 'abc.cloudfront.net', httpHostHeader: 'abc.cloudfront.net' } })], [], true],
  ['a header the settings do not know', adoption(variant({ originRequest: { httpHostHeader: 'x' } })), [variant({ originRequest: { httpHostHeader: 'x' } })], [], true],
];
let files = 0;
out.adoptions = [];
for (const [name, document, tunnels, management, record] of adoptions) {
  const file = join(folder, `approvals-${files++}.json`);
  const results: Json[] = [];
  for (const tunnel of tunnels) {
    let error: string | null = null;
    try { await verifyExistingOrigins(control({ [tunnelId]: tunnel }).api, intrusionConfigSchema.parse(document), 9000, new OriginApprovals(file), new Set(management), record); }
    catch (caught) { error = failure(caught); }
    let stored: string | null = null;
    try { stored = readFileSync(file, 'utf8'); } catch { /* none was made */ }
    results.push({ tunnel, error, stored });
  }
  (out.adoptions as Json[]).push({ name, document, management, record, results });
}
const catalogOf = (services: Json[]): Json => ({ services: [{ code: 'excubitor', port: 17332, ports: [{ port: 17332, role: 'http' }, { port: 17335, role: 'mesh' }, { port: 9000, role: 'public-ingress' }] }, ...services] });
const app = { code: 'app', port: 8080 };
const own = (extra: Json): Json => ({ ...base, routes: [{ ...route, service: 'excubitor', origin: 'http://127.0.0.1:17332', routeKey: 'r-ex.intrusion.invalid', adoptExisting: { tunnelId, sourceHash: hash }, ...extra }] });
out.originTargets = ([
  [catalogOf([app]), base], [catalogOf([]), base], [catalogOf([{ code: 'app', port: 1, ports: [{ port: 8080 }] }]), base], [catalogOf([{ code: 'app', port: 1 }]), base],
  [catalogOf([app]), withRoute({ origin: 'http://127.0.0.1:9000' })], [catalogOf([app]), withRoute({ origin: 'http://10.0.0.1:17335' })], [catalogOf([app]), withRoute({ origin: 'http://127.0.0.1:17332' })],
  [catalogOf([]), own({})], [catalogOf([]), own({ service: 'app' })], [catalogOf([]), own({ origin: 'http://10.0.0.1:17332' })], [catalogOf([]), own({ service: 'app', origin: 'http://127.0.0.1:1' })],
] as [Json, Json][]).map(([catalog, document]) => {
  try { return { catalog, document, management: [...validateOriginTargets(catalog as never, intrusionConfigSchema.parse(document), 9000)], error: null }; }
  catch (error) { return { catalog, document, management: null, error: failure(error) }; }
});

// --- Records and messages ---
const full = { ...event, at: Date.UTC(2026, 0, 2, 23, 59, 59, 5), requestId: 'id-1', cfRay: '8a1b2c3d4e5f6a7b-NRT', path: '/api/secret/token', method: 'PROPPATCHPROPPATCHX' };
{
  const root = join(folder, 'logs');
  const write = accessEvidenceWriter(root);
  const decisions: [AccessEvidence, number, AccessDecision][] = [
    [full, 200, { source: 'upstream', action: 'allow', reason: 'none' }],
    [{ ...full, country: 'T1', cfRay: null }, 403, { source: 'gateway', action: 'deny', reason: 'foreign_country' }],
    [{ ...full, country: 'nowhere', at: full.at + 1000 }, 403, { source: 'gateway', action: 'deny', reason: 'unknown_country' }],
  ];
  for (const [entry, status, decision] of decisions) write(entry, status, decision);
  const visits = new UserAccessLog(userAccessWriter(root), () => {});
  const visitors = [
    { headers: { 'cf-ray': '8a1b2c3d4e5f6a7b-NRT', 'user-agent': 'Agent \u00e9"', 'accept-language': 'ja' }, at: 0 },
    { headers: { 'cf-ray': '8a1b2c3d4e5f6a7b-NRT', 'user-agent': 'Agent \u00e9"', 'accept-language': 'ja' }, at: 1799999 },
    { headers: { 'user-agent': 'Agent \u00e9"', 'accept-language': 'en' }, at: 2 },
    { headers: { 'cf-ray': 'x', 'user-agent': 'a\tb' + 'c'.repeat(1100) }, at: 3 },
    { headers: { 'user-agent': 'Agent \u00e9"', 'accept-language': 'ja' }, at: 3599999 },
  ];
  for (const { headers, at } of visitors) visits.record({ ...full, at: event.at + at }, userAccessMetadata(headers));
  const lines: Record<string, string> = {};
  for (const service of readdirSync(root)) for (const day of readdirSync(join(root, service))) lines[`${service}/${day}`] = readFileSync(join(root, service, day), 'utf8');
  out.records = { decisions: decisions.map(([entry, status, decision]) => ({ access: entry, status, decision })), visitors: visitors.map(({ headers, at }) => ({ headers, access: { ...full, at: event.at + at } })), lines };
}
{
  const incident = { id: 'i', site: 'hq', service: 'app', reason: 'foreign_country', at: full.at, containment: 'failed', notification: 'pending', notifiedContainment: null, persistenceFailed: true } as const;
  let sent = '';
  const real = globalThis.fetch;
  globalThis.fetch = (async (_url: unknown, init?: RequestInit) => { sent = (JSON.parse(String(init?.body)) as { content: string }).content; return new Response(null, { status: 204 }); }) as typeof fetch;
  await reportRequestDenial('https://discord.com/api/webhooks/1/token', 'hq', full, 'exploit_path');
  globalThis.fetch = real;
  out.messages = { incident, incidentText: [incidentMessage(incident), incidentMessage({ ...incident, persistenceFailed: false })], access: full, denialText: sent };
}

// --- The daily watch ---
const destination = (extra: Json): AssessedDestination => ({ remote: '203.0.113.5', scope: 'public', country: 'US', locality: 'foreign', domains: [], ports: [443], kinds: ['tcp'], firstSeenMs: 1, lastSeenMs: 2, packets: 5, owners: [],
  services: [], assessment: { level: 'suspicious', reasons: ['direct-ip'] }, ...extra }) as unknown as AssessedDestination;
const destinations = [
  destination({}), destination({ remote: 'not-an-address' }), destination({ assessment: { level: 'normal', reasons: [] } }),
  destination({ remote: '2001:DB8::1', country: null, ports: [9, 8, 8, 7, 6, 5, 4, 3, 2, 1], domains: ['b.example.com', 'a`<@>.example.com', 'b.example.com'], lastSeenMs: 9,
    owners: [{ pid: 20, name: 'x\ny', service: 'app' }, { pid: 3, name: null, service: null }], assessment: { level: 'suspicious', reasons: ['unusual-port', 'direct-ip', 'direct-ip'] } }),
  destination({ remote: '203.0.113.77', domains: Array.from({ length: 20 }, (_, i) => `name-${String(i).padStart(2, '0')}-${'x'.repeat(30)}.example.com`) }),
];
out.evidence = destinations.map(item => ({ destination: item, evidence: networkEvidence(item) }));
{
  const file = join(folder, 'defense.sqlite');
  const store = new DefenseStore(file);
  const at = Date.UTC(2026, 0, 2, 3);
  const calls: [string, ...unknown[]][] = [];
  const call = (name: 'count' | 'metric' | 'finding' | 'coverage' | 'network', ...args: unknown[]): void => { calls.push([name, ...args]); (store[name] as (...given: unknown[]) => void)(...args); };
  for (let i = 0; i < 3; i++) call('count', at, 'app', 'none', 'allow', 200);
  for (let i = 0; i < 2; i++) call('count', at + 1, 'app', 'foreign_country', 'deny', 403);
  call('count', at + 86400000, 'app', 'none', 'allow', 200);
  call('finding', at, 'ssh_failure', 'someone'); call('finding', at + 5, 'ssh_failure', 'someone'); call('finding', at + 6, 'network_direct-ip', '203.0.113.5'); call('finding', at + 7, 'network_direct-ip', '198.51.100.9');
  call('coverage', at, 'ssh', 'healthy'); call('coverage', at + 1, 'ssh', 'healthy'); call('coverage', at + 2, 'files', 'incomplete');
  call('metric', at, 'network_country_US', 5); call('metric', at, 'network_country_US', 6); call('metric', at, 'network_port_443', 11); call('metric', at, 'network_owner_node.exe', 3);
  call('metric', at, 'network_observed_packets', 11); call('metric', at, 'network_unattributed_packets', 2);
  let later = at + 10;
  for (const item of destinations) { const evidence = networkEvidence(item); if (evidence) { call('network', later, evidence); later += 1; } }
  call('network', later, networkEvidence(destinations[0]!)!);
  const day = jstDay(at);
  const data = store.data(day);
  const empty = store.data('2020-01-01');
  store.close();
  out.store = { calls, day, data, message: dailyMessage('hq', data), empty: dailyMessage('hq', empty) };
}
{
  const store = new DefenseStore(join(folder, 'baseline.sqlite'));
  const baseline = new Baseline(store);
  const first = [{ asset: 'b', localPath: '/b', hash: '1' }, { asset: 'a', localPath: '/a', hash: '2' }, { asset: 'windows_users', hash: '3' }];
  const second = [{ asset: 'a', localPath: '/a', hash: '9' }, { asset: 'c', localPath: '/c', hash: '4' }];
  const at = Date.UTC(2026, 0, 2, 3);
  baseline.observe(structuredClone(first), true, at);
  const review = baseline.review();
  const before = baseline.status();
  const refusals = [baseline.approve('x', 'note', at + 1), baseline.approve(review!.digest, 'note', at + 600001), baseline.approve(review!.digest, 'note', at - 1)];
  const approved = baseline.approve(review!.digest, 'note', at + 1);
  baseline.observe(structuredClone(second), false, at + 2);
  baseline.observe(structuredClone(second), true, at + 3);
  out.baseline = { first, second, at, review, before, refusals, approved, after: baseline.status(), stored: store.state('baseline'), approval: store.state('baseline_approval'), data: store.data(jstDay(at)) };
  store.close();
}
out.days = [0, Date.UTC(2026, 0, 1, 14, 59), Date.UTC(2026, 0, 1, 15), Date.UTC(2026, 0, 1, 23, 59), Date.UTC(2026, 0, 2, 0)].map(at => ({ at, day: jstDay(at), report: reportDay(at, 9) }));
out.ssh = ['Accepted publickey for user from 203.0.113.5 port 22 ssh2', 'Failed password for invalid user x from 2001:db8::1 port 5 ssh2', 'Failed keyboard-interactive/pam for y from 1.2.3.4 port 5', 'sshd: Accepted password for a b from 1.2.3.4 port 5',
  'Connection closed by 1.2.3.4', 'XAccepted password for a from 1.2.3.4 port 5', 'Failed none for a from 1.2.3.4 port 5'].map(message => ({ message, signal: parseSshMessage(message, 5) }));

// --- Security reports ---
const section = { status: 'reviewed', summary: 's', details: '' };
const report = { observedAt: '2026-01-02T03:04:05Z', author: 'a', scope: 'all', dependencies: section, communications: section, vulnerabilities: section, coverage: section };
out.reports = ([report, { ...report, observedAt: 'yesterday' }, { ...report, observedAt: '2026-01-02T03:04:05+09:00' }, { ...report, extra: 1 }, { ...report, author: '' }, { ...report, coverage: { ...section, status: 'fine' } },
  { ...report, coverage: { ...section, more: 1 } }, { ...report, scope: 'x'.repeat(4001) }, null, []] as unknown[]).map(body => ({ body, accepted: reportInput.safeParse(body).success }));

// --- The gateway: the bytes both sides see ---
const cf = 'CF-IPCountry: JP\r\nCF-Connecting-IP: 203.0.113.1\r\n';
type Exchange = { name: string; client: string; origin: string; route?: Json };
const ok = 'HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok';
const get = `GET /a?q=1 HTTP/1.1\r\nHost: app.example.com\r\n${cf}`;
const exchanges: Exchange[] = [
  { name: 'a plain request', client: `${get}Connection: close\r\n\r\n`, origin: ok },
  { name: 'headers are joined', client: `${get}Accept: a\r\nAccept: b\r\nCookie: x=1\r\nCookie: y=2\r\nUser-Agent: one\r\nUser-Agent: two\r\nX-Up: V\r\nConnection: close\r\n\r\n`, origin: ok },
  { name: 'cookies stay apart', client: `${get}Connection: close\r\n\r\n`, origin: 'HTTP/1.1 201 Whatever\r\nSet-Cookie: a=1\r\nSet-Cookie: b=2\r\nVary: a\r\nVary: b\r\nX-Up: V\r\nContent-Length: 0\r\nConnection: close\r\n\r\n' },
  { name: 'a body with a length', client: `POST /p HTTP/1.1\r\nHost: APP.example.com\r\n${cf}Content-Length: 5\r\nConnection: close\r\n\r\nhello`, origin: ok },
  { name: 'a body in chunks', client: `POST /p HTTP/1.1\r\nHost: app.example.com\r\n${cf}Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n5\r\nhello\r\n0\r\n\r\n`, origin: ok },
  { name: 'a POST without a body', client: `POST /p HTTP/1.1\r\nHost: app.example.com\r\n${cf}Connection: close\r\n\r\n`, origin: ok },
  { name: 'chunks back', client: `${get}Connection: close\r\n\r\n`, origin: 'HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n3\r\nabc\r\n2\r\nde\r\n0\r\n\r\n' },
  { name: 'a body that ends with the connection', client: `${get}Connection: close\r\n\r\n`, origin: 'HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\n\r\nuntil the end' },
  { name: 'a HEAD', client: `HEAD /a HTTP/1.1\r\nHost: app.example.com\r\n${cf}Connection: close\r\n\r\n`, origin: 'HTTP/1.1 200 OK\r\nContent-Length: 1234\r\nConnection: close\r\n\r\n' },
  { name: 'nothing changed', client: `${get}If-None-Match: "x"\r\nConnection: close\r\n\r\n`, origin: 'HTTP/1.1 304 Not Modified\r\nETag: "x"\r\nConnection: close\r\n\r\n' },
  { name: 'an early word first', client: `${get}Connection: close\r\n\r\n`, origin: `HTTP/1.1 103 Early Hints\r\nLink: </a>\r\n\r\n${ok}` },
  { name: 'refused by the origin', client: `${get}Connection: close\r\n\r\n`, origin: 'HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: Basic\r\nContent-Length: 0\r\nConnection: close\r\n\r\n' },
  { name: 'nothing from the origin', client: `${get}Connection: close\r\n\r\n`, origin: '' },
  { name: 'no such host', client: `GET / HTTP/1.1\r\nHost: other.example.com\r\n${cf}Connection: close\r\n\r\n`, origin: ok },
  { name: 'no host', client: `GET / HTTP/1.1\r\n${cf}Connection: close\r\n\r\n`, origin: ok },
  { name: 'two hosts', client: `${get}Host: app.example.com\r\nConnection: close\r\n\r\n`, origin: ok },
  { name: 'a whole address', client: `GET http://app.example.com/ HTTP/1.1\r\nHost: app.example.com\r\n${cf}Connection: close\r\n\r\n`, origin: ok },
  { name: 'two slashes', client: `GET //x HTTP/1.1\r\nHost: app.example.com\r\n${cf}Connection: close\r\n\r\n`, origin: ok },
  { name: 'a long address', client: `GET /${'a'.repeat(8192)} HTTP/1.1\r\nHost: app.example.com\r\n${cf}Connection: close\r\n\r\n`, origin: ok },
  { name: 'from abroad', client: `GET /a HTTP/1.1\r\nHost: app.example.com\r\nCF-IPCountry: US\r\nCF-Connecting-IP: 203.0.113.1\r\nConnection: close\r\n\r\n`, origin: ok },
  { name: 'two countries', client: `${get}CF-IPCountry: JP\r\nConnection: close\r\n\r\n`, origin: ok },
  { name: 'abroad with a key', client: `GET /v1/x HTTP/1.1\r\nHost: app.example.com\r\nCF-IPCountry: US\r\nCF-Connecting-IP: 203.0.113.1\r\nX-Key: k\r\nConnection: close\r\n\r\n`, origin: ok, route: { foreignCountryPaths: ['/v1'], foreignCountryRequiredHeaders: ['x-key'] } },
  { name: 'abroad with an empty key', client: `GET /v1/x HTTP/1.1\r\nHost: app.example.com\r\nCF-IPCountry: US\r\nCF-Connecting-IP: 203.0.113.1\r\nX-Key:  \r\nConnection: close\r\n\r\n`, origin: ok, route: { foreignCountryPaths: ['/v1'], foreignCountryRequiredHeaders: ['x-key'] } },
  { name: 'abroad from a known address', client: `GET /mcp HTTP/1.1\r\nHost: app.example.com\r\nCF-IPCountry: US\r\nCF-Connecting-IP: 160.79.104.9\r\nConnection: close\r\n\r\n`, origin: ok, route: { foreignCountrySources: sources } },
  { name: 'by the route\'s key', client: `GET /x/y HTTP/1.1\r\nHost: r-app.intrusion.invalid\r\n${cf}Connection: close\r\n\r\n`, origin: ok, route: { routeKey: 'r-app.intrusion.invalid', path: '^/x', forwardHost: 'inside.example:8080' } },
  { name: 'a WebSocket', client: `GET /ws HTTP/1.1\r\nHost: app.example.com\r\n${cf}Connection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Key: k\r\n\r\nfirst`,
    origin: 'HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Accept: s\r\nX-More: 1\r\n\r\nhello' },
  { name: 'a WebSocket that is refused', client: `GET /ws HTTP/1.1\r\nHost: app.example.com\r\n${cf}Connection: Upgrade\r\nUpgrade: websocket\r\n\r\n`, origin: 'HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n' },
  { name: 'another protocol', client: `GET /ws HTTP/1.1\r\nHost: app.example.com\r\n${cf}Connection: Upgrade\r\nUpgrade: h2c\r\n\r\n`, origin: ok },
  { name: 'not HTTP', client: 'hello there\r\n\r\n', origin: ok },
];
/** Plays one connection. The origin answers once it has the head and, when one is announced, five bytes of body. */
async function play(exchange: Exchange): Promise<Json> {
  let received = '';
  const origin = createTcpServer(socket => {
    let mine = '';
    socket.on('error', () => {});
    socket.on('data', data => {
      const answered = answerable(mine);
      mine += data.toString('latin1');
      received = mine;
      if (!answered && answerable(mine)) {
        socket.write(exchange.origin, 'latin1');
        setTimeout(() => socket.end(), 50);
      }
    });
  });
  await new Promise<void>(done => origin.listen(0, '127.0.0.1', done));
  const port = (origin.address() as AddressInfo).port;
  const document = { ...base, enforcement: 'request-filter', routes: [{ ...route, ...exchange.route, origin: `http://127.0.0.1:${port}` }] };
  const config: IntrusionConfig = intrusionConfigSchema.parse(document);
  const seen: Json[] = [];
  const filter = new RequestFilter(config, { evidence: (entry, status, decision) => { seen.push({ path: entry.path, clientIp: entry.clientIp, country: entry.country, status, decision }); }, notifyDenied: async () => {}, warn: () => {}, now: () => 1000 });
  const reserved = createTcpServer();
  await new Promise<void>(done => reserved.listen(0, '127.0.0.1', done));
  const own = (reserved.address() as AddressInfo).port;
  await new Promise(done => reserved.close(done));
  const entrance = await startIntrusionGateway(config, own, filter, () => 1000);
  const answer = await new Promise<string>(done => {
    let text = '';
    const socket = connect(own, '127.0.0.1');
    socket.on('data', data => { text += data.toString('latin1'); });
    socket.on('close', () => done(text));
    socket.on('error', () => {});
    socket.write(exchange.client, 'latin1');
  });
  await entrance.close();
  await filter.stop();
  await new Promise(done => origin.close(done));
  return { ...exchange, received, answer: answer.replace(/\r\nDate: [^\r]*/, ''), records: seen };
}
function answerable(text: string): boolean {
  const end = text.indexOf('\r\n\r\n');
  if (end < 0) return false;
  const head = text.slice(0, end).toLowerCase();
  if (head.includes('transfer-encoding: chunked')) return text.endsWith('0\r\n\r\n');
  return !head.includes('content-length: 5') || text.length >= end + 9;
}
out.gateway = [];
for (const exchange of exchanges) (out.gateway as Json[]).push(await play(exchange));

writeFileSync(target, JSON.stringify(out, null, 1) + '\n');
rmSync(folder, { recursive: true, force: true });
console.log(`${target}: ${Object.entries(out).map(([key, value]) => `${key} ${Array.isArray(value) ? value.length : 1}`).join(', ')}`);
process.exit(0);
