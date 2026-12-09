/**
 * Tailscale serve の TCP 転送を、 宣言ポートの占有から外す特例。
 *
 * SRP: 「サービスから見たリスナー」から tailscaled の転送用待ち受けを除くことだけ。
 * リスナー列挙は scanner/ports.ts、 停止・採用・表示はそれぞれの呼び出し側が持つ。
 *
 * なぜ必要か: `tailscale serve --tcp <port> tcp://127.0.0.1:<port>` は、 tailscaled が
 * tailnet 側のアドレス (100.x / fd7a:115c:a1e0::) で同じポート番号を待ち受け、
 * loopback のサービスへ転送する。 サービス自身の 127.0.0.1:<port> とは衝突しない。
 * ところがポート番号だけで占有を見ると tailscaled が「取りこぼした旧インスタンス」に見え、
 * 起動前ガードが tailscaled を止めにいき (止められなければ起動失敗)、 reconcile が
 * tailscaled をサービスの実体として採用し得る (2026-12-09 figmentum-audio-web)。
 *
 * 方針 (2026-12-09 裁定): 転送は特例なので、 catalog で `tailscale_serve: true` を
 * 付けたサービスに限って外す。 外すのは「tailscaled が Tailscale のアドレスで持つ待ち受け」
 * だけで、 tailscaled が loopback / 全アドレスで持つ待ち受けや、 名前の分からない
 * 待ち受けは従来どおり占有として扱う (fail-closed)。
 */

import type { PortBinding, PortListener } from './ports.js';

const TAILSCALED = /^tailscaled(?:\.exe)?$/i;
/** Tailscale の IPv6 ULA (fd7a:115c:a1e0::/48)。 3 ヘクステットとも非 0 なので省略形にならない。 */
const TAILSCALE_V6_PREFIX = 'fd7a:115c:a1e0:';

/** Tailscale が割り当てるアドレス (IPv4 100.64.0.0/10 / IPv6 fd7a:115c:a1e0::/48) か。 */
export function isTailscaleAddress(address: string): boolean {
  const bare = address.replace(/^\[|\]$/g, '').replace(/%.*$/, '').toLowerCase();
  if (bare.startsWith(TAILSCALE_V6_PREFIX)) return true;
  const parts = bare.split('.');
  if (parts.length !== 4 || !parts.every((p) => /^\d{1,3}$/.test(p) && Number(p) <= 255)) return false;
  const [a, b] = parts.map(Number) as [number, number];
  return a === 100 && b >= 64 && b <= 127;
}

/** tailscaled が Tailscale のアドレスで持つ待ち受け (= serve の転送) か。 */
export function isTailscaleServeBinding(binding: PortBinding): boolean {
  return !!binding.processName
    && TAILSCALED.test(binding.processName)
    && isTailscaleAddress(binding.address);
}

/** catalog (または DB の catalog_snapshot) がこの特例を明示しているか。 true 以外は無効。 */
export function usesTailscaleServe(service: unknown): boolean {
  let value = service;
  if (typeof value === 'string') {
    try { value = JSON.parse(value) as unknown; } catch { return false; }
  }
  return value !== null
    && typeof value === 'object'
    && (value as { tailscale_serve?: unknown }).tailscale_serve === true;
}

/**
 * サービスから見たリスナー一覧。 特例のサービスでは tailscaled の転送用待ち受けを除き、
 * 残りの待ち受けから pid / プロセス名を組み直す。 待ち受けの内訳 (bindings) を持たない
 * リスナーは判定できないので、 そのまま占有として残す。
 */
export function listenersForService<T extends Pick<PortListener, 'port' | 'pids'> & Partial<PortListener>>(
  service: unknown,
  listeners: readonly T[],
): T[] {
  if (!usesTailscaleServe(service)) return [...listeners];
  const out: T[] = [];
  for (const listener of listeners) {
    const bindings = listener.bindings;
    if (!bindings || !bindings.some(isTailscaleServeBinding)) {
      out.push(listener);
      continue;
    }
    const kept = bindings.filter((binding) => !isTailscaleServeBinding(binding));
    if (kept.length === 0) continue;
    const pids = [...new Set(kept.map((binding) => binding.pid).filter((pid) => pid > 0))];
    const processNames = [...new Set(kept.map((binding) => binding.processName).filter((n): n is string => !!n))];
    out.push({ ...listener, pids, processNames, bindings: kept });
  }
  return out;
}
