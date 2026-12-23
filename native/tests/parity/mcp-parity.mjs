// Stage 6a: the exe and the Node backend run side by side, asked by the MCP SDK's own client: over /mcp, and over stdio
// (`ex-native mcp` and src/mcp/server.ts).
//   npm run build && node native/tests/parity/mcp-parity.mjs [--ex-native build-native/ex-native] [--only name]
import { join, resolve } from 'node:path';
import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { StdioClientTransport } from '@modelcontextprotocol/sdk/client/stdio.js';
import { StreamableHTTPClientTransport } from '@modelcontextprotocol/sdk/client/streamableHttp.js';
import { ask, compare, freePort, repo, run, send, until, values } from './support/two-sites.mjs';

const exNative = resolve(join(values.native, '..', process.platform === 'win32' ? 'ex-native.exe' : 'ex-native'));
const uuid = '0f0e0d0c-0b0a-4908-8706-050403020100';
const services = `  - code: shop
    name: Shop
    runtime: node
    repo: LUDIARS/Shop
    cwd: \${ARS_ROOT}/Shop
    command: node -e 0
`;
/** What a client does: every tool that changes nothing for long, good and bad arguments. */
const CALLS = [
  ['list_services', {}], ['service_detail', { code: 'shop' }], ['service_detail', { code: 'none' }], ['recent_logs', { code: 'shop', limit: 5 }], ['recent_logs', { codes: ['shop'] }],
  ['query_logs', { from: '2026-01-01T00:00:00Z', to: '2026-01-02T00:00:00Z', codes: ['shop'] }], ['query_logs', { from: 'x', to: 'y' }], ['llm_logs', { limit: 3 }], ['error_tasks', {}], ['error_tasks', { state: 'open' }],
  ['control_service', { code: 'none', action: 'start' }], ['update_service', { code: 'none', restart: false }], ['branch_status', { code: 'none' }], ['federation_mesh', {}], ['list_peers', {}],
  ['operation_status', { operation_id: 'x' }], ['operation_status', { operation_id: 'x', peer_id: 'y' }], ['request_operation', { target: 'none', action: 'deploy' }], ['cf_tunnel_routes', { action: 'list' }], ['cf_tunnel_routes', { action: 'remove' }],
  ['site_coverage', { action: 'list' }], ['site_coverage', { action: 'set', code: 'shop', covered: false }], ['site_coverage', { action: 'set', code: 'none', covered: true }], ['site_coverage', { action: 'list' }],
  ['terminal_connections', {}], ['terminal_exec', { id: uuid, command: 'ls' }], ['terminal_exec', { id: 'x', command: '' }], ['aws_compute_list', {}], ['aws_compute_status', { operation_id: uuid }], ['nothing', {}],
];

/**
 * A call's result. What the monitor adds to a service in the exe (`ops`, stage 5b) and its times
 * are no matter of MCP: of the service answers only the codes, names and settings are kept.
 */
function shown(site, name, answer) {
  if (!['list_services', 'service_detail'].includes(name) || answer.isError) return site.plain(JSON.stringify(answer)).replace(/(git_hash\\": \\")[0-9a-f]+/g, '$1').replace(/(used_mem_bytes|freeMemBytes|cpu_pct|duration_ms)(\\": )[\d.]+/g, '$1$2');
  const body = JSON.parse(answer.content[0].text);
  const kept = ({ code, name: title, catalog_snapshot: snapshot }) => ({ code, title, snapshot });
  return site.plain(JSON.stringify(body.services ? body.services.map(kept) : kept(body.service ?? body)));
}

/** One session: what the client learns on connecting, the tools, each call's result. */
async function session(site, transport, { calls = CALLS } = {}) {
  const client = new Client({ name: 'parity', version: '1' });
  await client.connect(transport);
  const seen = { server: client.getServerVersion(), can: client.getServerCapabilities(), tools: (await client.listTools()).tools, ping: await client.ping() };
  seen.calls = [];
  for (const [name, args] of calls) seen.calls.push([name, args, shown(site, name, await client.callTool({ name: `excubitor_${name}`, arguments: args }))]);
  // Several at once, as an agent asks.
  seen.together = (await Promise.all(['shop', 'none', 'excubitor'].map((code) => client.callTool({ name: 'excubitor_branch_status', arguments: { code } })))).map((one) => site.plain(JSON.stringify(one)).replace(/[0-9a-f]{40}|[0-9a-f]{7,12}(?=\\")/g, '<hash>'));
  await client.close();
  return seen;
}

await run('mcp', async (sites) => {
  for (const site of sites) {
    site.port = await freePort();
    await site.build({ services });
    await site.start();
  }
  // Both have looked at themselves once.
  await until('/api/v1/services', (answer) => answer.services.some((one) => one.code === 'excubitor' && one.state === 'running'));
  const http = (site, headers = {}) => new StreamableHTTPClientTransport(new URL(`http://127.0.0.1:${site.port}/mcp`), { requestInit: { headers } });
  const seen = {};
  for (const [name, transport] of [
    ['http', (site) => http(site)],
    ['stdio', (site) => (site.name === 'native'
      ? new StdioClientTransport({ command: exNative, args: ['mcp'], env: { ...process.env, EXCUBITOR_PORT: String(site.port) } })
      : new StdioClientTransport({ command: process.execPath, args: ['--import', 'tsx', join(repo, 'src/mcp/server.ts')], cwd: repo, env: { ...process.env, EXCUBITOR_PORT: String(site.port) } }))],
  ]) {
    for (const part of ['server', 'can', 'tools', 'ping', 'calls', 'together']) {
      await compare(`${name}: ${part}`, async (site) => {
        seen[name + site.name] ??= await session(site, transport(site));
        return seen[name + site.name][part];
      });
    }
  }
  await compare('http: through a proxy', async (site) => (await session(site, http(site, { 'x-forwarded-for': '10.0.0.1' }), { calls: [['aws_compute_list', {}], ['terminal_connections', {}]] })).tools.map((tool) => tool.name));

  const both = { accept: 'application/json, text/event-stream' };
  const ping = { jsonrpc: '2.0', id: 1, method: 'ping' };
  await ask('GET', '/mcp');
  await ask('DELETE', '/mcp', { method: 'DELETE' });
  await ask('PUT', '/mcp', { method: 'PUT', headers: { 'content-type': 'application/json' }, body: '{}' });
  await send('ping', 'POST', '/mcp', ping, both);
  await send('a notification', 'POST', '/mcp', { jsonrpc: '2.0', method: 'notifications/initialized' }, both);
  await send('no JSON', 'POST', '/mcp', '{', both);
  await send('only JSON accepted', 'POST', '/mcp', ping, { accept: 'application/json' });
  await send('text', 'POST', '/mcp', ping, { ...both, 'content-type': 'text/plain' });
  await send('another origin', 'POST', '/mcp', ping, { ...both, origin: 'http://evil.example' });
  await send('another host', 'POST', '/mcp', ping, { ...both, host: 'evil.example' });
});
