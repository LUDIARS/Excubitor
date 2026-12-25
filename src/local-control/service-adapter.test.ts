import { beforeEach, describe, expect, it, vi } from 'vitest';
import type { Service } from '../catalog/loader.js';

const mocks = vi.hoisted(() => ({ requestLocalControl: vi.fn() }));
vi.mock('./client.js', () => ({ requestLocalControl: mocks.requestLocalControl }));

import { controlServiceViaLocalTool } from './service-adapter.js';

const service = { code: 'web', name: 'Web' } as Service;
const value = { ok: true, stdout: 'back', stderr: '', exit_code: 0, command: 'c' };
const completed = { ok: true, state: 'completed', payload: { kind: 'control-result', value } };
const request = { target: { kind: 'service', code: 'web' }, action: 'restart', actor: 'me' };

describe('controlServiceViaLocalTool', () => {
  beforeEach(() => { mocks.requestLocalControl.mockReset(); });

  it('says that the caller has built only when it has', async () => {
    mocks.requestLocalControl.mockResolvedValue(completed);
    await controlServiceViaLocalTool(service, 'restart', 'me');
    await controlServiceViaLocalTool(service, 'restart', 'me', 'never');
    expect(mocks.requestLocalControl.mock.calls).toEqual([[request], [{ ...request, parameters: { build: 'never' } }]]);
  });

  it('asks a supervisor that does not know build once more, without it', async () => {
    mocks.requestLocalControl
      .mockResolvedValueOnce({ ok: false, state: 'failed', error: { code: 'INVALID_REQUEST', message: 'Unrecognized key(s)' } })
      .mockResolvedValueOnce(completed);
    await expect(controlServiceViaLocalTool(service, 'restart', 'me', 'never')).resolves.toEqual(value);
    expect(mocks.requestLocalControl.mock.calls[1]).toEqual([request]);
  });

  it('does not ask again when the restart itself failed', async () => {
    mocks.requestLocalControl.mockResolvedValue({ ok: false, state: 'failed', error: { code: 'CONTROL_FAILED', message: 'no' }, payload: { kind: 'control-result', value: { ...value, ok: false } } });
    await controlServiceViaLocalTool(service, 'restart', 'me', 'never');
    expect(mocks.requestLocalControl).toHaveBeenCalledTimes(1);
  });
});
