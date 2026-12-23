#!/usr/bin/env node
// Stage-5h parity: what guards this machine (traffic watch, blocks, DNS filter, Cloudflare broker, public entrance, daily defense watch,
// security reports) does the same in excubitor-backend as in the Node backend alone.
//
//   npm run build && node native/tests/parity/guards-parity.mjs [--native <excubitor-backend>] [--keep] [--only <name part>]
//
// Two made-up installations in the temp directory, one run by the exe (with its Node child) and one by Node alone. Both get the same
// requests, a made-up tshark and a made-up upstream for DNS; answers and the files they write must match, apart from ids, times and
// this run's ports and folders. Nothing is asked of Cloudflare or Discord, and nothing of this machine's Excubitor is touched.
import { spawn, execFileSync } from 'node:child_process';
import { createSocket } from 'node:dgram';
import { chmodSync, cpSync, existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { createServer, request as httpRequest } from 'node:http';
import { createServer as createTcpServer } from 'node:net';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { parseArgs } from 'node:util';

const repo = resolve(dirname(fileURLToPath(import.meta.url)), '..', '..', '..');
const { values } = parseArgs({
  options: {
    native: { type: 'string', default: join(repo, 'build-native', process.platform === 'win32' ? 'Release/excubitor-backend.exe' : 'excubitor-backend') },
    keep: { type: 'boolean', default: false },
    only: { type: 'string', default: '' },
  },
});
const base = mkdtempSync(join(tmpdir(), 'ex-guards-parity-'));
const git = (cwd, ...args) => execFileSync('git', ['-c', 'user.name=parity', '-c', 'user.email=parity@example.invalid', '-c', 'init.defaultBranch=main', '-c', 'commit.gpgsign=false', ...args], { cwd, stdio: 'pipe' });
const freePort = () => new Promise((done, fail) => {
  const server = createTcpServer();
  server.once('error', fail);
  server.listen(0, '127.0.0.1', () => { const { port } = server.address(); server.close(() => done(port)); });
});
const pause = (ms) => new Promise((done) => setTimeout(done, ms));

function call(port, { method = 'GET', path, headers = {}, body }) {
  return new Promise((done, fail) => {
    const req = httpRequest({ host: '127.0.0.1', port, method, path, headers: { host: `127.0.0.1:${port}`, ...headers } }, (res) => {
      let text = '';
      res.setEncoding('utf8');
      res.on('data', (chunk) => { text += chunk; });
      res.on('end', () => done({ status: res.statusCode, type: res.headers['content-type'] ?? null, body: text, toJSON() { return `${this.status} ${this.type} ${text}`; } }));
    });
    req.setTimeout(20_000, () => req.destroy(new Error(`timeout ${method} ${path}`)));
    req.on('error', fail);
    if (body !== undefined) req.write(body);
    req.end();
  });
}

// --- A made-up tshark: one line a packet, then it waits. ---
const FIELDS = ['frame.time_epoch', 'frame.protocols', 'ip.src', 'ip.dst', 'ipv6.src', 'ipv6.dst', 'tcp.dstport', 'udp.srcport', 'udp.dstport', 'tcp.flags.syn', 'tcp.flags.ack', 'dns.flags.response',
  'dns.qry.name', 'dns.a', 'dns.aaaa', 'tls.handshake.extensions_server_name', 'http.host', 'ip.geoip.src_country_iso', 'ip.geoip.dst_country_iso', 'ipv6.geoip.src_country_iso', 'ipv6.geoip.dst_country_iso', 'tcp.srcport'];
const packet = (given) => FIELDS.map((name) => given[name] ?? '').join('\t');
const now = Math.floor(Date.now() / 1000);
const tls = (at, to, name, country, port = '443') => packet({ 'frame.time_epoch': String(now + at), 'frame.protocols': 'eth:ethertype:ip:tcp:tls', 'ip.src': '192.168.1.10', 'ip.dst': to, 'tcp.srcport': '50000', 'tcp.dstport': port,
  'tls.handshake.extensions_server_name': name, 'ip.geoip.dst_country_iso': country });
const tcp = (at, to, country, port = '443') => packet({ 'frame.time_epoch': String(now + at), 'frame.protocols': 'eth:ethertype:ip:tcp', 'ip.src': '192.168.1.10', 'ip.dst': to, 'tcp.srcport': '50001', 'tcp.dstport': port,
  'tcp.flags.syn': '1', 'tcp.flags.ack': '0', 'ip.geoip.dst_country_iso': country });
const packets = [
  packet({ 'frame.time_epoch': String(now - 9), 'frame.protocols': 'eth:ethertype:ip:udp:dns', 'ip.src': '192.168.1.1', 'ip.dst': '192.168.1.10', 'udp.srcport': '53', 'udp.dstport': '40000', 'dns.flags.response': '1', 'dns.qry.name': 'Named.Example', 'dns.a': '198.51.100.20' }),
  tls(-8, '203.0.113.10', 'www.example.com', 'US'), tls(-7, '203.0.113.10', 'www.example.com', 'US'), tcp(-6, '203.0.113.11', 'JP', '8443'), tcp(-5, '198.51.100.20', ''), tcp(-4, '10.0.0.9', ''), 'not a line',
];

// --- A made-up DNS server: every name is 203.0.113.53. ---
const question = (name, id) => {
  const parts = [Buffer.from([id >> 8, id & 255, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0])];
  for (const label of name.split('.')) parts.push(Buffer.from([label.length]), Buffer.from(label));
  return Buffer.concat([...parts, Buffer.from([0, 0, 1, 0, 1])]);
};
const upstream = createSocket('udp4');
upstream.on('message', (message, from) => {
  const answer = Buffer.concat([message, Buffer.from([0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 203, 0, 113, 53])]);
  answer.writeUInt16BE(0x8180, 2);
  answer.writeUInt16BE(1, 6);
  upstream.send(answer, from.port, from.address);
});
/** The answer's code and its last four bytes. */
const lookUp = (port, name) => new Promise((done) => {
  const socket = createSocket('udp4');
  const late = setTimeout(() => { socket.close(); done('no answer'); }, 4000);
  socket.on('message', (message) => { clearTimeout(late); socket.close(); done(`${message[3] & 15} ${message.readUInt16BE(6)} ${[...message.subarray(-4)].join('.')}`); });
  socket.send(question(name, 7), port, '127.0.0.1');
});

const origin = createServer((req, res) => {
  if (req.url === '/missing') { res.statusCode = 404; res.end('nothing'); return; }
  res.setHeader('x-host', req.headers.host);
  res.end(`you asked for ${req.url}`);
});

const env = {};
for (const [key, value] of Object.entries(process.env)) {
  if (!/^(EXCUBITOR_|EX_|INFISICAL|VAULT|VESTIGIUM|LUDIARS|CLOUDFLARE|DISCORD|AWS_|ARS_|DOMAIN_)/.test(key)) env[key] = value;
}

/** One installation. `port` answers; the exe's Node child has a port of its own. */
class Site {
  constructor(name) {
    this.name = name;
    this.base = join(base, name);
    this.root = join(this.base, 'Excubitor');
    this.child = null;
    this.output = '';
  }
  async build(originPort, dnsPort) {
    [this.port, this.ingress, this.dns] = [await freePort(), await freePort(), await freePort()];
    const home = join(this.base, 'home');
    mkdirSync(this.root, { recursive: true });
    mkdirSync(join(home, 'AppData', 'Excubitor'), { recursive: true });
    for (const folder of ['dist', 'node_modules']) symlinkSync(join(repo, folder), join(this.root, folder), 'junction');
    for (const file of ['package.json', 'package-lock.json']) cpSync(join(repo, file), join(this.root, file));
    writeFileSync(join(this.root, 'excubitor.config.yaml'), [
      'monitor:', '  health_interval_sec: 60', '  inventory_interval_sec: 300',
      'dns_filter:', '  blocked_domains: [fixed.example]', '  allowed_domains: [fine.example]', '',
    ].join('\n'));
    writeFileSync(join(this.root, 'excubitor.catalog.yaml'), `services:
  - code: excubitor
    name: Excubitor
    runtime: node
    repo: LUDIARS/Excubitor
    cwd: \${ARS_ROOT}/Excubitor
    command: node dist/server.js
    port: ${this.port}
    ports:
      - { port: ${this.port}, role: backend }
      - { port: ${this.ingress}, role: public-ingress }
  - code: page
    name: Page
    runtime: node
    cwd: \${ARS_ROOT}/Excubitor
    command: node page.js
    port: ${originPort}
    autostart: false
    monitored: false
`);
    writeFileSync(join(this.root, '.gitignore'), 'dist\nnode_modules\ndata\nlogs\n');
    git(this.root, 'init', '-q');
    git(this.root, 'remote', 'add', 'origin', 'https://github.com/LUDIARS/Excubitor.git');
    git(this.root, 'add', '-A');
    git(this.root, 'commit', '-q', '-m', 'first');
    writeFileSync(join(home, 'AppData', 'Excubitor', 'mesh-legacy-monitor.json'), JSON.stringify({ version: 1, mode: 'legacy-monitor', enabled_at: '2026-01-01T00:00:00.000Z', reason: 'parity' }));
    const tshark = join(this.base, 'tshark');
    writeFileSync(`${tshark}.txt`, `${packets.join('\n')}\n`);
    writeFileSync(tshark, `#!/bin/sh\nprintf '%s\\n' "$@" > '${tshark}.args'\ncat '${tshark}.txt'\nexec sleep 600\n`);
    chmodSync(tshark, 0o755);
    this.env = { ...env,
      HOME: home, USERPROFILE: home, XDG_CONFIG_HOME: join(home, '.config'), APPDATA: join(home, 'AppData'), LOCALAPPDATA: join(home, 'LocalAppData'),
      EXCUBITOR_PORT: String(this.port), EXCUBITOR_ARS_ROOT: this.base, EXCUBITOR_CONFIG_PATH: join(home, 'config.enc'), EXCUBITOR_STARTUP_NPM_CHECK: '0', EXCUBITOR_FEDERATION_PORT: String(await freePort()),
      EXCUBITOR_NETWATCH_INTERFACE: 'made-up', EXCUBITOR_NETWATCH_TSHARK: tshark, EXCUBITOR_DNS_FILTER_LISTEN: `127.0.0.1:${this.dns}`, EXCUBITOR_DNS_FILTER_UPSTREAM: `127.0.0.1:${dnsPort}`,
      EXCUBITOR_CF_API_TOKEN: 'made-up', EXCUBITOR_CF_ACCOUNT_ID: 'a'.repeat(32), EXCUBITOR_CF_TUNNEL_ALLOWED_HOSTNAMES: 'App.example.com' };
    this.words = [[this.base, '<base>'], [String(this.port), '<port>'], [String(this.ingress), '<ingress>'], [String(this.dns), '<dns>']];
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

let failed = 0;
const sites = [new Site('native'), new Site('node')];
async function compare(name, look) {
  if (values.only && !name.includes(values.only)) return;
  let got;
  try { got = await Promise.all(sites.map(look)); } catch (error) { got = [String(error?.message ?? error), '(both must answer)']; }
  const text = (value) => (typeof value === 'string' ? value : value?.toJSON ? value.toJSON() : Array.isArray(value) ? value.map(text).join('\n') : String(value));
  const [a, b] = got.map((value, i) => sites[i].plain(text(value)));
  if (a !== b) failed += 1;
  let at = 0;
  while (at < a.length && a[at] === b[at]) at += 1;
  console.log(a === b ? `ok  ${name}` : `NG  ${name}\n      C++  ...${a.slice(Math.max(0, at - 80), at + 300)}\n      Node ...${b.slice(Math.max(0, at - 80), at + 300)}`);
}
const JSON_TYPE = { 'content-type': 'application/json' };
const ask = (name, path, more = {}) => compare(name, (site) => call(site.port, { path, ...more }));
const send = (name, method, path, body) => ask(name, path, { method, headers: JSON_TYPE, body: typeof body === 'string' ? body : JSON.stringify(body) });
/** Asks until both say so; the answer itself is compared elsewhere. */
async function until(path, ready) {
  for (let i = 0; i < 100; i += 1) {
    const answers = await Promise.all(sites.map((site) => call(site.port, { path }).catch(() => null)));
    if (answers.every((answer) => answer?.status === 200 && ready(JSON.parse(answer.body)))) return;
    await pause(200);
  }
  console.log(`      (${path} did not get there)`);
}
const outside = (name, path, headers, method = 'GET') => compare(`entrance: ${name}`, (site) => call(site.ingress, { path, method, headers: { host: 'app.example.com', 'cf-ipcountry': 'JP', 'cf-connecting-ip': '203.0.113.1', ...headers } }));
const fileOf = (site, path) => (existsSync(join(site.root, path)) ? readFileSync(join(site.root, path), 'utf8') : '(none)');

try {
  await new Promise((done) => upstream.bind(0, '127.0.0.1', done));
  await new Promise((done) => origin.listen(0, '127.0.0.1', done));
  for (const site of sites) await site.build(origin.address().port, upstream.address().port);
  await Promise.all(sites.map((site) => site.start()));

  await until('/api/v1/netwatch/destinations', (body) => body.destinations?.length >= 4);
  await ask('netwatch: status', '/api/v1/netwatch/status');
  for (const query of ['', '?locality=foreign', '?limit=1', '?limit=x', '?locality=odd', '?suspicious=1', '?include=services']) await ask(`netwatch: destinations ${query}`, `/api/v1/netwatch/destinations${query}`);
  await compare('netwatch: how tshark is started', (site) => readFileSync(join(site.base, 'tshark.args'), 'utf8'));
  await pause(2500);
  await compare('netwatch: the list for Tela', (site) => fileOf(site, 'data/netwatch/overlay.telalist'));
  await ask('blocks: none', '/api/v1/netwatch/blocks');
  await send('blocks: an address', 'POST', '/api/v1/netwatch/blocks', { kind: 'address', value: '203.0.113.7/24', reason: ' why ' });
  await send('blocks: wrong', 'POST', '/api/v1/netwatch/blocks', { kind: 'x', value: '', reason: ' ', ttl_minutes: 0, more: 1 });
  await send('blocks: this machine', 'POST', '/api/v1/netwatch/blocks', { kind: 'address', value: '127.0.0.1', reason: 'x' });
  await ask('blocks: after', '/api/v1/netwatch/blocks');
  await compare('blocks: the file', (site) => fileOf(site, 'data/netwatch/blocks.json'));

  await until('/api/v1/dns-filter/status', (body) => body.state === 'running');
  await send('dns: a rule', 'POST', '/api/v1/dns-filter/rules', { domain: 'Bad.Example.', reason: 'why', ttl_minutes: 5 });
  await send('dns: a wrong rule', 'POST', '/api/v1/dns-filter/rules', { domain: 'a b', reason: 'why' });
  await ask('dns: rules', '/api/v1/dns-filter/rules');
  for (const name of ['good.example', 'x.bad.example', 'fixed.example', 'fine.example', 'dns.google']) await compare(`dns: ${name}`, (site) => lookUp(site.dns, name));
  await ask('dns: status', '/api/v1/dns-filter/status');
  for (const query of ['', '?action=blocked', '?limit=1&name=GOOD']) await ask(`dns: queries ${query}`, `/api/v1/dns-filter/queries${query}`);
  // Blocks are for Windows only; elsewhere there is none to take away.
  for (const path of ['/api/v1/dns-filter/rules', ...(process.platform === 'win32' ? ['/api/v1/netwatch/blocks'] : [])]) {
    await compare(`${path}: taken away`, async (site) => {
      const list = JSON.parse((await call(site.port, { path })).body);
      const { id } = (list.rules ?? list.blocks)[0];
      const gone = await call(site.port, { path: `${path}/${id}`, method: 'DELETE', headers: JSON_TYPE });
      return [gone, await call(site.port, { path: `${path}/${id}`, method: 'DELETE', headers: JSON_TYPE }), await call(site.port, { path })];
    });
  }

  await send('cloudflare: an incomplete route', 'POST', '/api/v1/cf-tunnel/routes', { hostname: 'app.example.com' });
  await send('cloudflare: no body', 'POST', '/api/v1/cf-access/apps', '');
  await ask('entrance: not set up', '/api/v1/intrusion');
  await compare('entrance: no routes without settings', async (site) => (await call(site.port, { path: '/api/v1/intrusion/defense' })).status);
  const section = { status: 'findings', summary: 's', details: 'd' };
  const report = { observedAt: '2026-01-02T03:04:05Z', author: '人', scope: 'all', dependencies: section, communications: section, vulnerabilities: section, coverage: section };
  await ask('report: none', '/api/v1/services/page/security-report');
  await send('report: wrong', 'POST', '/api/v1/services/page/security-report', { ...report, author: '' });
  await send('report: kept', 'POST', '/api/v1/services/page/security-report', report);
  await ask('report: the newest', '/api/v1/services/page/security-report');
  await ask('report: no such service', '/api/v1/services/nope/security-report');
  await ask('report: no such code', '/api/v1/services/a%20b/security-report');
  await send('vault: the webhook', 'PUT', '/api/v1/vault/entries/EXCUBITOR_SECURITY_DISCORD_WEBHOOK', { value: 'https://discord.com/api/webhooks/1/parity' });
  const missing = await Promise.all(sites.map((site) => call(site.port, { path: '/api/v1/vault' })));
  if (!missing.every((answer) => answer.body.includes('EXCUBITOR_SECURITY_DISCORD_WEBHOOK'))) throw new Error('the webhook was not stored');

  // The same installations again, now with a public entrance.
  await Promise.all(sites.map((site) => site.stop()));
  for (const site of sites) {
    const file = join(site.root, 'data', 'intrusion-config.json');
    writeFileSync(file, JSON.stringify({ site: 'parity', enforcement: 'request-filter', routes: [{ hostname: 'app.example.com', service: 'page', origin: `http://127.0.0.1:${origin.address().port}` }],
      tunnels: [{ id: 'a4e50a50-1a8e-4ca0-a4bc-b394e95f1271', hostnames: ['app.example.com'] }] }));
    writeFileSync(join(site.root, 'data', 'security-defense.json'), JSON.stringify({ services: [{ service: 'page', authPaths: ['/login'], notFoundPerMinute: 5 }] }));
  }
  await Promise.all(sites.map((site) => site.start()));
  await until('/api/v1/intrusion', (body) => body.state === 'armed');
  await until('/api/v1/intrusion/defense', (body) => body.state === 'running');
  await outside('a page', '/a?secret=1', { 'user-agent': 'Parity', 'accept-language': 'ja', 'cf-ray': '8a1b2c3d4e5f6a7b-NRT' });
  await outside('again', '/b.css', { 'user-agent': 'Parity', 'accept-language': 'ja' });
  for (let i = 0; i < 6; i += 1) await outside(`not there ${i}`, '/missing', { 'user-agent': 'Parity', 'accept-language': 'ja' });
  await outside('a POST', '/api/x', { 'content-type': 'text/plain' }, 'POST');
  await outside('another host', '/', { host: 'other.example.com' });
  await ask('entrance: status', '/api/v1/intrusion');
  await ask('defense: status', '/api/v1/intrusion/defense');
  await ask('defense: reports', '/api/v1/intrusion/defense/reports');
  await ask('defense: network', '/api/v1/intrusion/defense/network');
  await ask('defense: network of no day', '/api/v1/intrusion/defense/network?day=2026-02-30');
  await compare('defense: the look at this machine', async (site) => {
    const { candidate } = JSON.parse((await call(site.port, { path: '/api/v1/intrusion/defense/baseline/candidate' })).body);
    // The installations' own files differ in what is in them, so only which ones are known is compared, with the machine's own files whole.
    return candidate.entries.map((entry) => (entry.localPath.startsWith(site.base) ? `${entry.localPath} ${entry.hash === 'absent'}` : `${entry.localPath} ${entry.hash}`)).sort();
  });
  await send('defense: approve another', 'POST', '/api/v1/intrusion/defense/baseline/approve', { digest: 'a'.repeat(64), note: 'x' });
  await send('defense: approve nothing', 'POST', '/api/v1/intrusion/defense/baseline/approve', { digest: 'a' });
  await compare('entrance: the records', (site) => {
    const logs = join(site.base, 'logs');
    return readdirSync(logs).filter((name) => name.startsWith('excubitor-')).sort().map((name) => {
      const text = readdirSync(join(logs, name)).map((file) => readFileSync(join(logs, name, file), 'utf8')).join('');
      return `${name}\n${text.replace(/"(client|visitor)_hash":"[0-9a-f]{64}"/g, (found) => found)}`;
    });
  });
  await compare('entrance: a clean end', async (site) => {
    await site.stop();
    await site.start();
    return !site.output.includes('unclean restart');
  });
  console.log(failed === 0 ? 'guards parity: all equal' : `guards parity: ${failed} differ`);
} catch (error) {
  failed += 1;
  console.error(String(error?.stack ?? error));
  for (const site of sites) console.error(`--- ${site.name}\n${site.output.split('\n').slice(-15).join('\n')}`);
} finally {
  await Promise.all(sites.map((site) => site.stop()));
  upstream.close();
  origin.close();
  if (values.keep) {
    for (const site of sites) writeFileSync(join(base, `${site.name}.log`), site.output);
    console.log(`kept: ${base}`);
  } else rmSync(base, { recursive: true, force: true });
}
process.exit(failed === 0 ? 0 : 1);
