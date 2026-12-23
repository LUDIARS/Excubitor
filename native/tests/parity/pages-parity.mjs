#!/usr/bin/env node
// Stage-5i parity: the hub's summary, the reviews, the built page, the terminal page and the combined viewer are the same in excubitor-backend and
// excubitor-viewer as in the Node backend and its viewer worker.
//
//   npm run build && node native/tests/parity/pages-parity.mjs [--native <excubitor-backend>] [--viewer <excubitor-viewer>] [--keep] [--only <name part>]
//
// Two made-up installations (support/two-sites.mjs), a made-up service behind the viewer and a made-up SSH server (ssh2). The terminal page only
// goes to private addresses, so the SSH server listens on one this machine has (`ip addr add 10.99.0.1/32 dev lo` gives it one); without any those
// comparisons are left out.
import { spawn } from 'node:child_process';
import { createHash, generateKeyPairSync } from 'node:crypto';
import { createServer } from 'node:http';
import { createConnection } from 'node:net';
import { networkInterfaces } from 'node:os';
import { join, resolve } from 'node:path';
import ssh2 from 'ssh2';
import { ask, call, compare, fileOf, freePort, pause, repo, run, send, until, values } from './support/two-sites.mjs';

// --- The service behind the viewer: says what it was asked, and has a page, a script, a style, a stream and a WebSocket. ---
const SEEN = ['accept', 'accept-encoding', 'accept-language', 'authorization', 'content-length', 'content-type', 'cookie', 'host', 'origin', 'referer', 'sec-fetch-mode', 'transfer-encoding', 'user-agent', 'x-forwarded-for', 'x-forwarded-prefix'];
const gzip = await import('node:zlib').then(({ gzipSync }) => gzipSync('<head></head><a href="/z">z</a>'));
const shop = createServer((req, res) => {
  let body = '';
  req.on('data', (chunk) => { body += chunk; });
  req.on('end', () => {
    const path = req.url.split('?')[0];
    if (path === '/page') { res.setHeader('content-type', 'text/html; charset=utf-8'); res.setHeader('etag', '"1"'); res.setHeader('content-security-policy', "default-src 'self'"); res.end(`<html><head><script src="/a.js"></script></head><a href="http://localhost:${shop.address().port}/x">x</a>`); return; }
    if (path === '/zipped') { res.setHeader('content-type', 'text/html'); res.setHeader('content-encoding', 'gzip'); res.end(gzip); return; }
    if (path === '/a.js') { res.setHeader('content-type', 'text/javascript'); res.end('import "/b.js";'); return; }
    if (path === '/a.css') { res.setHeader('content-type', 'text/css'); res.end('a{background:url(/x.png)}'); return; }
    if (path === '/login') { res.statusCode = 302; res.setHeader('location', '/home'); res.setHeader('set-cookie', ['sid=1; Path=/; HttpOnly', 'b=2']); res.end(); return; }
    if (path === '/events') { res.setHeader('content-type', 'text/event-stream'); res.write('data: 1\n\n'); setTimeout(() => res.end('data: 2\n\n'), 300); return; }
    if (path === '/big') { res.setHeader('content-type', 'text/html'); const part = Buffer.alloc(1024 * 1024, 'x'); for (let i = 0; i < 17; i += 1) res.write(part); res.end(); return; }
    if (path === '/bytes') { res.setHeader('content-type', 'application/octet-stream'); res.setHeader('etag', '"2"'); res.end(Buffer.from([0, 255, 128])); return; }
    if (path === '/gone') { req.socket.destroy(); return; }
    res.setHeader('content-type', 'application/json');
    res.end(JSON.stringify({ method: req.method, url: req.url, body, headers: Object.fromEntries(SEEN.map((name) => [name, req.headers[name] ?? null])) }));
  });
});
shop.on('upgrade', (req, socket) => {
  if (!req.url.startsWith('/ws')) { socket.end('HTTP/1.1 403 Forbidden\r\ncontent-length: 0\r\n\r\n'); return; }
  socket.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${req.headers['sec-websocket-key']}\r\nX-More: 1\r\n\r\n${req.url} ${req.headers.host} ${req.headers.cookie ?? '-'}|`);
  socket.on('data', (chunk) => { socket.write(`echo ${chunk}`); socket.end(); });
});

/** The bytes of one connection: `first`, then `then` once something came back. */
const talk = (port, first, then) => new Promise((done) => {
  let text = '';
  const socket = createConnection(port, '127.0.0.1', () => socket.write(first));
  socket.on('data', (chunk) => { text += chunk; if (then) { socket.write(then); then = undefined; } });
  socket.on('error', () => {});
  socket.on('close', () => done(text));
});

// --- The SSH server: every command does what its name says. ---
const pem = (type, options) => generateKeyPairSync(type, { ...options, privateKeyEncoding: { type: 'pkcs1', format: 'pem' }, publicKeyEncoding: { type: 'pkcs1', format: 'pem' } }).privateKey;
const hostRsa = pem('rsa', { modulusLength: 2048 });
const hostEd = ssh2.utils.generateKeyPairSync('ed25519').private;
const userKeys = { ed25519: ssh2.utils.generateKeyPairSync('ed25519').private, rsa: pem('rsa', { modulusLength: 2048 }), ecdsa: ssh2.utils.generateKeyPairSync('ecdsa', { bits: 256 }).private,
  locked: ssh2.utils.generateKeyPairSync('ed25519', { passphrase: 'open', cipher: 'aes256-cbc' }).private };
const publicOf = (key, passphrase) => ssh2.utils.parseKey(key, passphrase).getPublicSSH();
const allowed = [publicOf(userKeys.ed25519), publicOf(userKeys.rsa), publicOf(userKeys.ecdsa), publicOf(userKeys.locked, 'open')];
const fingerprint = `SHA256:${createHash('sha256').update(publicOf(hostEd)).digest('base64').replace(/=+$/, '')}`;
const ran = [];
const sshServer = new ssh2.Server({ hostKeys: [hostRsa, hostEd] }, (client) => {
  client.on('error', () => {});
  client.on('authentication', (context) => {
    if (context.method === 'password' && context.username === 'me' && context.password === 'pä ss') context.accept();
    else if (context.method === 'publickey' && context.username === 'me' && allowed.some((key) => key.equals(context.key.data))) context.accept();
    else context.reject(['password', 'publickey']);
  });
  client.on('session', (accept) => accept().on('exec', (acceptExec, reject, { command }) => {
    ran.push(command);
    if (command === 'refuse') { reject(); return; }
    const stream = acceptExec();
    stream.on('error', () => {});
    if (command === 'both') { stream.write('出力\n'); stream.stderr.write('err\n'); stream.exit(3); stream.end(); } else if (command === 'signal') { stream.exit('TERM', false, ''); stream.end(); } else if (command === 'silent') stream.end();
    else if (command === 'big') { stream.write(Buffer.alloc(300 * 1024, 'x')); stream.exit(0); stream.end(); } else if (command === 'most') { stream.write(Buffer.alloc(256 * 1024, 'x')); stream.exit(0); stream.end(); } else if (command === 'cut') client.end();
    else if (command === 'cat') { let read = 0; stream.on('data', (chunk) => { read += chunk.length; }); stream.on('end', () => { stream.write(`read ${read}`); stream.exit(0); stream.end(); }); } else if (command === 'binary') { stream.write(Buffer.from([0x61, 0xff, 0x62])); stream.exit(0); stream.end(); }
    // "wait" says nothing at all.
  }));
});
const lan = Object.values(networkInterfaces()).flat().find(({ family, address }) => family === 'IPv4' && /^(10\.|192\.168\.|172\.(1[6-9]|2\d|3[01])\.|100\.(6[4-9]|[7-9]\d|1[01]\d|12[0-7])\.)/.test(address))?.address;

const PAGE = { 'x-excubitor-terminal': '1' };
const profile = (id, auth, more = {}) => ({ id, serverName: 'box', host: lan ?? '192.168.0.1', port: sshServer.address().port, network: 'private', auth, hostKey: fingerprint, ...more });
const ids = Object.fromEntries(['password', 'ed25519', 'rsa', 'ecdsa', 'locked', 'wrong', 'changed', 'empty', 'garbage'].map((name, i) => [name, `0f0e0d0c-0b0a-4908-8706-05040302010${i}`]));

const workers = [];
async function startViewer(site) {
  const [program, args] = site.name === 'native' ? [resolve(values.viewer), []] : [process.execPath, [join(repo, 'dist', 'viewer', 'worker.js')]];
  const child = spawn(program, args, { cwd: site.root, env: { ...site.env, EXCUBITOR_VIEWER_DMZ_PORT: String(site.viewer) }, stdio: ['ignore', 'pipe', 'pipe'] });
  for (const stream of [child.stdout, child.stderr]) stream.on('data', (chunk) => { site.output += chunk; });
  workers.push(child);
}
const view = (name, path, more = {}) => compare(`viewer: ${name}`, async (site) => {
  const { status, type, headers, body } = await call(site.viewer, { path, ...more });
  // Node leaves out the length of what it streams; what frames the body is not compared.
  const shown = Object.entries(headers).filter(([key]) => !['date', 'connection', 'keep-alive', 'content-length', 'transfer-encoding', 'content-type'].includes(key)).map(([key, value]) => `${key}: ${value}`).sort();
  // The Node server gives an answer without a body a type too.
  return `${status} ${body === '' && !type ? 'text/plain;charset=utf-8' : type?.toLowerCase().replaceAll('; ', ';')} ${JSON.stringify(shown)} ${body.length > 100_000 ? body.length : body}`.replace(/nonce(=\\?"|-)[A-Za-z0-9+/=]+/g, 'nonce$1<nonce>');
});

await run('pages', async (sites) => {
  await new Promise((done) => shop.listen(0, '127.0.0.1', done));
  await new Promise((done) => sshServer.listen(0, lan ?? '127.0.0.1', done));
  for (const site of sites) {
    [site.port, site.viewer] = [await freePort(), await freePort()];
    await site.build({
      services: `  - code: shop
    name: Shop
    runtime: node
    cwd: \${ARS_ROOT}/Excubitor
    command: node shop.js
    component: web
    port: ${shop.address().port}
    autostart: false
    monitored: false
    viewer: { enabled: true }
  - code: game
    name: Game
    runtime: app
    app_kind: unity
    exec: \${ARS_ROOT}/game
    monitored: false
`,
      files: {
        'Excubitor/frontend/dist/index.html': '<p>management</p>', 'Excubitor/frontend/dist/assets/app.js': 'app', 'Excubitor/frontend/dist-dmz/index.html': '<p>viewer</p>', 'Excubitor/frontend/dist-dmz/monitor.html': '<p>monitor</p>',
        'Excubitor/frontend/dist-dmz/assets/a.css': 'a{}', 'Excubitor/frontend/dist-dmz/viewer/runtime.js': 'runtime', 'Excubitor/frontend/dist-dmz/viewer/storage.js': 'storage',
        'Alpha/review/latest.json': '{"date":"2026-01-02","high_count":1}', 'Alpha/review/2026-01-02/REVIEW.md': '# 二', 'Alpha/review/2025-01-02/REVIEW.md': 'old', 'Beta/review/x': '',
      },
      words: [[site.viewer, '<viewer>']],
    });
  }
  await Promise.all(sites.map((site) => site.start()));

  await until('/api/hub/summary', (body) => body.up === 2);
  await ask('page: the built one', '/');
  await ask('page: a file of it', '/assets/app.js');
  await ask('page: no such file', '/assets/none.js');
  await ask('page: out of it', '/%2e%2e/package.json');
  for (const path of ['/.well-known/corpus-service.json', '/api/hub/health', '/api/hub/summary', '/api/hub/services', '/api/hub/apps', '/api/hub/errors']) await ask(`hub: ${path}`, path);
  for (const path of ['', '/Alpha', '/Beta', '/none', '/a%20b', '/Alpha/2026-01-02/REVIEW.md', '/Alpha/2026-01-02/other.md', '/Alpha/2026-01-03/REVIEW.md']) await ask(`reviews: ${path}`, `/api/v1/reviews${path}`);
  for (const path of ['/viewer', '/viewer/', '/viewer/apps/shop/', '/api/v1/viewer/services']) await ask(`management: no ${path}`, path);

  const terminal = (name, method, path, body, headers = PAGE) => send(`terminal: ${name}`, method, `/api/v1/terminal/${path}`, body ?? '', headers);
  await ask('terminal: no mark', '/api/v1/terminal/profiles');
  await ask('terminal: none yet', '/api/v1/terminal/profiles', { headers: PAGE });
  await ask('terminal: another origin', '/api/v1/terminal/profiles', { headers: { ...PAGE, origin: 'http://localhost:1' } });
  await terminal('no JSON', 'PUT', `profiles/${ids.password}`, '{');
  await terminal('a wrong profile', 'PUT', `profiles/${ids.password}`, { profile: profile(ids.rsa, 'password') });
  await terminal('a password for outside', 'PUT', `profiles/${ids.password}`, { profile: profile(ids.password, 'password', { network: 'external' }) });
  await terminal('no private address', 'PUT', `profiles/${ids.password}`, { profile: profile(ids.password, 'password', { host: '127.0.0.1' }) });
  await terminal('a body that is too long', 'POST', 'inspect', { host: 'x'.repeat(300_001) });
  await terminal('no target', 'POST', 'inspect', { host: 'x' });
  await terminal('a host that is not there', 'POST', 'inspect', { host: 'no-such-host.invalid', network: 'private', auth: 'key' });
  if (!lan) console.log('      (no LAN address here: the SSH comparisons are left out)');
  else {
    await terminal('the key of the server', 'POST', 'inspect', { host: lan, port: sshServer.address().port, network: 'private', auth: 'key' });
    await terminal('nothing listens', 'POST', 'inspect', { host: lan, port: 1, network: 'private', auth: 'key' });
    await terminal('no SSH there', 'POST', 'inspect', { host: lan, port: 1, network: 'private', auth: 'key' });
    const logins = { password: { password: 'pä ss' }, ed25519: { privateKey: userKeys.ed25519 }, rsa: { privateKey: userKeys.rsa }, ecdsa: { privateKey: userKeys.ecdsa }, locked: { privateKey: userKeys.locked, passphrase: 'open' },
      wrong: { password: 'no' }, changed: { password: 'pä ss' }, garbage: { privateKey: 'no key' } };
    for (const [name, login] of Object.entries(logins)) {
      const how = 'password' in login ? 'password' : 'key';
      await terminal(`a profile (${name})`, 'PUT', `profiles/${ids[name]}`, { profile: profile(ids[name], how, name === 'changed' ? { hostKey: `SHA256:${'A'.repeat(43)}` } : {}), credentials: { username: 'me', ...login } });
    }
    await terminal('a profile without credentials', 'PUT', `profiles/${ids.empty}`, { profile: profile(ids.empty, 'key') });
    await ask('terminal: all of them', '/api/v1/terminal/profiles', { headers: PAGE });
    await compare('terminal: the file', (site) => fileOf({ root: site.base }, 'home/AppData/Excubitor/terminal-connections.json'));
    const exec = (name, id, command, more = {}) => terminal(name, 'POST', `profiles/${id}/exec`, { command, ...more });
    for (const name of Object.keys(ids)) await exec(`signs in (${name})`, ids[name], 'both');
    for (const command of ['signal', 'silent', 'big', 'most', 'refuse', 'cut', 'cat', 'binary']) await exec(`a command (${command})`, ids.password, command);
    await exec('a command that takes too long', ids.password, 'wait', { timeoutMs: 1500 });
    await exec('no command', ids.password, '');
    await exec('no such profile', ids.password.replace('0f', '1f'), 'both');
    await compare('terminal: the client leaves', async (site) => {
      const before = ran.length;
      const socket = createConnection(site.port, '127.0.0.1');
      const body = JSON.stringify({ command: `wait ${site.name}`, timeoutMs: 20_000 });
      socket.write(`POST /api/v1/terminal/profiles/${ids.password}/exec HTTP/1.1\r\nHost: 127.0.0.1:${site.port}\r\nContent-Type: application/json\r\nx-excubitor-terminal: 1\r\nContent-Length: ${body.length}\r\n\r\n${body}`);
      for (let i = 0; i < 50 && ran.length === before; i += 1) await pause(100);
      socket.destroy();
      for (let i = 0; i < 40 && !site.output.includes('"aborted"'); i += 1) await pause(100);
      return site.output.includes('"aborted"');
    });
    await terminal('nothing to import', 'POST', `profiles/${ids.empty}/import-vault`);
    await send('vault: an old key', 'PUT', `/api/v1/vault/entries/TERMINAL_${ids.empty.replaceAll('-', '').toUpperCase()}_PRIVATE_KEY`, { value: userKeys.ed25519 });
    await terminal('one to import', 'POST', `profiles/${ids.empty}/import-vault`);
    await terminal('again', 'POST', `profiles/${ids.empty}/import-vault`);
    await terminal('taken away', 'DELETE', `profiles/${ids.wrong}`);
    await terminal('gone', 'DELETE', `profiles/${ids.wrong}`);
  }

  await compare('viewer: the list', (site) => fileOf(site, 'data/viewer-manifest.json').replace(/"(hash|branch)":"[^"]*"/g, '"$1":""'));
  await Promise.all(sites.map(startViewer));
  await until('/health', (body) => body.ok, (site) => site.viewer);
  await view('health', '/health');
  await view('root', '/?a=1');
  await view('its page', '/viewer/');
  await view('no slash', '/viewer');
  await view('a script', '/viewer/runtime.js');
  await view('a file', '/assets/a.css');
  await view('the services', '/api/v1/viewer/services');
  for (const path of ['/api/v1/services', '/mcp', '/viewer/other.js', '/assets/none', '/viewer/apps/game/', '/viewer/apps/none/']) await view(`nothing at ${path}`, path);
  await view('the monitor', '/viewer/apps/excubitor/');
  await compare('viewer: the snapshot', async (site) => (await call(site.viewer, { path: '/viewer/apps/excubitor/snapshot' })).body.replace(/"(hash|branch)":"[^"]*"/g, '"$1":""'));
  await view('a POST to the monitor', '/viewer/apps/excubitor/', { method: 'POST' });
  await view('no slash at a service', '/viewer/apps/shop?x=1');
  const own = { referer: 'https://view.example/viewer/apps/shop/', 'sec-fetch-site': 'same-origin', 'sec-fetch-mode': 'cors' };
  const cookie = `exv_shop.${Buffer.from('sid').toString('base64url')}=1; other=2`;
  for (const path of ['page', 'zipped', 'a.js', 'a.css', 'login', 'events', 'big', 'bytes', 'gone', 'say?a=%20b']) await view(path, `/viewer/apps/shop/${path}`, { headers: { cookie } });
  await view('a HEAD', '/viewer/apps/shop/page', { method: 'HEAD' });
  await view('a POST', '/viewer/apps/shop/say', { method: 'POST', headers: { ...own, cookie, 'content-type': 'text/plain', 'content-length': '3', authorization: 'x', 'x-forwarded-for': '1' }, body: 'abc' });
  await view('a POST in pieces', '/viewer/apps/shop/say', { method: 'POST', headers: { ...own, 'transfer-encoding': 'chunked' }, body: 'abc' });
  await view('from another service', '/viewer/apps/shop/say', { headers: { ...own, referer: 'https://view.example/viewer/apps/other/', cookie } });
  await view('a POST from another service', '/viewer/apps/shop/say', { method: 'POST', headers: { ...own, referer: 'https://view.example/viewer/apps/other/' } });
  await view('a wrong path', '/viewer/apps/shop/a%2fb');
  const upgrade = (path, more = '') => `GET ${path} HTTP/1.1\r\nHost: view.example\r\nConnection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Key: k\r\n${more}\r\n`;
  await compare('viewer: a WebSocket', (site) => talk(site.viewer, upgrade('/viewer/apps/shop/ws?a=1', `Cookie: ${cookie}\r\n`), 'hello').then((text) => text.toLowerCase().split('\r\n').sort()));
  for (const path of ['/viewer/apps/none/ws', '/health', '/viewer/apps/shop/no']) await compare(`viewer: a WebSocket to ${path}`, (site) => talk(site.viewer, upgrade(path)).then((text) => text.split('\r\n')[0]));

  await Promise.all(sites.map((site) => site.stop()));
  await compare('viewer: the list goes with the backend', (site) => fileOf(site, 'data/viewer-manifest.json'));
  await view('closed without it', '/viewer/apps/shop/say');
}, () => { for (const child of workers) child.kill('SIGTERM'); shop.close(); shop.closeAllConnections(); sshServer.close(); });
