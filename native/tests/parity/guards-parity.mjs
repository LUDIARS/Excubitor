#!/usr/bin/env node
// Stage-5h parity: what guards this machine (traffic watch, blocks, DNS filter, Cloudflare broker, public entrance, daily defense watch,
// security reports) does the same in excubitor-backend as in the Node backend alone.
//
//   npm run build && node native/tests/parity/guards-parity.mjs [--native <excubitor-backend>] [--keep] [--only <name part>]
//
// Two made-up installations in the temp directory, one run by the exe (with its Node child) and one by Node alone. Both get the same
// requests, a made-up tshark and a made-up upstream for DNS; answers and the files they write must match, apart from ids, times and
// this run's ports and folders. Nothing is asked of Cloudflare or Discord, and nothing of this machine's Excubitor is touched.
import { createSocket } from 'node:dgram';
import { chmodSync, readFileSync, readdirSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:http';
import { join } from 'node:path';
import { JSON_TYPE, ask, call, compare, fileOf, freePort, pause, run, send, until } from './support/two-sites.mjs';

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

async function prepare(site) {
  [site.port, site.ingress, site.dns] = [await freePort(), await freePort(), await freePort()];
  const tshark = join(site.base, 'tshark');
  await site.build({
    config: 'dns_filter:\n  blocked_domains: [fixed.example]\n  allowed_domains: [fine.example]\n',
    ownPorts: `    ports:
      - { port: ${site.port}, role: backend }
      - { port: ${site.ingress}, role: public-ingress }
`,
    services: `  - code: page
    name: Page
    runtime: node
    cwd: \${ARS_ROOT}/Excubitor
    command: node page.js
    port: ${origin.address().port}
    autostart: false
    monitored: false
`,
    files: { tshark: `#!/bin/sh\nprintf '%s\\n' "$@" > '${tshark}.args'\ncat '${tshark}.txt'\nexec sleep 600\n`, 'tshark.txt': `${packets.join('\n')}\n` },
    env: { EXCUBITOR_NETWATCH_INTERFACE: 'made-up', EXCUBITOR_NETWATCH_TSHARK: tshark, EXCUBITOR_DNS_FILTER_LISTEN: `127.0.0.1:${site.dns}`, EXCUBITOR_DNS_FILTER_UPSTREAM: `127.0.0.1:${upstream.address().port}`,
      EXCUBITOR_CF_API_TOKEN: 'made-up', EXCUBITOR_CF_ACCOUNT_ID: 'a'.repeat(32), EXCUBITOR_CF_TUNNEL_ALLOWED_HOSTNAMES: 'App.example.com' },
    words: [[site.ingress, '<ingress>'], [site.dns, '<dns>']],
  });
  chmodSync(tshark, 0o755);
}
const outside = (name, path, headers, method = 'GET') => compare(`entrance: ${name}`, (site) => call(site.ingress, { path, method, headers: { host: 'app.example.com', 'cf-ipcountry': 'JP', 'cf-connecting-ip': '203.0.113.1', ...headers } }));

await run('guards', async (sites) => {
  await new Promise((done) => upstream.bind(0, '127.0.0.1', done));
  await new Promise((done) => origin.listen(0, '127.0.0.1', done));
  for (const site of sites) await prepare(site);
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
}, () => { upstream.close(); origin.close(); });
