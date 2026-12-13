import { afterEach, describe, expect, it, vi } from 'vitest';

import { CONCORDIA_REMOTE_CALLER_HEADER, createDownstream } from './downstream.js';

const TOKEN = 'c'.repeat(40);

describe('createDownstream: Concordia spawn (SPEC-EX-REMOTE-MCP-DUET §15)', () => {
  afterEach(() => {
    vi.unstubAllGlobals();
  });

  it('sends the remote caller token to Concordia and nothing from Duet', async () => {
    const calls: Array<{ url: string; headers: Record<string, string> }> = [];
    vi.stubGlobal('fetch', async (url: string, init: RequestInit) => {
      calls.push({ url, headers: init.headers as Record<string, string> });
      return new Response(JSON.stringify({ ok: true }), { status: 200 });
    });
    const downstream = createDownstream({ excubitorUrl: 'http://127.0.0.1:1', concordiaUrl: 'http://127.0.0.1:2', concordiaCallerToken: TOKEN });

    await downstream.spawnSession({ template: 't', project: 'p', prompt: 'hi' }, 'remote-mcp:owner');

    expect(calls).toHaveLength(1);
    const [call] = calls;
    if (!call) throw new Error('Concordia was not called');
    expect(call.url).toBe('http://127.0.0.1:2/v1/admin/spawn-session');
    expect(call.headers[CONCORDIA_REMOTE_CALLER_HEADER]).toBe(TOKEN);
    expect(Object.keys(call.headers).map((key) => key.toLowerCase())).not.toContain('authorization');
  });

  it('refuses to spawn without the token instead of calling Concordia unauthenticated', async () => {
    const fetchSpy = vi.fn();
    vi.stubGlobal('fetch', fetchSpy);
    const downstream = createDownstream({ excubitorUrl: 'http://127.0.0.1:1', concordiaUrl: 'http://127.0.0.1:2', concordiaCallerToken: null });

    await expect(downstream.spawnSession({ template: 't', project: 'p', prompt: 'hi' }, 'remote-mcp:owner')).rejects.toThrow(/CONCORDIA_REMOTE_CALLER_TOKEN/);
    expect(fetchSpy).not.toHaveBeenCalled();
  });
});
