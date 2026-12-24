import { afterEach, expect, it, vi } from 'vitest';
import type { RemotePeer } from './store.js';

const mocks = vi.hoisted(() => ({ meshRequestHeaders: vi.fn() }));
vi.mock('./security/client-auth.js', () => ({ meshRequestHeaders: mocks.meshRequestHeaders }));

import { fetchHealth, fetchVaultEnv } from './client.js';

const peer = { id: 'hq', name: 'HQ', base_url: 'https://hq.invalid' } as RemotePeer;

afterEach(() => {
  vi.useRealTimers();
  vi.unstubAllGlobals();
  vi.restoreAllMocks();
});

it('gives Cernere and the head office eight seconds together for the values of a service', async () => {
  vi.useFakeTimers({ toFake: ['Date'] });
  mocks.meshRequestHeaders.mockImplementation(async () => { vi.setSystemTime(Date.now() + 4_900); return {}; });
  vi.stubGlobal('fetch', vi.fn(async () => new Response('{}')));
  const timeout = vi.spyOn(AbortSignal, 'timeout');
  await fetchVaultEnv(peer, 'demo');
  expect(timeout).toHaveBeenLastCalledWith(3_100);
  await fetchHealth(peer, 1_000);
  expect(timeout).toHaveBeenLastCalledWith(1_000);
});
