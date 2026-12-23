#!/usr/bin/env node
// Stage-5 parity: what excubitor-backend answers itself must be what the Node backend answers
// (spec/plan/native-migration.md, stage 5).
//
//   npm run build && node native/tests/parity/backend-parity.mjs [--native <excubitor-backend>] [--keep] [--only <name part>]
//
// It starts excubitor-backend on a made-up checkout in the temp directory (this repository's dist and
// node_modules, made-up service repositories, own data / config / home) and sends each request to both
// ports: the public one (C++) and the internal one of the Node child. Status, content type and the JSON
// body (key order included) must match; `mask` names the fields that differ by nature (ids, times).
// Cases with `alone` are routes the Node child no longer has next to the exe (EXCUBITOR_NATIVE_OWNS): they
// are compared with a second Node backend that still has them.
// Nothing of this machine's Excubitor is read or written.
import { spawn, execFileSync } from 'node:child_process';
import { createHash, createHmac, randomBytes } from 'node:crypto';
import { appendFileSync, cpSync, mkdirSync, mkdtempSync, readFileSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { createServer, request as httpRequest } from 'node:http';
import { createRequire } from 'node:module';
import { createServer as createTcpServer } from 'node:net';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { parseArgs } from 'node:util';

const here = dirname(fileURLToPath(import.meta.url));
const repo = resolve(here, '..', '..', '..');
const { values } = parseArgs({
  options: {
    native: { type: 'string', default: join(repo, 'build-native', process.platform === 'win32' ? 'Release/excubitor-backend.exe' : 'excubitor-backend') },
    keep: { type: 'boolean', default: false },
    only: { type: 'string', default: '' },
  },
});

const base = mkdtempSync(join(tmpdir(), 'ex-backend-parity-'));
const root = join(base, 'Excubitor');
const ars = base;
const home = join(base, 'home');
const freePort = () => new Promise((done, fail) => {
  const server = createTcpServer();
  server.once('error', fail);
  server.listen(0, '127.0.0.1', () => { const { port } = server.address(); server.close(() => done(port)); });
});
const git = (cwd, ...args) => execFileSync('git', ['-c', 'user.name=parity', '-c', 'user.email=parity@example.invalid', '-c', 'init.defaultBranch=main', '-c', 'commit.gpgsign=false', ...args], { cwd, stdio: ['ignore', 'pipe', 'pipe'], encoding: 'utf8' });

function serviceRepo(name, catalog, files = {}) {
  const dir = join(ars, name);
  mkdirSync(dir, { recursive: true });
  writeFileSync(join(dir, 'excubitor.catalog.yaml'), catalog);
  for (const [file, text] of Object.entries(files)) writeFileSync(join(dir, file), text);
  git(dir, 'init', '-q');
  git(dir, 'remote', 'add', 'origin', `https://github.com/LUDIARS/${name}.git`);
  git(dir, 'add', '-A');
  git(dir, 'commit', '-q', '-m', 'first');
  return dir;
}

/** One request, headers as given; the body as text. */
function call(port, { method = 'GET', path, headers = {}, body }) {
  return new Promise((done, fail) => {
    const req = httpRequest({ host: '127.0.0.1', port, method, path, headers: { host: `127.0.0.1:${port}`, ...headers } }, (res) => {
      let text = '';
      res.setEncoding('utf8');
      res.on('data', (chunk) => { text += chunk; });
      res.on('end', () => done({ status: res.statusCode, type: res.headers['content-type'] ?? null, headers: res.headers, body: text }));
    });
    req.setTimeout(30_000, () => req.destroy(new Error(`timeout ${method} ${path}`)));
    req.on('error', fail);
    if (body !== undefined) req.write(body);
    req.end();
  });
}

/** The first `ms` of an event stream, with `during` run once it is open. */
function listen(port, path, ms, during) {
  return new Promise((done, fail) => {
    const req = httpRequest({ host: '127.0.0.1', port, path }, (res) => {
      let text = '';
      res.setEncoding('utf8');
      res.on('data', (chunk) => { text += chunk; });
      res.on('error', () => {});
      setTimeout(during, 300);
      setTimeout(() => { req.destroy(); done({ status: res.statusCode, type: res.headers['content-type'], body: text }); }, ms);
    });
    req.on('error', fail);
    req.end();
  });
}

/** `extra`: keys only C++ answers. */
function firstDifference(a, b, mask, extra = [], path = '$') {
  if (mask.some((m) => (m instanceof RegExp ? m.test(path) : path === m || path.endsWith(`.${m}`)))) return null;
  if (typeof a !== typeof b || Array.isArray(a) !== Array.isArray(b) || (a === null) !== (b === null)) {
    return `${path}: C++ ${JSON.stringify(a)?.slice(0, 200)} / Node ${JSON.stringify(b)?.slice(0, 200)}`;
  }
  if (Array.isArray(a)) {
    if (a.length !== b.length) return `${path}: length C++ ${a.length} / Node ${b.length}`;
    for (let i = 0; i < a.length; i += 1) {
      const diff = firstDifference(a[i], b[i], mask, extra, `${path}[${i}]`);
      if (diff) return diff;
    }
    return null;
  }
  if (a !== null && typeof a === 'object') {
    const ka = Object.keys(a).filter((key) => !extra.includes(key));
    const kb = Object.keys(b);
    if (ka.join('\0') !== kb.join('\0')) return `${path}: keys C++ ${JSON.stringify(ka).slice(0, 400)} / Node ${JSON.stringify(kb).slice(0, 400)}`;
    for (const key of ka) {
      const diff = firstDifference(a[key], b[key], mask, extra, `${path}.${key}`);
      if (diff) return diff;
    }
    return null;
  }
  return Object.is(a, b) ? null : `${path}: C++ ${JSON.stringify(a)} / Node ${JSON.stringify(b)}`;
}

/** `token`: the secret-agent token of a service, "shared" for the common one, or a wrong one as it is. */
function bearer(token) {
  const dir = join(home, 'AppData', 'Excubitor');
  if (token === 'shared') return readFileSync(join(dir, 'secret-agent.token'), 'utf8');
  if (token.includes('.') || process.platform === 'win32') return token;
  const key = createHmac('sha256', readFileSync(join(dir, 'master.key'), 'utf8')).update('excubitor/secret-agent/service-token/v1').digest();
  return `exsa1.${token}.${createHmac('sha256', key).update(token).digest('base64url')}`;
}

/** What a registered peer adds to a request while the mesh runs on the shared token (`signed`: the peer's own token). */
function peerHeaders(item) {
  const [node, ts, nonce] = ['parity', String(Date.now()), randomBytes(16).toString('hex')];
  const text = [item.method ?? 'GET', item.path, ts, nonce, createHash('sha256').update(item.body ?? '').digest('hex')].join('\n');
  return {
    authorization: `Bearer ${readFileSync(join(home, 'AppData', 'Excubitor', 'mesh.token'), 'utf8')}`,
    'x-excubitor-node': node, 'x-excubitor-ts': ts, 'x-excubitor-nonce': nonce,
    'x-excubitor-signature': createHmac('sha256', item.signed).update(text).digest('hex'),
  };
}

/** call() for a case. `ownPage`: as a page of this very backend asks. */
async function ask(port, item) {
  if (item.wait) await new Promise((done) => setTimeout(done, item.wait));
  const headers = { ...item.headers, ...(item.signed ? peerHeaders(item) : {}) };
  if (item.token) headers.authorization = `Bearer ${bearer(item.token)}`;
  if (item.ownPage) Object.assign(headers, { origin: `http://127.0.0.1:${port}`, 'sec-fetch-site': 'same-origin' });
  return call(port, { ...item, headers });
}

const JSON_TYPE = { 'content-type': 'application/json' };

const post = (path, body, more = {}) => ({ path, method: 'POST', headers: JSON_TYPE, body: typeof body === 'string' ? body : JSON.stringify(body), ...more });
const put = (path, body, more = {}) => ({ ...post(path, body, more), method: 'PUT' });

const MESH_TIMES = ['generated_at', 'checked_at', 'last_ok_at', 'latency_ms'];

/** The health answer of the made-up peer "site". */
const siteHealth = {
  schema: 2, node: 'site-node', generated_at: 1767312010000, scan: { started_at: 1, completed_at: 1767312009000, duration_ms: 1, interval_ms: 60_000 },
  summary: { service: 'excubitor', services_total: 2, up: 1, down: 1, unknown: 0, open_errors: 0 }, host: { cpu_pct: 1.5, disks: [{ path: '/' }] },
  services: [['alpha', 'managed', 'up'], ['only-there', 'observed', 'down']].map(([code, kind, state]) => ({
    code, name: `${code} there`, project_code: null, repository: 'LUDIARS/Alpha', kind, covered: true, source: 'catalog', state: 'running', port: 1, git_branch: null, startup: null,
    health: { state, reason: 'http', detail: null, checked_at: 5, reported_version: '1.0' }, unknown_field: 1,
  })),
  links: [{ node: 'parity', status: 'up', latency_ms: 3, checked_at: 1, last_ok_at: 1, error: null }],
  node_info: {
    node: 'site-node', excubitor: { version: '1', git_branch: null, git_hash: null, started_at: 1 },
    platform: { os: 'linux', release: 'r', arch: 'x64', hostname: 'h', node_version: 'v' }, listener: { enabled: true, listening: [], error: null },
    peers: { registered: 1, enabled: 1 }, services: { catalog_total: 2, covered: 2, managed: 1 }, update_source: 'mesh',
  },
  operations: [],
};

/** name, request, mask. Requests run in order, first to C++ and then to Node. */
const cases = [
  { name: 'system', path: '/api/v1/system' },
  { name: 'topology', path: '/api/v1/topology' },
  { name: 'services', path: '/api/v1/services', extra: ['ops'], mask: ['uptime_ratio', 'current_down_ms', 'downtime_ms'] },
  { name: 'service', path: '/api/v1/services/alpha', extra: ['ops'], mask: ['uptime_ratio'] },
  { name: 'service missing', path: '/api/v1/services/nope' },
  { name: 'service liveness', path: '/api/v1/services/alpha/liveness?window_min=30', mask: ['downtime.uptime_ratio', 'uptime_ratio', 'current_down_ms', 'downtime_ms'] },
  { name: 'service liveness missing', path: '/api/v1/services/nope/liveness' },
  { name: 'function metrics', path: '/api/v1/services/alpha/function-metrics?limit=5&kind=a%20b&secret=x' },
  { name: 'function metrics: refused', path: '/api/v1/services/beta/function-metrics', mask: ['message'] },
  { name: 'function metrics: no port', path: '/api/v1/services/alpha-worker/function-metrics' },
  { name: 'function metrics missing', path: '/api/v1/services/nope/function-metrics' },
  { name: 'ports', path: '/api/v1/ports' },
  { name: 'process snapshot', path: '/api/v1/processes/snapshot' },
  // 段5c: there is no supervisor here, so every operation ends as "unavailable".
  { name: 'local-control status', path: '/api/v1/local-control/status' },
  { name: 'auto-fix runs', path: '/api/v1/auto-fix/runs' },
  { name: 'excubitor control: start', ...post('/api/v1/excubitor/control', { action: 'start' }) },
  { name: 'excubitor control: restart', ...post('/api/v1/excubitor/control', { action: 'restart' }) },
  { name: 'excubitor control: wrong action', ...post('/api/v1/excubitor/control', { action: 'boot' }) },
  { name: 'excubitor control: not JSON', ...post('/api/v1/excubitor/control', '{') },
  { name: 'control', ...post('/api/v1/services/alpha/control', { action: 'restart' }) },
  { name: 'control: no such service', ...post('/api/v1/services/nope/control', { action: 'start' }) },
  { name: 'control: wrong type', ...post('/api/v1/services/alpha/control', { action: 5 }) },
  { name: 'control: a list', ...post('/api/v1/services/alpha/control', []) },
  { name: 'control: disabled', ...post('/api/v1/services/gamma-off/control', { action: 'start' }) },
  { name: 'control: stop a disabled one', ...post('/api/v1/services/gamma-off/control', { action: 'stop' }) },
  { name: 'control: no content type', method: 'POST', path: '/api/v1/services/alpha/control', body: '{"action":"start"}' },
  { name: 'emergency', ...post('/api/v1/services/alpha/emergency', { action: 'kill-port', port: 4000 }) },
  { name: 'emergency: prompt', ...post('/api/v1/services/alpha/emergency', { action: 'claude-port-fix', prompt: 'x' }) },
  { name: 'emergency: port out of range', ...post('/api/v1/services/alpha/emergency', { action: 'kill-port', port: 70000 }) },
  { name: 'emergency: wrong fields', ...post('/api/v1/services/alpha/emergency', { action: 'kill', prompt: 'y'.repeat(4001), port: 1.5 }) },
  { name: 'emergency: wrong types', ...post('/api/v1/services/alpha/emergency', { action: null, prompt: [], port: '1' }) },
  { name: 'emergency: disabled', ...post('/api/v1/services/gamma-off/emergency', { action: 'kill-port' }) },
  { name: 'android status', path: '/api/v1/services/gamma-phone/android-status' },
  { name: 'android status: another runtime', path: '/api/v1/services/alpha/android-status' },
  { name: 'plan before', path: '/api/v1/launch/plan' },
  { name: 'profile', ...put('/api/v1/launch/profile', { selection: ['beta', 'gamma', 'nope'], auto_launch: false }), mask: ['updatedAt'] },
  { name: 'profile: wrong', ...put('/api/v1/launch/profile', { selection: ['a', 1, null], auto_launch: 'yes' }) },
  { name: 'profile: missing', ...put('/api/v1/launch/profile', {}) },
  { name: 'corpus-pref', ...put('/api/v1/services/alpha/corpus-pref', { uses_corpus: true }) },
  { name: 'corpus-pref: back', ...put('/api/v1/services/beta/corpus-pref', { uses_corpus: null }) },
  { name: 'corpus-pref: wrong', ...put('/api/v1/services/alpha/corpus-pref', { uses_corpus: 1 }) },
  { name: 'corpus-pref: missing', ...put('/api/v1/services/nope/corpus-pref', { uses_corpus: true }) },
  { name: 'autostart-pref', ...put('/api/v1/services/alpha-worker/autostart-pref', { autostart: false }) },
  { name: 'autostart-pref: wrong', ...put('/api/v1/services/alpha/autostart-pref', {}) },
  { name: 'plan', path: '/api/v1/launch/plan', mask: ['updated_at'] },
  { name: 'plan: tiers', path: '/api/v1/launch/plan?tier=saas,%20infra,x', mask: ['updated_at'] },
  { name: 'plan: unknown tier', path: '/api/v1/launch/plan?tier=x', mask: ['updated_at'] },
  { name: 'preflight: saved', ...post('/api/v1/launch/preflight', {}) },
  { name: 'preflight', ...post('/api/v1/launch/preflight', { codes: ['alpha', 'gamma', 'gamma-off', 'gamma-phone'] }) },
  { name: 'preflight: wrong', ...post('/api/v1/launch/preflight', { codes: 'alpha' }) },
  { name: 'start', ...post('/api/v1/launch/start', { codes: ['gamma', 'gamma-off', 'beta'] }) },
  { name: 'stop', ...post('/api/v1/launch/stop', { codes: ['gamma', 'beta'] }) },
  { name: 'projects', path: '/api/v1/projects', mask: ['uptime_ratio', 'current_down_ms', 'downtime_ms'] },
  { name: 'catalog-info: wrong', ...put('/api/v1/services/beta/catalog-info', { project_code: ' ', subdomain: 5, frontend_url: 'x'.repeat(301) }) },
  { name: 'catalog-info: bad label', ...put('/api/v1/services/beta/catalog-info', { subdomain: 'a/b' }) },
  { name: 'catalog-info: bad URL', ...put('/api/v1/services/beta/catalog-info', { frontend_url: 'ftp://x' }) },
  { name: 'catalog-info', ...put('/api/v1/services/beta/catalog-info', { project_code: 'Be2', subdomain: 'Beta-Web.', frontend_url: 'Example.com/a/#x' }) },
  { name: 'service after catalog-info', path: '/api/v1/services/beta', extra: ['ops'], mask: ['uptime_ratio', 'current_down_ms', 'downtime_ms', 'updated_at'] },
  { name: 'catalog-info: cleared', ...put('/api/v1/services/beta/catalog-info', { subdomain: null, frontend_url: '' }) },
  { name: 'catalog-info: missing', ...put('/api/v1/services/nope/catalog-info', {}) },
  { name: 'updates', path: '/api/v1/updates', alone: true },
  { name: 'discovery', path: '/api/v1/discovery', alone: true },
  { name: 'update state', path: '/api/v1/services/alpha/update', alone: true },
  { name: 'update state: no origin', path: '/api/v1/services/beta/update', alone: true },
  { name: 'update state: missing', path: '/api/v1/services/nope/update', alone: true },
  { name: 'commits', path: '/api/v1/services/alpha/commits?limit=2', alone: true, mask: ['relative'] },
  { name: 'commits: odd limit', path: '/api/v1/services/alpha/commits?limit=x', alone: true, mask: ['relative'] },
  { name: 'commits: missing', path: '/api/v1/services/nope/commits', alone: true },
  { name: 'branches', path: '/api/v1/services/alpha/branches', alone: true },
  { name: 'branches: no checkout', path: '/api/v1/services/gamma-off/branches', alone: true },
  { name: 'update: itself', ...post('/api/v1/services/excubitor/update', {}), alone: true },
  { name: 'update: wrong', ...post('/api/v1/services/alpha/update', { install: 'no' }), alone: true },
  { name: 'update: dirty', ...post('/api/v1/services/gamma/update', {}), alone: true },
  { name: 'update: no origin', ...post('/api/v1/services/beta/update', { install: false }), alone: true },
  { name: 'update: up to date', ...post('/api/v1/services/alpha/update', { install: false }), alone: true },
  { name: 'daily', path: '/api/v1/daily-update' },
  { name: 'daily: wrong', ...put('/api/v1/daily-update', { enabled: 1, time: '25:00', timezone: '', more: 1 }) },
  { name: 'daily: nothing', ...put('/api/v1/daily-update', '') },
  { name: 'daily: saved', ...put('/api/v1/daily-update', { timezone: 'Asia/Tokyo', time: '05:30', enabled: false }) },
  { name: 'daily: after', path: '/api/v1/daily-update' },
  { name: 'daily: recover nothing', ...post('/api/v1/daily-update/runs/none/recover', {}) },
  { name: 'logs of one', path: '/api/v1/services/alpha/logs/recent', alone: true, mask: ['id', 'ts'] },
  { name: 'logs of one: limit', path: '/api/v1/services/alpha/logs/recent?limit=1', alone: true, mask: ['id', 'ts'] },
  { name: 'logs of one: missing', path: '/api/v1/services/nope/logs/recent', alone: true },
  { name: 'logs of all', path: '/api/v1/logs/recent?codes=alpha&limit=x', alone: true, mask: ['id', 'ts'] },
  { name: 'llm logs', path: '/api/v1/logs/llm', alone: true },
  { name: 'llm logs: codes', path: '/api/v1/logs/llm?codes=beta', alone: true },
  { name: 'past logs', path: '/api/v1/logs/query?from=2026-01-01&to=2026-01-04', alone: true },
  { name: 'past logs: filtered', path: '/api/v1/logs/query?from=2026-01-01T00:00:00Z&to=2026-01-04T09:00:00%2B09:00&codes=alpha,%20nope&contains=LINE&level=warn&limit=3', alone: true },
  { name: 'past logs: text of percent and quote', path: "/api/v1/logs/query?from=0&to=1767400000000&contains=%25'", alone: true },
  { name: 'past logs: wrong', path: `/api/v1/logs/query?level=loud&limit=6000.5&contains=${'x'.repeat(1001)}`, alone: true },
  { name: 'past logs: not a number', path: '/api/v1/logs/query?from=1&to=&limit=many', alone: true },
  { name: 'past logs: times', path: '/api/v1/logs/query?from=2026-01-05&to=2026-01-04', alone: true },
  { name: 'error tasks', path: '/api/v1/error-tasks' },
  { name: 'error task: change', ...post('/api/v1/error-tasks/parity-1', { state: 'ack', note: 'seen' }), method: 'PATCH' },
  { name: 'error tasks: acknowledged', path: '/api/v1/error-tasks?state=ack' },
  { name: 'error tasks: none', path: '/api/v1/error-tasks?state=odd' },
  { name: 'error rules', path: '/api/v1/error-rules' },
  { name: 'error rule: new', ...post('/api/v1/error-rules', { name: 'zz parity', pattern: 'x+', service_codes: ['alpha'] }), mask: ['id'] },
  { name: 'memory', path: '/api/v1/memory/summary' },
  { name: 'memory of one', path: '/api/v1/memory/series?key=alpha&source=process&window_min=30' },
  { name: 'memory of one: every source', path: '/api/v1/memory/series?key=alpha' },
  { name: 'memory of WSL', path: '/api/v1/memory/series?kind=wsl&key=Ubuntu&window_min=99999' },
  { name: 'memory of one: another instance', path: '/api/v1/memory/series?key=alpha&instance_id=other&window_min=0' },
  { name: 'memory: no key', path: '/api/v1/memory/series' },
  // 段5f: config.enc and the Vault. The second Node backend has files of its own, so both sides start empty.
  { name: 'config', path: '/api/v1/config', alone: true, mask: ['storePath'] },
  { name: 'config: domain root wrong', ...put('/api/v1/config/domain-root', { domain_root: '' }), alone: true },
  { name: 'config: domain root refused', ...put('/api/v1/config/domain-root', { domain_root: 'https://a.test/x' }), alone: true },
  { name: 'config: domain root', ...put('/api/v1/config/domain-root', { domain_root: ' Parity.Test ' }), alone: true, mask: ['storePath'] },
  { name: 'config: notifications', path: '/api/v1/config/notifications', alone: true, mask: ['storePath'] },
  { name: 'config: discord wrong', ...put('/api/v1/config/notifications/discord', { enabled: 'yes', webhook_url: null, downtime_threshold_sec: 59.5, notify_recovery: 0 }), alone: true },
  { name: 'config: discord low', ...put('/api/v1/config/notifications/discord', { enabled: false, downtime_threshold_sec: 59 }), alone: true },
  { name: 'config: discord high', ...put('/api/v1/config/notifications/discord', { enabled: false, downtime_threshold_sec: 86401 }), alone: true },
  { name: 'config: discord without a webhook', ...put('/api/v1/config/notifications/discord', { enabled: true }), alone: true },
  { name: 'config: discord of another host', ...put('/api/v1/config/notifications/discord', { enabled: true, webhook_url: 'https://example.test/api/webhooks/1/x' }), alone: true },
  { name: 'config: discord off', ...put('/api/v1/config/notifications/discord', { enabled: false, webhook_url: ' https://discord.com/api/webhooks/1/parity ', peer_alerts: true }), alone: true, mask: ['storePath'] },
  { name: 'config: discord test while off', ...post('/api/v1/config/notifications/discord/test', {}), alone: true },
  { name: 'config: discord cleared', ...put('/api/v1/config/notifications/discord', { enabled: false, clear_webhook: true }), alone: true, mask: ['storePath'] },
  { name: 'config: package audit', ...put('/api/v1/config/notifications/package-audit/discord', { enabled: false, webhook_url: 'https://ptb.discord.com/api/webhooks/2/parity' }), alone: true, mask: ['storePath'] },
  { name: 'config: package audit wrong', ...put('/api/v1/config/notifications/package-audit/discord', {}), alone: true },
  { name: 'config: package audit test while off', ...post('/api/v1/config/notifications/package-audit/discord/test', {}), alone: true },
  { name: 'config: ergo watch', ...put('/api/v1/config/notifications/ergo-watch/discord', { enabled: true, webhook_url: 'https://discord.com/api/webhooks/3/parity', private_webhook_url: 'https://discord.com/api/webhooks/4/parity' }), alone: true, mask: ['storePath'] },
  { name: 'config: ergo watch without a webhook', ...put('/api/v1/config/notifications/ergo-watch/discord', { enabled: true, clear_webhook: true }), alone: true },
  { name: 'config: notifications after', path: '/api/v1/config/notifications', alone: true, mask: ['storePath'] },
  { name: 'config: cf-tunnel', ...put('/api/v1/config/cf-tunnel', { allowed_hostnames: ['A.test', ' a.test', '*.b.test', ''] }), alone: true, mask: ['storePath'] },
  { name: 'config: cf-tunnel refused', ...put('/api/v1/config/cf-tunnel', { allowed_hostnames: ['a.test/x'] }), alone: true },
  { name: 'config: cf-tunnel wrong', ...put('/api/v1/config/cf-tunnel', { allowed_hostnames: ['a', 1, null] }), alone: true },
  { name: 'config: cf-tunnel after', path: '/api/v1/config/cf-tunnel', alone: true, mask: ['storePath'] },
  { name: 'config: runtime', ...put('/api/v1/config/services/alpha/runtime-config', { config: { z: 1, clients: [{ id: 'x', v: 1 }, { id: 'y' }], A: null } }), alone: true },
  { name: 'config: runtime wrong', ...put('/api/v1/config/services/alpha/runtime-config', { config: [] }), alone: true },
  { name: 'config: runtime missing body', ...put('/api/v1/config/services/alpha/runtime-config', '{'), alone: true },
  { name: 'config: runtime of a wrong code', ...put('/api/v1/config/services/Alpha/runtime-config', { config: {} }), alone: true },
  { name: 'config: runtime status', path: '/api/v1/config/services/alpha/runtime-config', alone: true },
  { name: 'config: runtime status of a wrong code', path: '/api/v1/config/services/9/runtime-config', alone: true },
  { name: 'config: runtime status of none', path: '/api/v1/config/services/none/runtime-config', alone: true },
  ...[
    { key: 'clients', match: { id: 'x' }, set: { v: 2 } }, { key: 'clients', match: { v: null }, remove: true }, { key: 'clients', match: { id: 'none' }, remove: true },
    { key: 'clients', match: {} }, { key: 'clients', match: { id: 'x' } }, { key: 'clients', match: { id: 'x' }, set: {}, remove: false }, { key: 'z', match: { id: 'x' }, remove: true },
    { key: '', match: { id: {} }, set: [], remove: 1, odd: 1, more: 2 }, [], null,
  ].map((body, i) => ({ name: `config: runtime elements ${i}`, ...post('/api/v1/config/services/alpha/runtime-config/elements', body), method: 'PATCH', alone: true })),
  { name: 'config: runtime elements of none', ...post('/api/v1/config/services/none/runtime-config/elements', { key: 'a', match: { b: 1 }, remove: true }), method: 'PATCH', alone: true },
  { name: 'vault', path: '/api/v1/vault', alone: true },
  { name: 'vault: project', ...put('/api/v1/vault/projects/p%201', { name: ' One ' }), alone: true },
  { name: 'vault: project wrong', ...put('/api/v1/vault/projects/p1', { name: ' ' }), alone: true },
  { name: 'vault: entry', ...put('/api/v1/vault/entries/B_KEY', { value: '値 1' }), alone: true },
  { name: 'vault: entry again', ...put('/api/v1/vault/entries/a_key', { value: '' }), alone: true },
  { name: 'vault: entry of a project', ...put('/api/v1/vault/entries/B_KEY?project=p%201', { value: 'own' }), alone: true },
  { name: 'vault: entry of no project', ...put('/api/v1/vault/entries/B_KEY?project=none', { value: 'own' }), alone: true },
  { name: 'vault: entry with a wrong name', ...put('/api/v1/vault/entries/B-KEY', { value: 'x' }), alone: true },
  { name: 'vault: entry wrong', ...put('/api/v1/vault/entries/B_KEY', { value: 'x', visibility: 'shared' }), alone: true },
  { name: 'vault: entry too large', ...put('/api/v1/vault/entries/B_KEY', { value: 'あ'.repeat(21_846) }), alone: true },
  { name: 'vault: shared', ...put('/api/v1/vault/shared/REGION', { value: 'tokyo' }), alone: true },
  { name: 'vault: shared over a secret', ...put('/api/v1/vault/shared/B_KEY', { value: 'x' }), alone: true },
  { name: 'vault: secret over a shared', ...put('/api/v1/vault/entries/REGION', { value: 'x' }), alone: true },
  { name: 'vault: shared list', path: '/api/v1/vault/shared', alone: true, mask: ['updated_at'] },
  { name: 'vault: shared one', path: '/api/v1/vault/shared/REGION', alone: true, mask: ['updated_at'] },
  { name: 'vault: shared one is a secret', path: '/api/v1/vault/shared/B_KEY', alone: true },
  { name: 'vault: shared one with a wrong name', path: '/api/v1/vault/shared/B-KEY', alone: true },
  { name: 'vault: class from elsewhere', ...put('/api/v1/vault/entries/a_key/visibility', { visibility: 'shared' }), alone: true },
  { name: 'vault: class', ...put('/api/v1/vault/entries/a_key/visibility', { visibility: 'shared' }), ownPage: true, alone: true },
  { name: 'vault: class wrong', ...put('/api/v1/vault/entries/a_key/visibility', { visibility: 'open' }), ownPage: true, alone: true },
  { name: 'vault: class of none', ...put('/api/v1/vault/entries/none/visibility', { visibility: 'secret' }), ownPage: true, alone: true },
  { name: 'vault: bindings', ...put('/api/v1/vault/bindings/alpha', { names: ['NOT_SET', 'B_KEY', 'a_key', 'B_KEY'] }), alone: true },
  { name: 'vault: bindings of a number', ...put('/api/v1/vault/bindings/42', { names: ['REGION'] }), alone: true },
  { name: 'vault: bindings of a wrong service', ...put('/api/v1/vault/bindings/.x', { names: [] }), alone: true },
  { name: 'vault: bindings wrong', ...put('/api/v1/vault/bindings/alpha', { names: 'B_KEY' }), alone: true },
  { name: 'vault: overrides', ...put('/api/v1/vault/overrides/beta', { names: ['REGION'] }), alone: true },
  { name: 'vault: source unknown', ...put('/api/v1/vault/source', { peer_id: 'nobody' }), alone: true },
  { name: 'vault: source wrong', ...put('/api/v1/vault/source', { peer_id: '' }), alone: true },
  { name: 'vault: source none', ...put('/api/v1/vault/source', { peer_id: null }), alone: true },
  { name: 'vault: after', path: '/api/v1/vault', alone: true, mask: ['updated_at'] },
  { name: 'secret-agent: no token', ...post('/api/v1/secrets/resolve', { service: 'alpha' }), alone: true },
  { name: 'secret-agent: wrong token', ...post('/api/v1/secrets/resolve', { service: 'alpha' }), token: 'exsa1.alpha.AAAA', alone: true },
  { name: 'secret-agent: wrong body', ...post('/api/v1/secrets/resolve', { service: '', keys: [1] }), token: 'alpha', alone: true },
  { name: 'secret-agent: no body', ...post('/api/v1/secrets/resolve', 'x'), token: 'alpha', alone: true },
  { name: 'secret-agent: a value is missing', ...post('/api/v1/secrets/resolve', { service: 'alpha' }), token: 'alpha', alone: true },
  { name: 'secret-agent: bindings', ...put('/api/v1/vault/bindings/alpha', { names: ['B_KEY', 'a_key'] }), alone: true },
  { name: 'secret-agent: values', ...post('/api/v1/secrets/resolve', { service: 'alpha' }), token: 'alpha', alone: true },
  { name: 'secret-agent: some values', ...post('/api/v1/secrets/resolve', { service: 'alpha', keys: ['a_key'] }), token: 'shared', alone: true },
  { name: 'secret-agent: not bound', ...post('/api/v1/secrets/resolve', { service: 'alpha', keys: ['REGION'] }), token: 'alpha', alone: true },
  { name: 'secret-agent: another service', ...post('/api/v1/secrets/resolve', { service: 'beta' }), token: 'alpha', alone: true },
  { name: 'secret-agent: no binding', ...post('/api/v1/secrets/resolve', { service: 'beta' }), token: 'shared', alone: true },
  // What C++ wrote, read by the Node child.
  { name: 'the Node child reads config.enc', path: '/api/v1/config' },
  { name: 'the Node child reads the notifications', path: '/api/v1/config/notifications' },
  { name: 'the Node child reads the runtime config', path: '/api/v1/config/services/alpha/runtime-config' },
  { name: 'the Node child reads the Vault', path: '/api/v1/vault' },
  { name: 'the Node child opens the values', ...post('/api/v1/secrets/resolve', { service: 'alpha' }), token: 'alpha' },
  { name: 'the Node child opens the shared values', path: '/api/v1/vault/shared' },
  { name: 'vault: deleted', path: '/api/v1/vault/entries/B_KEY', method: 'DELETE', headers: JSON_TYPE, alone: true },
  { name: 'vault: deleted again', path: '/api/v1/vault/entries/B_KEY', method: 'DELETE', headers: JSON_TYPE, alone: true },
  { name: 'vault: deleted without a type', path: '/api/v1/vault/entries/B_KEY', method: 'DELETE', alone: true },
  { name: 'vault: shared deleted', path: '/api/v1/vault/shared/REGION', method: 'DELETE', headers: JSON_TYPE, alone: true },
  { name: 'vault: shared deleted with a wrong name', path: '/api/v1/vault/shared/B-KEY', method: 'DELETE', headers: JSON_TYPE, alone: true },
  // 段5g: the other nodes. The web server above plays one, "site".
  { name: 'mesh: peers', path: '/api/v1/peers', mask: ['last_ok_at', 'updated_at'], alone: true },
  { name: 'mesh: test', ...post('/api/v1/peers/site/test', {}), mask: ['latency_ms'], alone: true },
  { name: 'mesh: test of a silent peer', ...post('/api/v1/peers/silent/test', {}), mask: ['error'], alone: true },
  { name: 'mesh: test of an old peer', ...post('/api/v1/peers/old/test', {}), mask: ['latency_ms'], alone: true },
  { name: 'mesh: test of none', ...post('/api/v1/peers/none/test', {}), alone: true },
  { name: 'mesh: new peer wrong', ...post('/api/v1/peers', { name: '', base_url: 'x', token: 5, enabled: 'yes' }), alone: true },
  { name: 'mesh: new peer', ...post('/api/v1/peers', { name: 'zz new', base_url: 'http://127.0.0.1:1//', token: 'abcdefgh', cf_access_id: 'i', cf_access_secret: 'secret-1' }), mask: ['id', 'created_at', 'updated_at'], alone: true },
  { name: 'mesh: peer changed', ...post('/api/v1/peers/old', { name: 'old one', enabled: false, cf_access_secret: '' }), method: 'PATCH', mask: ['updated_at'], alone: true },
  { name: 'mesh: peer changed wrong', ...post('/api/v1/peers/old', { name: '' }), method: 'PATCH', alone: true },
  { name: 'mesh: peer changed of none', ...post('/api/v1/peers/none', {}), method: 'PATCH', alone: true },
  { name: 'mesh: peer deleted of none', path: '/api/v1/peers/none', method: 'DELETE', headers: JSON_TYPE, alone: true },
  { name: 'mesh: self', path: '/api/v1/federation/self', mask: ['listener', 'mesh_base_urls'], alone: true },
  { name: 'mesh: covered', ...put('/api/v1/federation/coverage/alpha', { covered: false }), alone: true },
  { name: 'mesh: covered wrong', ...put('/api/v1/federation/coverage/alpha', { covered: 1 }), alone: true },
  { name: 'mesh: covered of none', ...put('/api/v1/federation/coverage/nope', { covered: true }), alone: true },
  { name: 'mesh: coverage', path: '/api/v1/federation/coverage', alone: true, mask: ['scan', 'health', 'state', 'checked_at'] },
  { name: 'mesh: default again', ...put('/api/v1/federation/coverage/alpha', { covered: null }), alone: true },
  { name: 'mesh: view', path: '/api/v1/federation/mesh', mask: [...MESH_TIMES, 'started_at', 'listener', 'error', 'scan_completed_at', 'health', 'state', 'summary', 'peers', 'covered_down', 'issues'], alone: true },
  { name: 'mesh: older view', path: '/api/v1/federation/services', mask: ['checked_at', 'error'], alone: true },
  { name: 'mesh: node for a peer', path: '/api/v1/federation/node', signed: 'parity-peer-token', alone: true },
  { name: 'mesh: node, wrong signature', path: '/api/v1/federation/node', signed: 'wrong', alone: true },
  { name: 'mesh: node, unsigned', path: '/api/v1/federation/node', alone: true },
  { name: 'mesh: node, unknown way in', path: '/api/v1/federation/node', signed: 'parity-peer-token', headers: { 'x-excubitor-auth': 'odd' }, alone: true },
  { name: 'mesh: node, workload without a policy', path: '/api/v1/federation/node', signed: 'parity-peer-token', headers: { 'x-excubitor-auth': 'cr-v1' }, alone: true },
  { name: 'mesh: values by the shared token', ...post('/api/v1/federation/vault/env', { service: 'alpha' }), signed: 'parity-peer-token', alone: true },
  { name: 'mesh: operation by the shared token', ...post('/api/v1/federation/operations', {}), signed: 'parity-peer-token', alone: true },
  // Requests to do something: what is refused at once, and what the peer says. Doing it is operations-parity.mjs.
  { name: 'operations', path: '/api/v1/operations', alone: true },
  { name: 'operation', path: '/api/v1/operations/op-1', alone: true },
  { name: 'operation of none', path: '/api/v1/operations/none', alone: true },
  ...[
    '{', [], {}, { target: null, action: 'x' }, { target: { kind: 'service' }, action: 5 }, { target: { kind: 'odd' }, action: 'restart' }, { target: { kind: 'service', code: '' }, action: 'restart' },
    { target: { kind: 'excubitor' }, action: 'start' }, { target: { kind: 'service', code: 'nope' }, action: 'update' }, { target: { kind: 'service', code: 'gamma-off' }, action: 'restart' },
    { target: { kind: 'service', code: 'excubitor' }, action: 'deploy' }, { target: { kind: 'service', code: 'gamma' }, action: 'update' }, { target: { kind: 'service', code: 'gamma-phone' }, action: 'deploy' },
    { target: { kind: 'service', code: 'revisor' }, action: 'revisor-build' }, { target: { kind: 'service', code: 'alpha' }, action: 'bootstrap' },
    { target: { kind: 'service', code: 'alpha' }, action: 'restart', bootstrap: { repository: 'LUDIARS/Alpha' } }, { target: { kind: 'service', code: 'alpha' }, action: 'bootstrap', bootstrap: { repository: 'evil/Alpha', start: 1, more: 1 } },
    { target: { kind: 'service', code: 'alpha' }, action: 'data-import', data: { artifact: 'a' } }, { target: { kind: 'service', code: 'alpha' }, action: 'data-export', data: { artifact: '../a', sha256: 'x' } },
    { target: { kind: 'service', code: 'alpha' }, action: 'data-export', data: 'a' }, { target: { kind: 'service', code: 'colab-site-runner' }, action: 'restart' },
    { target: { kind: 'service', code: 'alpha' }, action: 'concordia-federation-site', federation_site: { hq_url: ' https://a ', site_id: 'A', token: ' ' } },
  ].map((body, i) => ({ name: `operation refused ${i}`, ...post('/api/v1/operations', body), alone: true })),
  { name: 'peer operation: no such peer', ...post('/api/v1/peers/none/operations', {}), alone: true },
  { name: 'peer operation: wrong', ...post('/api/v1/peers/site/operations', {}), alone: true },
  { name: 'peer operation: only monitoring', ...post('/api/v1/peers/site/operations', { target: { kind: 'service', code: 'alpha' }, action: 'restart' }), alone: true },
  { name: 'peer operation: read', path: '/api/v1/peers/site/operations/a%20b', alone: true },
  { name: 'peer operation: read of none', path: '/api/v1/peers/none/operations/a', alone: true },
  { name: 'build: unknown action', ...post('/api/v1/revisor-builds/a/send', {}), alone: true },
  { name: 'build: wrong id', ...post('/api/v1/revisor-builds/.a/dispatch', {}), alone: true },
  { name: 'build: no exchange', ...post('/api/v1/revisor-builds/a/dispatch', {}), alone: true },
  { name: 'build: through a proxy', ...post('/api/v1/revisor-builds/a/dispatch', {}), headers: { ...JSON_TYPE, 'x-forwarded-for': '10.0.0.1' }, alone: true },
  { name: 'mesh: bundle by the shared token', path: '/api/v1/federation/git/bundle?repo=LUDIARS/Alpha', signed: 'parity-peer-token', alone: true },
  { name: 'mesh: operation read by the shared token', path: '/api/v1/federation/operations/op-1', signed: 'parity-peer-token', alone: true },
  { name: 'mesh: reauthorize by the shared token', ...post('/api/v1/federation/operations/reauthorize', {}), signed: 'parity-peer-token', alone: true },
  // The second Node backend has no health round of its own: only what comes from the catalog and the peer is compared.
  { name: 'mesh: health for a peer', path: '/api/v1/federation/health', signed: 'parity-peer-token', alone: true, wait: 10_500, contract: true,
    mask: [...MESH_TIMES, 'scan', 'health', 'started_at', 'listener', 'error', 'links', 'alerts', 'peers'] },
  { name: 'overview', path: '/api/v1/overview', alone: true, mask: ['generated_at', 'state', 'observed', 'checked_at', 'version', 'versions', 'stale', 'connected'] },
  { name: 'guard: foreign host', path: '/api/v1/system', headers: { host: 'evil.example' } },
  { name: 'guard: foreign origin', path: '/api/v1/system', headers: { origin: 'https://evil.example' } },
  { name: 'guard: cross-site', path: '/api/v1/system', headers: { 'sec-fetch-site': 'cross-site' } },
];

const web = createServer((req, res) => {
  if (req.url.endsWith('/api/v1/federation/health')) {
    res.setHeader('content-type', 'application/json');
    res.end(JSON.stringify(req.url.startsWith('/old') ? { ...siteHealth, schema: 1 } : siteHealth));
    return;
  }
  if (req.url === '/bad') { res.statusCode = 503; res.end('no'); return; }
  res.setHeader('content-type', 'application/json');
  res.end(JSON.stringify({ ok: true, service: 'alpha', version: '1.2.3' }));
});

let child = null;
let alone = null;
let alonePort = 0;
let aloneOutput = '';
let output = '';
let failed = 0;
try {
  await new Promise((done) => web.listen(0, '127.0.0.1', done));
  const webPort = web.address().port;
  const closedPort = await freePort();
  mkdirSync(root, { recursive: true });
  mkdirSync(home, { recursive: true });
  for (const name of ['dist', 'node_modules']) symlinkSync(join(repo, name), join(root, name), 'junction');
  for (const name of ['package.json', 'package-lock.json']) cpSync(join(repo, name), join(root, name));
  writeFileSync(join(root, 'excubitor.config.yaml'), [
    'project_versions:', '  excubitor:', '    major: 1', '    minor: 4',
    'monitor:', '  health_interval_sec: 60', '  inventory_interval_sec: 300', '',
  ].join('\n'));
  writeFileSync(join(root, '.gitignore'), 'dist\nnode_modules\ndata\nlogs\n');
  git(root, 'init', '-q');
  git(root, 'remote', 'add', 'origin', 'https://github.com/LUDIARS/Excubitor.git');
  git(root, 'add', '-A');
  git(root, 'commit', '-q', '-m', 'first');
  serviceRepo('Alpha', `services:
  - code: alpha
    name: Alpha
    tier: saas
    project_code: Al
    runtime: node
    repo: LUDIARS/Alpha
    cwd: \${ARS_ROOT}/Alpha
    command: node server.js
    port: ${webPort}
    autostart: false
    health:
      type: http
      url: http://127.0.0.1:${webPort}/health
  - code: alpha-worker
    name: Alpha worker
    tier: personal
    project_code: Al
    component: worker
    runtime: node
    cwd: \${ARS_ROOT}/Alpha
    command: node worker.js
    autostart: false
    monitored: false
`, { 'package.json': JSON.stringify({ name: 'alpha', version: '0.3.1' }) });
  serviceRepo('Beta', `services:
  - code: beta
    name: Beta
    tier: personal
    project_code: Be
    runtime: node
    cwd: \${ARS_ROOT}/Beta
    command: node server.js
    port: ${closedPort}
    autostart: false
    restart_policy: on-failure
    health:
      type: tcp
      port: ${closedPort}
`, { 'package.json': JSON.stringify({ name: 'beta', version: '2.0.0' }) });

  // A backend whose origin has the same commits, and one with an uncommitted change.
  const alphaDir = join(ars, 'Alpha');
  const alphaOrigin = join(base, '.origins', 'Alpha.git');
  git(base, 'clone', '-q', '--bare', alphaDir, alphaOrigin);
  git(alphaDir, 'config', `url.${alphaOrigin}.insteadOf`, 'https://github.com/LUDIARS/Alpha.git');
  git(alphaDir, 'fetch', '-q', 'origin');
  git(alphaDir, 'branch', 'feature/x');
  const betaDir = join(ars, 'Beta');
  git(betaDir, 'config', `url.${join(base, '.origins', 'none.git')}.insteadOf`, 'https://github.com/LUDIARS/Beta.git');
  const gammaDir = serviceRepo('Gamma', `services:
  - code: gamma
    name: Gamma
    runtime: node
    cwd: \${ARS_ROOT}/Gamma
    command: node server.js
    port: ${closedPort}
    depends_on: [alpha]
    required_env: [PARITY_ONLY]
    autostart: true
    uses_corpus: true
  - code: gamma-off
    name: Gamma off
    runtime: node
    cwd: \${ARS_ROOT}/Gone
    command: node server.js
    disabled: true
  - code: gamma-phone
    name: Gamma phone
    runtime: android
    android:
      serial: parity
      package: example.invalid
`);
  writeFileSync(join(gammaDir, 'left.txt'), 'x');
  for (const [name, files] of [['delta', { 'package.json': JSON.stringify({ scripts: { dev: 'vite' } }) }], ['Epsilon', { 'docker-compose.yml': 'services: {}\n' }]]) {
    const dir = join(ars, name);
    mkdirSync(dir);
    for (const [file, text] of Object.entries(files)) writeFileSync(join(dir, file), text);
    git(dir, 'init', '-q');
  }
  git(join(ars, 'delta'), 'remote', 'add', 'origin', 'https://github.com/LUDIARS/delta.git');

  // Three days of logs, the middle one packed, and what the services wrote before Excubitor started.
  const dayLine = (day, second, level, msg, channel = 'app') =>
    `${JSON.stringify({ ts: Date.parse(`2026-01-0${day}T00:00:0${second}Z`), level, service: 'alpha', channel, msg, pid: 7, ctx: { day } })}\n`;
  const logs = join(base, 'logs');
  for (const code of ['alpha', 'beta']) mkdirSync(join(logs, code), { recursive: true });
  for (const day of [1, 2, 3]) {
    writeFileSync(join(logs, 'alpha', `2026-01-0${day}.jsonl`), dayLine(day, 1, 'info', `line ${day} ひとつ`) + 'broken {\n'
      + dayLine(day, 2, 'warn', `Line ${day} 100%'`) + dayLine(day, 3, 'info', `asked ${day}`, 'llm'));
  }
  writeFileSync(join(logs, 'beta', '2026-01-03.jsonl'), dayLine(3, 4, 'error', 'beta line', 'llm'));
  {
    const { DuckDBInstance } = await import(createRequire(join(repo, 'package.json')).resolve('@duckdb/node-api'));
    const connection = await (await DuckDBInstance.create(':memory:')).connect();
    const packed = join(logs, 'alpha', '2026-01-02').replaceAll('\\', '/');
    await connection.run(`COPY (SELECT * FROM read_json_auto('${packed}.jsonl', format='newline_delimited', ignore_errors=true)) TO '${packed}.parquet' (FORMAT PARQUET)`);
    connection.closeSync();
  }
  const processLogs = join(root, 'data', 'process-logs');
  mkdirSync(processLogs, { recursive: true });
  writeFileSync(join(processLogs, 'alpha.out.log'), 'started\r\n[warn] slow\nhalf a li');
  const today = () => join(logs, 'alpha', `${new Date().toISOString().slice(0, 10)}.jsonl`);

  const port = await freePort();
  const env = {};
  for (const [key, value] of Object.entries(process.env)) {
    if (!/^(EXCUBITOR_|EX_|INFISICAL|VAULT|LUDIARS|CLOUDFLARE|DISCORD|AWS_|ARS_|DOMAIN_)/.test(key)) env[key] = value;
  }
  Object.assign(env, {
    HOME: home, USERPROFILE: home, XDG_CONFIG_HOME: join(home, '.config'), APPDATA: join(home, 'AppData'), LOCALAPPDATA: join(home, 'LocalAppData'),
    EXCUBITOR_PORT: String(port), EXCUBITOR_ARS_ROOT: ars, EXCUBITOR_CONFIG_PATH: join(home, 'config.enc'),
    EXCUBITOR_STARTUP_NPM_CHECK: '0', EXCUBITOR_INSTANCE_TOKEN: 'parity-token',
  });
  // The mesh as before Cernere: peers may look, nothing more.
  mkdirSync(join(home, 'AppData', 'Excubitor'), { recursive: true });
  writeFileSync(join(home, 'AppData', 'Excubitor', 'mesh-legacy-monitor.json'),
    JSON.stringify({ version: 1, mode: 'legacy-monitor', enabled_at: '2026-01-01T00:00:00.000Z', reason: 'parity' }));
  child = spawn(resolve(values.native), ['--safe', '--node=' + process.execPath], { cwd: root, env, stdio: ['ignore', 'pipe', 'pipe'] });
  child.stdout.on('data', (chunk) => { output += chunk; });
  child.stderr.on('data', (chunk) => { output += chunk; });
  let exited = null;
  child.on('exit', (code) => { exited = code; });

  const deadline = Date.now() + 90_000;
  let nodePort = 0;
  for (;;) {
    if (exited !== null) throw new Error(`excubitor-backend exited ${exited}`);
    if (Date.now() > deadline) throw new Error('excubitor-backend did not become ready');
    nodePort ||= Number(/"node_port":(\d+)/.exec(output)?.[1] ?? 0);
    const answer = await call(port, { path: '/health' }).catch(() => null);
    // Ready, one health and one inventory round done, and the process list and results handed to Node.
    if (nodePort && answer?.status === 200 && JSON.parse(answer.body).monitor_checked_at) {
      const rows = await call(port, { path: '/api/v1/services/beta' });
      const ports = await call(port, { path: '/api/v1/ports' });
      if (JSON.parse(rows.body).git_hash && JSON.parse(rows.body).disk_version && JSON.parse(ports.body).listeners.length > 0) break;
    }
    await new Promise((done) => setTimeout(done, 300));
  }

  if (cases.some((item) => item.alone && (!values.only || item.name.includes(values.only)))) {
    alonePort = await freePort();
    // Its own copy: each reader keeps its place in the folder.
    const aloneLogs = join(base, 'alone-process-logs');
    mkdirSync(aloneLogs);
    writeFileSync(join(aloneLogs, 'alpha.out.log'), 'started\r\n[warn] slow\nhalf a li');
    alone = spawn(process.execPath, [join(root, 'dist', 'server.js'), '--safe'], {
      cwd: root, stdio: ['ignore', 'pipe', 'pipe'],
      env: { ...env, EXCUBITOR_CONFIG_PATH: join(base, 'alone-config', 'config.enc'), EXCUBITOR_PROCESS_LOG_DIR: aloneLogs, EXCUBITOR_LISTEN_PORT: String(alonePort), EXCUBITOR_NATIVE_OWNS: 'retention,catalog-watch,monitor', EXCUBITOR_NATIVE_TOKEN: 'parity' },
    });
    alone.stdout.on('data', (chunk) => { aloneOutput += chunk; });
    alone.stderr.on('data', (chunk) => { aloneOutput += chunk; });
    for (;;) {
      if (Date.now() > deadline) throw new Error(`the second Node backend did not become ready\n${aloneOutput.slice(-3000)}`);
      const lists = await Promise.all([port, alonePort].map((p) => call(p, { path: '/api/v1/updates' }).catch(() => null)));
      if (lists.every((list) => list?.status === 200 && !JSON.parse(list.body).updates.some((item) => item.note === 'refreshing'))) break;
      await new Promise((done) => setTimeout(done, 300));
    }
  }

  // Both port reports read the machine at their own time: let them settle.
  await call(nodePort, { path: '/api/v1/ports' });
  await new Promise((done) => setTimeout(done, 1500));
  {
    const Database = createRequire(join(repo, 'package.json'))('better-sqlite3');
    const db = new Database(join(root, 'data', 'excubitor.sqlite'));
    db.prepare(`INSERT INTO error_tasks (id, service_instance_id, severity, summary, log_excerpt, first_seen_at, last_seen_at)
      SELECT 'parity-1', si.id, 'error', 'sum', 'text', 1, 2 FROM service_instances si JOIN services s ON s.id = si.service_id WHERE s.code = 'alpha'`).run();
    db.prepare("INSERT INTO error_tasks (id, severity, summary, first_seen_at, last_seen_at) VALUES ('parity-2', 'warn', 'other', 1, 1)").run();
    const peer = db.prepare('INSERT INTO remote_peers (id, name, base_url, token, created_at) VALUES (?, ?, ?, ?, 7)');
    peer.run('site', 'site', `http://127.0.0.1:${webPort}`, 'parity-peer-token');
    peer.run('silent', 'silent', `http://127.0.0.1:${closedPort}`, 'other-token');
    peer.run('old', 'old', `http://127.0.0.1:${webPort}/old`, 'old-token');
    db.prepare(`INSERT INTO federation_operations (id, requested_by, target_kind, target_code, action, source, status, steps, created_at)
      VALUES ('op-1', 'site', 'service', 'alpha', 'restart', 'origin', 'failed', '[{"step":"restart","ok":false,"detail":"x"}]', 5)`).run();
    // An hour and a half of samples: more points than a sparkline has.
    const add = db.prepare(`INSERT INTO memory_samples (target_kind, target_key, service_instance_id, source, sampled_at, rss_bytes, heap_used_bytes, cpu_pct, pid, detail)
      VALUES (@kind, @key, @instance, @source, @at, @rss, @heap, @cpu, @pid, @detail)`);
    const instance = db.prepare("SELECT si.id FROM service_instances si JOIN services s ON s.id = si.service_id WHERE s.code = 'alpha'").pluck().get();
    const start = Date.now() - 100 * 60_000;
    db.transaction(() => {
      for (let i = 0; i < 100; i += 1) {
        const at = start + i * 60_000;
        const row = { at, heap: null, cpu: null, pid: null, detail: null, instance: null };
        add.run({ ...row, kind: 'service', key: 'alpha', instance, source: 'process', rss: 1e8 + i * 1_234_567, cpu: i / 7, pid: 5, detail: '{"procCount":2}' });
        if (i % 9 === 0) add.run({ ...row, kind: 'service', key: 'alpha', instance, source: 'metrics', rss: null, heap: 5e7 + i });
        add.run({ ...row, kind: 'wsl', key: 'Ubuntu', source: 'wsl', rss: 2e9 + (i % 5) * 1e8, cpu: i % 3 ? 3.3 : null, detail: 'broken' });
      }
      add.run({ at: start, kind: 'service', key: 'gone', instance: null, source: 'docker', rss: 5, heap: null, cpu: null, pid: null, detail: null });
    })();
    db.close();
  }
  if (alone) {
    // One line of today's JSONL file, seen live by both and kept for the cases below.
    await call(alonePort, { path: '/api/v1/logs/llm' });
    await call(alonePort, { path: '/api/v1/logs/llm?codes=beta' });
    for (const [name, path] of [['live logs of one', '/api/v1/services/alpha/logs'], ['live logs of some', '/api/v1/logs?codes=beta,alpha']]) {
      const line = `${JSON.stringify({ ts: 1767312010250, level: 'info', service: 'alpha', channel: 'stderr', msg: `${name} 生` })}\n`;
      const [native, node] = await Promise.all([listen(port, path, 3000, () => appendFileSync(today(), line)), listen(alonePort, path, 3000, () => {})]);
      const same = native.status === node.status && native.type === node.type && native.body === node.body && native.body.includes('生');
      if (!same) failed += 1;
      console.log(`${same ? 'ok' : 'NG'}  ${name}  [${native.status}]${same ? '' : `\n      C++ ${JSON.stringify(native)}\n      Node ${JSON.stringify(node)}`}`);
    }
  }
  const { NodeHealthPayloadSchema } = await import(pathToFileURL(join(repo, 'dist', 'federation', 'health-types.js')).href);
  for (const item of cases) {
    if (values.only && !item.name.includes(values.only)) continue;
    const [native, node] = [await ask(port, item), await ask(item.alone ? alonePort : nodePort, item)];
    let diff = native.status !== node.status ? `status C++ ${native.status} / Node ${node.status}` : null;
    diff ??= native.type !== node.type ? `content-type C++ ${native.type} / Node ${node.type}` : null;
    if (!diff) {
      let a = null;
      let b = null;
      try { a = JSON.parse(native.body); b = JSON.parse(node.body); } catch { /* not JSON */ }
      diff = a !== null && b !== null ? firstDifference(a, b, item.mask ?? [], item.extra ?? [])
        : native.body === node.body ? null : `body C++ ${native.body.slice(0, 200)} / Node ${node.body.slice(0, 200)}`;
    }
    if (!diff && item.contract) {
      const parsed = NodeHealthPayloadSchema.safeParse(JSON.parse(native.body));
      if (!parsed.success) diff = `contract: ${JSON.stringify(parsed.error.issues[0])}`;
    }
    if (diff) failed += 1;
    console.log(`${diff ? 'NG' : 'ok'}  ${item.name}  [${native.status}]${diff ? `\n      ${diff}` : ''}`);
  }
  console.log(failed === 0 ? 'backend parity: all equal' : `backend parity: ${failed} differ`);
} catch (error) {
  failed += 1;
  console.error(String(error?.stack ?? error));
  console.error(output.split('\n').slice(-40).join('\n'));
} finally {
  for (const running of [child, alone]) {
    if (!running || running.exitCode !== null) continue;
    running.kill('SIGTERM');
    await new Promise((done) => { running.once('exit', done); setTimeout(done, 15_000).unref(); });
  }
  web.close();
  if (values.keep) {
    writeFileSync(join(base, 'backend.log'), output);
    writeFileSync(join(base, 'node.log'), aloneOutput);
    console.log(`kept: ${base}`);
  } else rmSync(base, { recursive: true, force: true });
}
process.exit(failed === 0 ? 0 : 1);
