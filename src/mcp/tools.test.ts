import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { InMemoryTransport } from '@modelcontextprotocol/sdk/inMemory.js';
import { afterEach, describe, expect, it, vi } from 'vitest';
import { buildMcpServer } from './tools.js';

const BACKEND = 'http://127.0.0.1:17332';

/** What a tool says, and the paths the backend was asked for. */
async function call(fetch: (path: string) => Promise<Response>, name: string, args: Record<string, unknown>) {
  const asked: string[] = [];
  vi.stubGlobal('fetch', vi.fn(async (url: string) => {
    const path = url.slice(BACKEND.length);
    asked.push(path);
    return fetch(path);
  }));
  const [here, there] = InMemoryTransport.createLinkedPair();
  const client = new Client({ name: 'test', version: '1' });
  await Promise.all([buildMcpServer(BACKEND).connect(there), client.connect(here)]);
  const result = await client.callTool({ name, arguments: args });
  await client.close();
  return { asked, isError: result.isError ?? false, text: (result.content as Array<{ text: string }>)[0]!.text };
}

const answer = (status: number, body: unknown = {}) => async () => new Response(JSON.stringify(body), { status });
const failure = (code: string) => async () => { throw Object.assign(new TypeError('fetch failed'), { cause: { code } }); };
const restart = { code: 'web', action: 'restart' };

afterEach(() => vi.unstubAllGlobals());

describe('MCP tools and what the backend answers', () => {
  it.each([400, 502])('a refused change (%i) is an error that still shows why', async (status) => {
    const said = await call(answer(status, { ok: false, error: 'no' }), 'excubitor_control_service', restart);
    expect(said).toMatchObject({ isError: true });
    expect(JSON.parse(said.text)).toEqual({ ok: false, error: 'no' });
  });

  it('a change without an answer is unknown, not a failed connection', async () => {
    const late = await call(failure('UND_ERR_HEADERS_TIMEOUT'), 'excubitor_control_service', restart);
    expect(late.isError).toBe(true);
    expect(late.text).toContain('結果は不明');
    const down = await call(failure('ECONNREFUSED'), 'excubitor_control_service', restart);
    expect(down.text).toContain('接続できません');
    const read = await call(failure('UND_ERR_HEADERS_TIMEOUT'), 'excubitor_ports', {});
    expect(read.text).toContain('時間内に答えがありません');
  });

  it('a route that could not be removed keeps its DNS record and its Access app', async () => {
    const remove = { action: 'remove', hostname: 'h.example', remove_dns: true, remove_access: true };
    const refused = await call(answer(502, { error: 'cloudflare' }), 'excubitor_cf_tunnel_routes', remove);
    expect(refused.asked).toEqual(['/api/v1/cf-tunnel/routes/remove']);
    expect(refused.isError).toBe(true);
    expect(JSON.parse(refused.text)).toEqual({ route: { error: 'cloudflare' }, skipped: ['dns', 'access'] });

    const halfway = await call((path) => answer(path.includes('/dns/') ? 409 : 200)(), 'excubitor_cf_tunnel_routes', remove);
    expect(JSON.parse(halfway.text)).toEqual({ route: {}, dns: {}, skipped: ['access'] });

    const done = await call(answer(200), 'excubitor_cf_tunnel_routes', remove);
    expect(done.isError).toBe(false);
    expect(done.asked).toHaveLength(3);
  });
});
