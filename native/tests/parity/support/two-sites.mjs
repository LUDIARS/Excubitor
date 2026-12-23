// Two made-up installations of Excubitor in the temp directory, one run by excubitor-backend (with its Node child) and one by Node alone, asked the
// same things. Nothing of this machine's Excubitor is read or touched. Used by guards-parity.mjs and pages-parity.mjs.
import { spawn, execFileSync } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { request as httpRequest } from 'node:http';
import { createServer as createTcpServer } from 'node:net';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { parseArgs } from 'node:util';

export const repo = resolve(dirname(fileURLToPath(import.meta.url)), '..', '..', '..', '..');
const built = (name) => join(repo, 'build-native', process.platform === 'win32' ? `Release/${name}.exe` : name);
export const { values } = parseArgs({
  options: {
    native: { type: 'string', default: built('excubitor-backend') },
    viewer: { type: 'string', default: built('excubitor-viewer') },
    keep: { type: 'boolean', default: false },
    only: { type: 'string', default: '' },
  },
});
const base = mkdtempSync(join(tmpdir(), 'ex-parity-'));
const git = (cwd, ...args) => execFileSync('git', ['-c', 'user.name=parity', '-c', 'user.email=parity@example.invalid', '-c', 'init.defaultBranch=main', '-c', 'commit.gpgsign=false', ...args], { cwd, stdio: 'pipe' });
export const freePort = () => new Promise((done, fail) => {
  const server = createTcpServer();
  server.once('error', fail);
  server.listen(0, '127.0.0.1', () => { const { port } = server.address(); server.close(() => done(port)); });
});
export const pause = (ms) => new Promise((done) => setTimeout(done, ms));

export function call(port, { method = 'GET', path, headers = {}, body }) {
  return new Promise((done, fail) => {
    const req = httpRequest({ host: '127.0.0.1', port, method, path, headers: { host: `127.0.0.1:${port}`, ...headers } }, (res) => {
      let text = '';
      res.setEncoding('utf8');
      res.on('data', (chunk) => { text += chunk; });
      res.on('end', () => done({ status: res.statusCode, type: res.headers['content-type'] ?? null, headers: res.headers, body: text, toJSON() { return `${this.status} ${this.type} ${text}`; } }));
    });
    req.setTimeout(20_000, () => req.destroy(new Error(`timeout ${method} ${path}`)));
    req.on('error', fail);
    if (body !== undefined) req.write(body);
    req.end();
  });
}

const env = {};
for (const [key, value] of Object.entries(process.env)) {
  if (!/^(EXCUBITOR_|EX_|INFISICAL|VAULT|VESTIGIUM|LUDIARS|CLOUDFLARE|DISCORD|AWS_|ARS_|DOMAIN_)/.test(key)) env[key] = value;
}

/** One installation. `port` (set it before build) answers; the exe's Node child has a port of its own. */
export class Site {
  constructor(name) {
    this.name = name;
    this.base = join(base, name);
    this.root = join(this.base, 'Excubitor');
    this.child = null;
    this.output = '';
    this.port = 0;
  }
  /** `services` go into the catalog beside Excubitor itself, whose own `ports` may be given; `words` are what differs between the two in answers. */
  async build({ services, ownPorts = '', config = '', env: more = {}, words = [], files = {} }) {
    const home = join(this.base, 'home');
    mkdirSync(this.root, { recursive: true });
    mkdirSync(join(home, 'AppData', 'Excubitor'), { recursive: true });
    for (const folder of ['dist', 'node_modules']) symlinkSync(join(repo, folder), join(this.root, folder), 'junction');
    for (const file of ['package.json', 'package-lock.json']) cpSync(join(repo, file), join(this.root, file));
    writeFileSync(join(this.root, 'excubitor.config.yaml'), `monitor:\n  health_interval_sec: 10\n  inventory_interval_sec: 300\n${config}`);
    writeFileSync(join(this.root, 'excubitor.catalog.yaml'), `services:
  - code: excubitor
    name: Excubitor
    runtime: node
    repo: LUDIARS/Excubitor
    cwd: \${ARS_ROOT}/Excubitor
    command: node dist/server.js
    port: ${this.port}
${ownPorts}${services}`);
    writeFileSync(join(this.root, '.gitignore'), 'dist\nnode_modules\ndata\nlogs\nfrontend\n');
    for (const [name, text] of Object.entries(files)) {
      mkdirSync(dirname(join(this.base, name)), { recursive: true });
      writeFileSync(join(this.base, name), text);
    }
    git(this.root, 'init', '-q');
    git(this.root, 'remote', 'add', 'origin', 'https://github.com/LUDIARS/Excubitor.git');
    git(this.root, 'add', '-A');
    git(this.root, 'commit', '-q', '-m', 'first');
    writeFileSync(join(home, 'AppData', 'Excubitor', 'mesh-legacy-monitor.json'), JSON.stringify({ version: 1, mode: 'legacy-monitor', enabled_at: '2026-01-01T00:00:00.000Z', reason: 'parity' }));
    this.env = { ...env,
      HOME: home, USERPROFILE: home, XDG_CONFIG_HOME: join(home, '.config'), APPDATA: join(home, 'AppData'), LOCALAPPDATA: join(home, 'LocalAppData'),
      EXCUBITOR_PORT: String(this.port), EXCUBITOR_ARS_ROOT: this.base, EXCUBITOR_CONFIG_PATH: join(home, 'config.enc'), EXCUBITOR_STARTUP_NPM_CHECK: '0', EXCUBITOR_FEDERATION_PORT: String(await freePort()), ...more };
    this.words = [[this.base, '<base>'], [String(this.port), '<port>'], ...words.map(([word, name]) => [String(word), name])];
  }
  async start() {
    this.output = '';
    const [program, args] = this.name === 'native' ? [resolve(values.native), ['--safe', `--node=${process.execPath}`]] : [process.execPath, [join(this.root, 'dist', 'server.js'), '--safe']];
    this.child = spawn(program, args, { cwd: this.root, env: this.env, stdio: ['ignore', 'pipe', 'pipe'] });
    for (const stream of [this.child.stdout, this.child.stderr]) stream.on('data', (chunk) => { this.output += chunk; });
    for (let i = 0; i < 300; i += 1) {
      if (this.child.exitCode !== null) throw new Error(`${this.name} exited ${this.child.exitCode}\n${this.output.slice(-3000)}`);
      const health = await call(this.port, { path: '/health' }).catch(() => null);
      if (health?.status === 200 && (this.name !== 'native' || JSON.parse(health.body).monitor_checked_at)) return;
      await pause(200);
    }
    throw new Error(`${this.name} did not become ready\n${this.output.slice(-3000)}`);
  }
  async stop() {
    if (!this.child || this.child.exitCode !== null) return;
    this.child.kill('SIGTERM');
    await new Promise((done) => { this.child.once('exit', done); setTimeout(done, 15_000).unref(); });
  }
  /** Without what differs between two installations: folders, ports, ids, times. */
  plain(text) {
    let out = text;
    for (const [word, name] of this.words) out = /^\d+$/.test(word) ? out.replace(new RegExp(`\\b${word}\\b`, 'g'), name) : out.replaceAll(word, name);
    return out.replace(/[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}/g, '<id>').replace(/20\d\d-\d\d-\d\dT[\d:.]+Z/g, '<time>').replace(/\b1[789]\d{11}\b/g, '<ms>').replace(/"(elapsed_ms|pid)":\d+/g, '"$1":0').replace(/"digest":"[0-9a-f]+"/g, '"digest":"<digest>"');
  }
}

const sites = [new Site('native'), new Site('node')];
let failed = 0;
const textOf = (value) => (typeof value === 'string' ? value : value?.toJSON ? value.toJSON() : Array.isArray(value) ? value.map(textOf).join('\n') : String(value));
/** Asks both and compares what they say. */
export async function compare(name, look) {
  if (values.only && !name.includes(values.only)) return;
  let got;
  try { got = await Promise.all(sites.map(look)); } catch (error) { got = [String(error?.message ?? error), '(both must answer)']; }
  const [a, b] = got.map((value, i) => sites[i].plain(textOf(value)));
  if (a !== b) failed += 1;
  let at = 0;
  while (at < a.length && a[at] === b[at]) at += 1;
  console.log(a === b ? `ok  ${name}` : `NG  ${name}\n      C++  ...${a.slice(Math.max(0, at - 80), at + 300)}\n      Node ...${b.slice(Math.max(0, at - 80), at + 300)}`);
}
export const JSON_TYPE = { 'content-type': 'application/json' };
export const ask = (name, path, more = {}) => compare(name, (site) => call(site.port, { path, ...more }));
export const send = (name, method, path, body, headers = {}) => ask(name, path, { method, headers: { ...JSON_TYPE, ...headers }, body: typeof body === 'string' ? body : JSON.stringify(body) });
/** Asks until both say so; the answer itself is compared elsewhere. */
export async function until(path, ready, portOf = (site) => site.port) {
  for (let i = 0; i < 100; i += 1) {
    const answers = await Promise.all(sites.map((site) => call(portOf(site), { path }).catch(() => null)));
    if (answers.every((answer) => answer?.status === 200 && ready(JSON.parse(answer.body)))) return;
    await pause(200);
  }
  console.log(`      (${path} did not get there)`);
}
export const fileOf = (site, path) => (existsSync(join(site.root, path)) ? readFileSync(join(site.root, path), 'utf8') : '(none)');

/** Runs the comparison with both installations, then takes them away. Ends the process. */
export async function run(name, work, close = () => {}) {
  try {
    await work(sites);
    console.log(failed === 0 ? `${name} parity: all equal` : `${name} parity: ${failed} differ`);
  } catch (error) {
    failed += 1;
    console.error(String(error?.stack ?? error));
    for (const site of sites) console.error(`--- ${site.name}\n${site.output.split('\n').slice(-15).join('\n')}`);
  } finally {
    await Promise.all(sites.map((site) => site.stop()));
    close();
    if (values.keep) {
      for (const site of sites) writeFileSync(join(base, `${site.name}.log`), site.output);
      console.log(`kept: ${base}`);
    } else rmSync(base, { recursive: true, force: true });
  }
  process.exit(failed === 0 ? 0 : 1);
}
