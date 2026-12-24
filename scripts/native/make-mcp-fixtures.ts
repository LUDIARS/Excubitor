// native/tests/fixtures/mcp.json: what the Node MCP server (src/mcp/) answers over HTTP, and what it asks the backend for each call.
// native/tests/mcp_test.cpp plays the same with the C++ one.  npx tsx scripts/native/make-mcp-fixtures.ts
import { createServer, request, type Server } from 'node:http';
import type { AddressInfo } from 'node:net';
import { writeFileSync } from 'node:fs';
import { serve } from '@hono/node-server';
import { buildMcpHttpRouter } from '../../src/mcp/http.js';

/** The backend: tells what it was asked. A path with "refused" is a 409, one with "text" is no JSON. */
let calls: Array<Record<string, unknown>> = [];
const backend = createServer((req, res) => {
  let body = '';
  req.on('data', (chunk) => { body += chunk; });
  req.on('end', () => {
    const url = req.url ?? '';
    calls.push({ method: req.method, path: url, actor: req.headers['x-excubitor-actor'] ?? null, terminal: req.headers['x-excubitor-terminal'] ?? null, type: req.headers['content-type'] ?? null, body });
    res.statusCode = /refused/.test(url + body) ? 409 : 200;
    res.end(/text/.test(url + body) ? 'plain words' : JSON.stringify({ path: url, list: [1, { a: null }] }));
  });
});
const listening = (server: Server): Promise<number> => new Promise((done) => server.listen(0, '127.0.0.1', () => done((server.address() as AddressInfo).port)));
const backendPort = await listening(backend);
const mcpPort = await new Promise<number>((done) => { serve({ fetch: buildMcpHttpRouter(`http://127.0.0.1:${backendPort}`).fetch, port: 0, hostname: '127.0.0.1' }, ({ port }) => done(port)); });

const BOTH = 'application/json, text/event-stream';
function post(body: string, headers: Record<string, string>): Promise<{ status: number; type: string | null; body: string }> {
  return new Promise((done, fail) => {
    const req = request({ host: '127.0.0.1', port: mcpPort, method: 'POST', path: '/mcp', headers: { 'content-type': 'application/json', accept: BOTH, ...headers } }, (res) => {
      let text = '';
      res.setEncoding('utf8');
      res.on('data', (chunk) => { text += chunk; });
      res.on('end', () => done({ status: res.statusCode!, type: res.headers['content-type'] ?? null, body: text }));
    });
    req.on('error', fail);
    req.end(body);
  });
}
const rpc = (method: string, params?: unknown, id: unknown = 1) => ({ jsonrpc: '2.0', id, method, ...(params === undefined ? {} : { params }) });
const tool = (name: string, args?: unknown) => rpc('tools/call', { name, ...(args === undefined ? {} : { arguments: args }) });
const start = (protocolVersion: string) => rpc('initialize', { protocolVersion, capabilities: {}, clientInfo: { name: 'c', version: '1' } });
const uuid = '0f0e0d0c-0b0a-4908-8706-050403020100';

const requests: Array<[body: unknown, headers?: Record<string, string>]> = [
  [start('2025-06-18')], [start('1999-01-01')], [rpc('initialize', { protocolVersion: 1 })], [rpc('ping')], [rpc('ping', {}, 'text id')], [rpc('tools/list')], [rpc('tools/list', { cursor: 'x' })], [rpc('resources/list')], [rpc('no/such')],
  [{ jsonrpc: '2.0', method: 'notifications/initialized' }], [[rpc('ping', undefined, 1), rpc('ping', undefined, 2)]], [[start('2025-06-18'), rpc('ping', undefined, 2)]], [[]],
  [{ jsonrpc: '1.0', id: 1, method: 'ping' }], [{ jsonrpc: '2.0', id: null, method: 'ping' }], [{ jsonrpc: '2.0', id: 1.5, method: 'ping' }], [{ ...rpc('ping'), more: 1 }], [{ jsonrpc: '2.0', id: 1, result: {} }], [{ jsonrpc: '2.0', id: 1, error: { code: 1, message: 'x' } }], [{ jsonrpc: '2.0', id: 1 }], ['text'], [null],
  [rpc('ping'), { accept: 'application/json' }], [rpc('ping'), { 'content-type': 'text/plain' }], [rpc('ping'), { 'content-type': 'application/json; charset=utf-8' }], [rpc('ping'), { 'mcp-protocol-version': '2024-11-05' }], [rpc('ping'), { 'mcp-protocol-version': '1' }],
  [rpc('tools/list'), { origin: 'http://evil.example' }],
  [rpc('tools/call', {})], [rpc('tools/call')], [tool('none')], [tool('excubitor_ports')], [tool('excubitor_ports', {})], [tool('excubitor_ports', { extra: 1 })], [tool('excubitor_ports', [])],
  ...['list_services', 'llm_logs', 'error_tasks', 'check_updates', 'memory_summary', 'federation_services', 'federation_mesh', 'list_peers', 'recent_logs', 'terminal_connections', 'aws_compute_list'].map((name) => [tool(`excubitor_${name}`, {})] as [unknown]),
  [tool('excubitor_service_detail', { code: 'a b/あ' })], [tool('excubitor_service_detail', {})], [tool('excubitor_service_detail', { code: 1 })], [tool('excubitor_service_detail', { code: 'refused' })], [tool('excubitor_service_detail', { code: 'text' })],
  [tool('excubitor_service_detail')], [tool('excubitor_service_detail', { code: null })], [tool('excubitor_recent_logs', { code: true, codes: 'b', limit: '1' })], [tool('excubitor_recent_logs', { codes: ['b', 1, null], limit: -1.5 })], [tool('excubitor_recent_logs', { code: '', codes: [''] })],
  [tool('excubitor_control_service', { code: 'a', action: 1 })], [tool('excubitor_site_coverage', { action: 'set', code: 'a', covered: 1 })], [tool('excubitor_terminal_exec', { id: '', command: '', timeoutMs: 120001 })], [tool('excubitor_terminal_exec', { id: `${uuid}\n`, command: 'あ'.repeat(16385) })],
  [tool('excubitor_aws_compute_submit', { target_id: 'main\n', job_id: 'job-1', runner: 'r', inputs: { a: 1, 'b c': null }, deadline: '2026-02-29T00:00:00Z' })], [tool('excubitor_aws_compute_submit', { target_id: 'main', job_id: 'job-1', runner: 'r', inputs: [], deadline: '2024-02-29T23:59Z' })], [tool('excubitor_query_logs', { from: 'a', to: 'b', contains: 'x'.repeat(1001) })],
  [rpc('tools/call', { name: 1, arguments: 'x' })], [rpc('tools/call', { name: 'excubitor_ports', arguments: {}, task: {} })], [rpc('tools/call', { name: 'excubitor_ports', arguments: {}, task: 1 })], [rpc('tools/call', { name: 'excubitor_ports', arguments: {}, _meta: { progressToken: 'p' } })], [rpc('ping', { _meta: 1 })], [rpc('ping', { _meta: { progressToken: 1.5 } })], [rpc('ping', { _meta: { progressToken: null } })], [rpc('ping', [])], [rpc('tools/list', { cursor: 1 })],
  [rpc('initialize', {})], [rpc('initialize')], [rpc('initialize', { protocolVersion: '2025-06-18', capabilities: [], clientInfo: { name: 1 } })], [rpc('initialize', { protocolVersion: '2025-06-18', capabilities: { x: 1, sampling: {} }, clientInfo: { name: 'c', version: '1', title: 't' } }), { 'mcp-protocol-version': 'none' }], [rpc('logging/setLevel', { level: 'info' })], [rpc('completion/complete', {})], [rpc('tasks/list')], [rpc('prompts/list')],
  [{ jsonrpc: '2.0', method: 'notifications/cancelled', params: { requestId: 1 } }], [{ jsonrpc: '2.0', method: 'unknown', params: null }], [[{ jsonrpc: '2.0', method: 'notifications/initialized' }, rpc('ping')]], [{ ...rpc('ping'), id: 9007199254740993 }], [{ ...rpc('ping'), id: '' }],
  [rpc('ping'), { accept: 'Application/JSON, text/event-stream' }], [rpc('ping'), { accept: '*/*' }], [rpc('ping'), { 'content-type': 'Application/JSON ; x' }], [rpc('ping'), { 'content-type': 'application/json, application/json' }], [rpc('ping'), { 'content-type': 'application/json;a=1, application/json' }], [rpc('ping'), { 'content-type': 'application/jsonx' }],
  [tool('excubitor_recent_logs', { code: 'a', codes: ['b'], limit: 5 })], [tool('excubitor_recent_logs', { codes: ['b', 'c d'], limit: 5000 })], [tool('excubitor_recent_logs', { codes: [], limit: 0 })], [tool('excubitor_recent_logs', { limit: 5001 })], [tool('excubitor_recent_logs', { limit: 1.5 })],
  [tool('excubitor_query_logs', { from: '2026-01-01T00:00:00Z', to: '5', codes: ['a'], level: 'warn', contains: 'x y&z', limit: 3 })], [tool('excubitor_query_logs', { from: 'a', to: 'b', level: 'loud' })], [tool('excubitor_query_logs', { from: 'a' })],
  [tool('excubitor_llm_logs', { codes: ['a'], limit: 2 })], [tool('excubitor_error_tasks', { state: 'open now' })],
  [tool('excubitor_control_service', { code: 'a', action: 'restart' })], [tool('excubitor_control_service', { code: 'refused', action: 'stop' })], [tool('excubitor_control_service', { code: 'text', action: 'stop' })], [tool('excubitor_control_service', { code: 'a', action: 'kill' })],
  [tool('excubitor_update_service', { code: 'a' })], [tool('excubitor_update_service', { code: 'a', install: false, restart: true })], [tool('excubitor_check_updates', { fetch: true })], [tool('excubitor_branch_status', { code: 'a' })],
  [tool('excubitor_request_operation', { target: 'excubitor', action: 'deploy' })], [tool('excubitor_request_operation', { peer_id: 'p/1', target: 'a', action: 'stash' })], [tool('excubitor_operation_status', { operation_id: 'x y' })], [tool('excubitor_operation_status', { operation_id: 'x', peer_id: 'p' })],
  [tool('excubitor_cf_tunnel_routes', { action: 'list' })], [tool('excubitor_cf_tunnel_routes', { action: 'list', tunnel: 'a b' })], [tool('excubitor_cf_tunnel_routes', { action: 'add' })], [tool('excubitor_cf_tunnel_routes', { action: 'add', hostname: 'h' })],
  [tool('excubitor_cf_tunnel_routes', { action: 'add', hostname: 'h', service: 's', path: 'p', tunnel: 't' })], [tool('excubitor_cf_tunnel_routes', { action: 'remove', hostname: 'h' })], [tool('excubitor_cf_tunnel_routes', { action: 'remove', hostname: 'h', remove_dns: true, remove_access: true, access_service: 'a' })],
  [tool('excubitor_cf_tunnel_routes', { action: 'remove', hostname: 'refused', remove_dns: true, remove_access: true })], [tool('excubitor_cf_tunnel_routes', { action: 'remove', hostname: 'refused' })], [tool('excubitor_cf_tunnel_routes', { action: 'add', hostname: 'refused', service: 's' })],
  [tool('excubitor_site_coverage', { action: 'list' })], [tool('excubitor_site_coverage', { action: 'set', code: 'a' })], [tool('excubitor_site_coverage', { action: 'set', code: 'a/b', covered: null })], [tool('excubitor_site_coverage', { action: 'set', code: 'refused', covered: true })], [tool('excubitor_site_coverage', { action: 'set', code: '', covered: true })],
  [tool('excubitor_site_coverage', { action: 'set', code: 'text', covered: false })],
  [tool('excubitor_terminal_exec', { id: uuid, command: 'ls' })], [tool('excubitor_terminal_exec', { id: uuid, command: 'refused', timeoutMs: 1000 })], [tool('excubitor_terminal_exec', { id: 'x', command: 'ls' })], [tool('excubitor_terminal_exec', { id: uuid, command: 'text' })], [tool('excubitor_terminal_exec', { id: uuid, command: 'ls', timeoutMs: 999 })],
  [tool('excubitor_aws_compute_submit', { target_id: 'main', job_id: 'job-1', runner: 'r', inputs: { a: 'b' }, deadline: '2026-01-01T00:00:00+09:00' })], [tool('excubitor_aws_compute_submit', { target_id: 'Main!', job_id: 'job-1', runner: 'r', deadline: '2026-01-01T00:00:00Z' })],
  [tool('excubitor_aws_compute_submit', { target_id: 'main', job_id: 'job-1', runner: 'r', deadline: 'tomorrow' })], [tool('excubitor_aws_compute_status', { operation_id: uuid })], [tool('excubitor_aws_compute_cancel', { operation_id: uuid })], [tool('excubitor_aws_compute_list', { active: true, limit: 100, offset: 5 })], [tool('excubitor_aws_compute_list', { limit: 101 })],
];
const rows = [];
for (const [body, headers = {}] of requests) {
  calls = [];
  const answer = await post(JSON.stringify(body), headers);
  rows.push({ body, headers, answer, calls });
}
rows.push({ raw: '{', headers: {}, answer: await post('{', {}), calls: [] });
writeFileSync('native/tests/fixtures/mcp.json', `${JSON.stringify(rows, null, 1).replaceAll(`127.0.0.1:${backendPort}`, '127.0.0.1:17332')}\n`);
process.exit(0);
