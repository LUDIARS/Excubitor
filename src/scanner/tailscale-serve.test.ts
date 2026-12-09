import { describe, expect, it, vi } from 'vitest';
import {
  isTailscaleAddress,
  isTailscaleServeBinding,
  listenersForService,
  usesTailscaleServe,
} from './tailscale-serve.js';
import { clearDeclaredPort } from '../process/port-guard.js';
import type { PortListener } from './ports.js';

const tailscaled = (address: string) => ({ address, pid: 7532, processName: 'tailscaled.exe' });

/** 2026-12-09 figmentum-audio-web: tailscale serve --tcp 17861 → 127.0.0.1:17861。 */
const serveOnly: PortListener = {
  port: 17861,
  pids: [7532],
  processNames: ['tailscaled.exe'],
  bindings: [tailscaled('100.64.0.10'), tailscaled('fd7a:115c:a1e0::10')],
};

const flagged = { code: 'figmentum-audio-web', tailscale_serve: true };
const plain = { code: 'figmentum-audio-web' };

describe('isTailscaleAddress', () => {
  it.each(['100.64.0.1', '100.64.0.10', '100.127.255.255', 'fd7a:115c:a1e0::10', '[fd7a:115c:a1e0::1]', 'FD7A:115C:A1E0::1%12'])(
    '%s は Tailscale', (address) => expect(isTailscaleAddress(address)).toBe(true),
  );
  it.each(['127.0.0.1', '0.0.0.0', '::', '::1', '*', '100.63.255.255', '100.128.0.1', '192.168.1.10', 'fd7a:115c:a1e1::1'])(
    '%s は Tailscale ではない', (address) => expect(isTailscaleAddress(address)).toBe(false),
  );
});

describe('isTailscaleServeBinding', () => {
  it('tailscaled が Tailscale のアドレスで持つ待ち受けだけを転送とみなす', () => {
    expect(isTailscaleServeBinding(tailscaled('100.64.0.10'))).toBe(true);
    expect(isTailscaleServeBinding({ address: '100.64.0.10', pid: 7, processName: 'tailscaled' })).toBe(true);
    // tailscaled でも loopback / 全アドレスは転送ではなく本当の占有。
    expect(isTailscaleServeBinding(tailscaled('127.0.0.1'))).toBe(false);
    expect(isTailscaleServeBinding(tailscaled('0.0.0.0'))).toBe(false);
    // Tailscale のアドレスでも tailscaled 以外 (FG_LISTEN_HOSTS で bind したサービス等) は外さない。
    expect(isTailscaleServeBinding({ address: '100.64.0.10', pid: 900, processName: 'node.exe' })).toBe(false);
    // 名前が引けない待ち受けは判定できないので外さない (fail-closed)。
    expect(isTailscaleServeBinding({ address: '100.64.0.10', pid: 7532 })).toBe(false);
  });
});

describe('usesTailscaleServe', () => {
  it('true のときだけ有効 (catalog / DB の catalog_snapshot 文字列とも)', () => {
    expect(usesTailscaleServe(flagged)).toBe(true);
    expect(usesTailscaleServe(JSON.stringify(flagged))).toBe(true);
    expect(usesTailscaleServe(plain)).toBe(false);
    expect(usesTailscaleServe({ tailscale_serve: 'true' })).toBe(false);
    expect(usesTailscaleServe('{broken')).toBe(false);
    expect(usesTailscaleServe(null)).toBe(false);
  });
});

describe('listenersForService', () => {
  it('フラグの無いサービスには何もしない (従来どおり tailscaled も占有)', () => {
    expect(listenersForService(plain, [serveOnly])).toEqual([serveOnly]);
  });

  it('フラグ付きサービスでは転送だけのポートを空きとみなす', () => {
    expect(listenersForService(flagged, [serveOnly])).toEqual([]);
  });

  it('転送と並んでサービス自身が loopback で待ち受けていれば、それだけを残す', () => {
    const both: PortListener = {
      ...serveOnly,
      pids: [7532, 900],
      processNames: ['tailscaled.exe', 'node.exe'],
      bindings: [...serveOnly.bindings!, { address: '127.0.0.1', pid: 900, processName: 'node.exe' }],
    };
    expect(listenersForService(flagged, [both])).toEqual([{
      port: 17861,
      pids: [900],
      processNames: ['node.exe'],
      bindings: [{ address: '127.0.0.1', pid: 900, processName: 'node.exe' }],
    }]);
  });

  it('tailscaled が loopback でも持っていれば占有として残す', () => {
    const loopback: PortListener = { ...serveOnly, bindings: [...serveOnly.bindings!, tailscaled('127.0.0.1')] };
    expect(listenersForService(flagged, [loopback])).toEqual([{
      ...serveOnly,
      bindings: [tailscaled('127.0.0.1')],
    }]);
  });

  it('内訳 (bindings) の無いリスナーは判定できないのでそのまま残す', () => {
    const opaque = { port: 17861, pids: [7532] };
    expect(listenersForService(flagged, [opaque])).toEqual([opaque]);
  });
});

describe('起動前ガードとの組み合わせ', () => {
  it('フラグ付きサービスでは tailscaled を止めにいかない', async () => {
    const kill = vi.fn();
    const result = await clearDeclaredPort('figmentum-audio-web', 17861, undefined, {
      kill,
      listeners: async () => listenersForService(flagged, [serveOnly]),
    });
    expect(result).toEqual({ kind: 'free' });
    expect(kill).not.toHaveBeenCalled();
  });

  it('フラグが無ければ従来どおり止めにいく', async () => {
    const kill = vi.fn().mockResolvedValue(undefined);
    await expect(clearDeclaredPort('figmentum-audio-web', 17861, undefined, {
      kill,
      listeners: async () => listenersForService(plain, [serveOnly]),
      sleep: async () => {},
      timeoutMs: 1,
    })).rejects.toThrow(/still held by pid 7532/);
    expect(kill).toHaveBeenCalledWith(7532);
  });
});
