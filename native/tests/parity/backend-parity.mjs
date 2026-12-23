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
// Nothing of this machine's Excubitor is read or written.
import { spawn, execFileSync } from 'node:child_process';
import { cpSync, mkdirSync, mkdtempSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { createServer, request as httpRequest } from 'node:http';
import { createServer as createTcpServer } from 'node:net';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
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

const JSON_TYPE = { 'content-type': 'application/json' };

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
  { name: 'guard: foreign host', path: '/api/v1/system', headers: { host: 'evil.example' } },
  { name: 'guard: foreign origin', path: '/api/v1/system', headers: { origin: 'https://evil.example' } },
  { name: 'guard: cross-site', path: '/api/v1/system', headers: { 'sec-fetch-site': 'cross-site' } },
];

const web = createServer((req, res) => {
  if (req.url === '/bad') { res.statusCode = 503; res.end('no'); return; }
  res.setHeader('content-type', 'application/json');
  res.end(JSON.stringify({ ok: true, service: 'alpha', version: '1.2.3' }));
});

let child = null;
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

  // Both port reports read the machine at their own time: let them settle.
  await call(nodePort, { path: '/api/v1/ports' });
  await new Promise((done) => setTimeout(done, 1500));
  for (const item of cases) {
    if (values.only && !item.name.includes(values.only)) continue;
    const native = await call(port, item);
    const node = await call(nodePort, item);
    let diff = native.status !== node.status ? `status C++ ${native.status} / Node ${node.status}` : null;
    diff ??= native.type !== node.type ? `content-type C++ ${native.type} / Node ${node.type}` : null;
    if (!diff) {
      let a = null;
      let b = null;
      try { a = JSON.parse(native.body); b = JSON.parse(node.body); } catch { /* not JSON */ }
      diff = a !== null && b !== null ? firstDifference(a, b, item.mask ?? [], item.extra ?? [])
        : native.body === node.body ? null : `body C++ ${native.body.slice(0, 200)} / Node ${node.body.slice(0, 200)}`;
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
  if (child && child.exitCode === null) {
    child.kill('SIGTERM');
    await new Promise((done) => { child.once('exit', done); setTimeout(done, 15_000); });
  }
  web.close();
  if (values.keep) {
    writeFileSync(join(base, 'backend.log'), output);
    console.log(`kept: ${base}`);
  } else rmSync(base, { recursive: true, force: true });
}
process.exit(failed === 0 ? 0 : 1);
