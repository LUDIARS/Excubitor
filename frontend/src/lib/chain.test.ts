import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import { controlService, launchStart } from './api.js';

interface Call { path: string; body: Record<string, unknown> | null }
type Answer = { status?: number; body: unknown } | 'lost';

const calls: Call[] = [];
let answers: Answer[] = [];

const unit = (id: string, name: string, status: string, kind?: string) => ({
  unit: id, name, status, seq: 1, ...(kind ? { error: { kind, retryable: false } } : {}),
});
const envelope = (chainState: string, trace: unknown[], data?: unknown, seq = 1) => ({ body: { chain: 'c', call: '1', seq, chainState, trace, ...(data ? { data } : {}) } });

beforeEach(() => {
  vi.useFakeTimers();
  calls.length = 0;
  vi.stubGlobal('fetch', async (path: string, init: RequestInit = {}) => {
    calls.push({ path, body: typeof init.body === 'string' ? JSON.parse(init.body) as Record<string, unknown> : null });
    const answer = answers.shift();
    if (answer === undefined || answer === 'lost') throw new TypeError('Failed to fetch');
    return new Response(JSON.stringify(answer.body), { status: answer.status ?? 200 });
  });
});
afterEach(() => { vi.unstubAllGlobals(); vi.useRealTimers(); });

/** 待つ間の時計を進めて、結果か例外の言葉を返す。 */
async function settle<T>(work: Promise<T>): Promise<T | string> {
  const settled = work.catch((error: unknown) => (error as Error).message);
  await vi.runAllTimersAsync();
  return settled;
}

describe('画面からのチェーン', () => {
  it('終わるまで続きを読み、死活確認が通ってから成功にする', async () => {
    answers = [envelope('pending', [unit('1', 'service-start', 'running')], undefined, 4), 'lost', { status: 503, body: {} }, envelope('succeeded', [unit('1', 'service-start', 'succeeded')], { changed: true }, 9)];
    expect(await settle(controlService('alpha', 'start'))).toMatchObject({ ok: true });
    const { ctx, action } = calls[0]!.body as { ctx: { chain: string; call: string; unitLimit: number }; action: string };
    expect(action).toBe('start');
    expect(ctx).toMatchObject({ call: '1', unitLimit: 256 });
    expect(ctx.chain).toMatch(/^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/);
    expect(calls.slice(1).map((call) => call.path)).toEqual(Array(3).fill(`/api/chains/${ctx.chain}/1?afterSeq=4`));
  });

  it('失敗した単位と理由を伝える', async () => {
    answers = [envelope('pending', [unit('1', 'service-start', 'running'), unit('1.1', 'build', 'running')]), envelope('failed', [unit('1.1', 'build', 'failed', 'build-failed'), unit('1', 'service-start', 'failed', 'child-failed')])];
    expect(await settle(controlService('alpha', 'start'))).toContain('build: ビルドに失敗しました');
  });

  it('チェーンを知らない本体の答えは、今までどおり読む', async () => {
    answers = [{ body: { ok: true, exit_code: 0, command: 'c', stdout: 'up', stderr: '' } }];
    expect(await settle(controlService('alpha', 'stop'))).toMatchObject({ stdout: 'up' });
    answers = [{ body: { ok: false, exit_code: 1, command: 'c', stdout: '', stderr: 'no port' } }];
    expect(await settle(controlService('alpha', 'stop'))).toContain('no port');
  });

  it('届いたか分からない要求は送り直さず、受け付けられたかを読む', async () => {
    answers = ['lost', envelope('succeeded', [unit('1', 'service-stop', 'succeeded')])];
    expect(await settle(controlService('alpha', 'stop'))).toMatchObject({ ok: true });
    answers = ['lost', { status: 404, body: { error: { code: 'CHAIN_NOT_FOUND' } } }];
    expect(await settle(controlService('alpha', 'stop'))).toContain('Failed to fetch');
    answers = ['lost', { body: '<!doctype html>' }];
    expect(await settle(controlService('alpha', 'stop'))).toContain('Failed to fetch');
    expect(calls.filter((call) => call.body !== null)).toHaveLength(3);
  });

  it('監督役が古い版なら、今までの形で頼み直す', async () => {
    answers = [envelope('failed', [unit('1', 'service-stop', 'failed', 'supervisor-outdated')]), { body: { ok: true, exit_code: 0, command: 'c', stdout: 'down', stderr: '' } }];
    expect(await settle(controlService('alpha', 'stop'))).toMatchObject({ stdout: 'down' });
    expect(calls[1]!.body).toEqual({ action: 'stop' });
  });

  it('断られた理由を伝える', async () => {
    answers = [{ status: 409, body: { error: { code: 'use_excubitor_target', message: 'not here', retryable: false } } }];
    expect(await settle(controlService('excubitor', 'stop'))).toContain('use_excubitor_target: not here');
  });

  it('まとめての起動は、一部が動かなくても結果を返す', async () => {
    const results = [{ code: 'a', ok: true, skipped: false, reason: null }, { code: 'b', ok: false, skipped: true, reason: 'not-ready' }];
    answers = [envelope('failed', [unit('1', 'launch-start', 'failed', 'some-not-started')], { results })];
    expect(await settle(launchStart(['a', 'b']))).toEqual({
      results: [{ code: 'a', ok: true, skipped: false, message: '' }, { code: 'b', ok: false, skipped: true, message: '起動の準備が足りません' }],
    });
    answers = [envelope('failed', [unit('1', 'launch-start', 'failed', 'launch-busy')])];
    expect(await settle(launchStart(['a']))).toContain('別のまとめての操作');
  });
});
