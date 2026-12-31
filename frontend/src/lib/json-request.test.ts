import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import { deleteTarget, stopJob } from '../aws-compute/api.js';
import { deletePeer } from './api.js';
import { deleteVaultEntry, fetchVaultStatus } from './vault.js';

const sent: RequestInit[] = [];
let status = 200;

beforeEach(() => {
  sent.length = 0;
  status = 200;
  vi.stubGlobal('fetch', async (_path: string, init: RequestInit = {}) => {
    sent.push(init);
    return new Response(JSON.stringify(status === 200 ? { ok: true } : { error: 'json_required' }), { status });
  });
});
afterEach(() => { vi.unstubAllGlobals(); });

describe('本文の項目が無い要求', () => {
  it.each([
    ['拠点の削除', () => deletePeer('p1')],
    ['環境変数の削除', () => deleteVaultEntry('NAME')],
    ['AWS の実行先の削除', () => deleteTarget('t1')],
    ['AWS の仕事の停止', () => stopJob('j1')],
  ])('%s は JSON の content-type と本文を付ける', async (_name, call) => {
    await call();
    expect(new Headers(sent[0]?.headers).get('content-type')).toBe('application/json');
    expect(sent[0]?.body).toBe('{}');
  });

  it('GET には本文を付けない', async () => {
    await fetchVaultStatus();
    expect(sent[0]?.body).toBeUndefined();
  });

  it('拠点の削除が断られたら失敗にする', async () => {
    status = 415;
    await expect(deletePeer('p1')).rejects.toThrow('json_required');
  });
});
