// Stage 6b: excubitor-remote-mcp and dist/remote-mcp/main.js run side by side with the same config, against one made-up Excubitor, asked by the MCP
// SDK's client; then their command lines. The OAuth pages step by step are in native/tests/remote_mcp_test.cpp.
//   npm run build && node native/tests/parity/remote-mcp-parity.mjs [--native build-native/excubitor-remote-mcp]
import { execFileSync, spawn } from 'node:child_process';
import { createServer } from 'node:http';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { parseArgs } from 'node:util';
import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { StreamableHTTPClientTransport } from '@modelcontextprotocol/sdk/client/streamableHttp.js';
import { TokenStore } from '../../../dist/remote-mcp/token-store.js';

const repo = resolve(import.meta.dirname, '..', '..', '..');
const { values } = parseArgs({ options: { native: { type: 'string', default: join(repo, 'build-native', process.platform === 'win32' ? 'Release/excubitor-remote-mcp.exe' : 'excubitor-remote-mcp') } } });
const base = mkdtempSync(join(tmpdir(), 'ex-remote-mcp-'));
const listen = (server) => new Promise((done) => server.listen(0, '127.0.0.1', () => done(server.address().port)));
const freePort = async () => { const probe = createServer(); const port = await listen(probe); await new Promise((done) => probe.close(done)); return port; };

let seen = [];
const excubitor = createServer((req, res) => {
  let body = '';
  req.on('data', (chunk) => { body += chunk; });
  req.on('end', () => {
    seen.push(`${req.method} ${req.url} ${req.headers['x-excubitor-actor'] ?? ''} ${req.headers.authorization ?? ''} ${body}`);
    if (req.url.endsWith('/control')) return setTimeout(() => res.end('{"ok":true,"exit_code":0,"stdout":"done"}'), 300);
    return res.end(JSON.stringify(req.url === '/api/v1/services' ? { services: [{ code: 'shop', name: 'Shop', state: 'running' }] } : { code: 'shop', state: 'running', updated_at: 1767225600000 }));
  });
});
const excubitorPort = await listen(excubitor);
let failed = 0;
const compare = (name, [a, b]) => {
  const same = JSON.stringify(a) === JSON.stringify(b);
  if (!same) failed += 1;
  console.log(same ? `ok  ${name}` : `NG  ${name}\n      C++  ${JSON.stringify(a)?.slice(0, 600)}\n      Node ${JSON.stringify(b)?.slice(0, 600)}`);
};

const sites = [];
for (const name of ['native', 'node']) {
  const root = join(base, name, 'Excubitor');
  mkdirSync(join(root, 'data'), { recursive: true });
  writeFileSync(join(root, 'excubitor.config.yaml'), `remote_mcp:
  public_base_url: https://mcp.example.com
  client_id: duet-claude-ai
  allowed_services: { "*": [start, restart] }
`);
  const store = new TokenStore(join(root, 'data', 'remote-mcp.sqlite'), { accessTtlSec: 600, refreshTtlSec: 3600 });
  const token = store.issueTokens({ clientId: 'duet-claude-ai', scopes: ['excubitor.read', 'excubitor.control'], subject: 'owner@example.com', resource: 'https://mcp.example.com/mcp' }).accessToken;
  store.close();
  sites.push({ name, root, token, port: await freePort(), output: '' });
}
const env = (site) => ({
  PATH: process.env.PATH, SystemRoot: process.env.SystemRoot, EXCUBITOR_REMOTE_MCP_PORT: String(site.port), EXCUBITOR_URL: `http://127.0.0.1:${excubitorPort}`, EXCUBITOR_REMOTE_MCP_CLIENT_SECRET: 's'.repeat(40),
  EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS: 'owner@example.com', EXCUBITOR_SERVICE_CONFIG_JSON: JSON.stringify({ cloudflareAccess: { teamDomain: 'team.cloudflareaccess.com', audience: 'a'.repeat(64) } }), EXCUBITOR_CONFIG_PATH: join(base, 'none.enc'),
});
const program = (site, ...args) => (site.name === 'native' ? [resolve(values.native), args] : [process.execPath, [join(repo, 'dist', 'remote-mcp', args.length ? 'ctl.js' : 'main.js'), ...args]]);

try {
  const without = await Promise.all(sites.map((site) => new Promise((done) => {
    const [exe, args] = program(site);
    const child = spawn(exe, args, { cwd: site.root, env: { ...env(site), EXCUBITOR_REMOTE_MCP_CLIENT_SECRET: '' } });
    let out = '';
    child.stdout.on('data', (chunk) => { out += chunk; });
    child.once('exit', (code) => done([code, JSON.parse(out.trim().split('\n').at(-1)).err]));
  })));
  compare('no secret, no start', without);
  for (const site of sites) {
    const [exe, args] = program(site);
    site.child = spawn(exe, args, { cwd: site.root, env: env(site) });
    site.child.stdout.on('data', (chunk) => { site.output += chunk; });
    site.child.stderr.on('data', (chunk) => { site.output += chunk; });
    for (let i = 0; i < 100; i += 1) {
      if (await fetch(`http://127.0.0.1:${site.port}/health`).then((res) => res.ok, () => false)) break;
      await new Promise((done) => setTimeout(done, 100));
    }
  }
  const both = (look) => Promise.all(sites.map(look));
  const ask = async (name, path, init = {}) => compare(name, await both(async (site) => {
    const res = await fetch(`http://127.0.0.1:${site.port}${path}`, { redirect: 'manual', ...init, headers: { ...init.headers, ...(init.auth ? { authorization: `Bearer ${site.token}` } : {}) } });
    return [res.status, res.headers.get('www-authenticate'), (await res.text()).replace(/"started_at":"[^"]*"/, '')];
  }));
  await ask('health', '/health');
  await ask('metadata', '/.well-known/oauth-protected-resource/mcp');
  await ask('no Access', '/oauth/authorize');
  await ask('a broken Access token', '/oauth/authorize', { headers: { 'cf-access-jwt-assertion': 'a.b.c' } });
  await ask('no token', '/mcp', { method: 'POST', body: '{}' });
  const works = await both(async (site) => {
    const client = new Client({ name: 'parity', version: '1' });
    await client.connect(new StreamableHTTPClientTransport(new URL(`http://127.0.0.1:${site.port}/mcp`), { requestInit: { headers: { authorization: `Bearer ${site.token}` } } }));
    const call = async (name, args) => JSON.parse((await client.callTool({ name, arguments: args })).content[0].text);
    const out = { tools: (await client.listTools()).tools.filter((tool) => !['ex_overview', 'ex_recent_problems', 'ex_stop_service', 'cc_spawn_session'].includes(tool.name)) };
    seen = [];
    out.list = await call('ex_list_services', {});
    out.status = await call('ex_service_status', { code: 'shop' });
    out.start = await call('ex_start_service', { code: 'shop' });
    const asked = await call('ex_restart_service', { code: 'shop' });
    out.asked = { ...asked, confirm_token: typeof asked.confirm_token };
    out.restart = await call('ex_restart_service', { code: 'shop', confirm_token: asked.confirm_token });
    await client.close();
    return out;
  }).catch((error) => [String(error), null]);
  for (const part of Object.keys(works[0] ?? {})) compare(`tools: ${part}`, works.map((one) => one?.[part]));
  compare('no token goes on to Excubitor', [seen.some((line) => line.includes('Bearer')), false]);
  const audit = (site) => site.output.split('\n').filter((line) => line.includes('"audit":true')).map((line) => { const { time, pid, hostname, ...rest } = JSON.parse(line); return Object.fromEntries(Object.entries(rest).sort()); });
  compare('the audit log', sites.map(audit));
  const ctl = (command) => sites.map((site) => { const [exe, args] = program(site, command); return execFileSync(exe, args, { cwd: site.root, env: env(site), encoding: 'utf8' }); });
  compare('ctl status', ctl('status'));
  compare('ctl disable', ctl('disable'));
  await ask('stopped at once', '/mcp', { method: 'POST', body: '{}', auth: true });
  compare('ctl enable', ctl('enable'));
  compare('ctl revoke-all', ctl('revoke-all'));
  await ask('the token is over', '/mcp', { method: 'POST', body: '{}', auth: true });
} catch (error) {
  failed += 1;
  console.error(error, sites.map((site) => site.output.slice(-1500)));
} finally {
  for (const site of sites) site.child?.kill('SIGTERM');
  await Promise.all(sites.map((site) => (!site.child || site.child.exitCode !== null ? null : new Promise((done) => { site.child.once('exit', done); setTimeout(done, 5000).unref(); }))));
  excubitor.closeAllConnections();
  excubitor.close();
  rmSync(base, { recursive: true, force: true });
}
console.log(failed === 0 ? 'remote-mcp parity: all equal' : `remote-mcp parity: ${failed} differ`);
process.exit(failed === 0 ? 0 : 1);
