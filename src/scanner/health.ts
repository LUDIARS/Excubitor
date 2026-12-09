import { Socket } from 'node:net';
import { execCapture } from '../shared/exec.js';
import { managedPortsForService } from '../catalog/ports.js';
import type { Catalog, Service } from '../catalog/loader.js';
import { listListeningPortSets } from './ports.js';
import { usesTailscaleServe } from './tailscale-serve.js';
import { listHostProcessImages, matchProcesses } from './host-process.js';
import { extractReportedVersion } from './health-body.js';
import { mapWithLimit } from '../shared/map-limit.js';

/** probe の同時実行数の既定値 (catalog の monitor.probe_concurrency が無いとき)。 */
export const DEFAULT_PROBE_CONCURRENCY = 8;

/** @implements SPEC-SERVICE-RUNTIME-VERSION */

export interface ServiceHealthResult {
  ok: boolean;
  reason: 'http' | 'tcp' | 'cmd' | 'process' | 'port' | 'not_configured' | 'failed';
  detail?: string;
  /**
   * health ボディの `version` (AIFormat `RULE_SRE.md` §2)。 http probe でのみ取れる。
   * 名乗っていない / 読めなかったときは null。 ディスク上の版との突き合わせに使う
   * (scanner/version-reconcile.ts)。
   */
  reportedVersion?: string | null;
}

/**
 * 1 回の死活確認で全サービスが共有する OS 観測。 要る種類だけ取る:
 * port 判定のサービスが無ければ netstat を起動せず、 process 判定のサービスが無ければ
 * プロセス一覧も引かない。 取らなかった項目は null。
 */
export interface HealthSnapshot {
  listeningPorts: ReadonlySet<number> | null;
  /** Tailscale のアドレス以外で LISTEN している port (tailscale serve の特例サービス用)。 */
  listeningPortsOutsideTailscale?: ReadonlySet<number> | null;
  hostImages: Set<string> | null;
}

export async function readHealthSnapshot(services: readonly Service[]): Promise<HealthSnapshot> {
  const needPorts = services.some(usesPortHealth);
  const needImages = services.some((svc) => svc.health?.type === 'process' && !!svc.process_match);
  const [portSets, hostImages] = await Promise.all([
    needPorts ? listListeningPortSets() : Promise.resolve(null),
    needImages ? listHostProcessImages() : Promise.resolve(null),
  ]);
  return {
    listeningPorts: portSets?.all ?? null,
    listeningPortsOutsideTailscale: portSets?.outsideTailscale ?? null,
    hostImages,
  };
}

/**
 * port 死活に使う LISTEN 集合。 tailscale serve の特例サービスでは tailnet 側の
 * 転送用待ち受けを生存とみなさない (サービスが落ちていても tailscaled は待ち受け続ける)。
 */
async function listeningPortsFor(svc: Service, snapshot?: HealthSnapshot): Promise<ReadonlySet<number>> {
  const special = usesTailscaleServe(svc);
  const cached = special ? snapshot?.listeningPortsOutsideTailscale : snapshot?.listeningPorts;
  if (cached) return cached;
  const sets = await listListeningPortSets();
  return special ? sets.outsideTailscale : sets.all;
}

/** http / tcp / cmd / process のどれでもないサービスは宣言 port の LISTEN で判定する。 */
function usesPortHealth(svc: Service): boolean {
  const type = svc.health?.type;
  return type !== 'http' && type !== 'tcp' && type !== 'cmd' && type !== 'process';
}

export async function probeServiceHealth(
  svc: Service,
  snapshot?: HealthSnapshot,
  timeoutMs = 1000,
): Promise<ServiceHealthResult> {
  const health = svc.health;
  if (health?.type === 'http') {
    if (!health.url) return { ok: false, reason: 'failed', detail: 'http health url missing' };
    try {
      const res = await fetch(health.url, { signal: AbortSignal.timeout(timeoutMs) });
      // 版の読み取りは死活判定に影響させない (失敗しても null になるだけ)。
      // 成否にかかわらず probe が所有する body を消費または cancel して接続を解放する。
      const parsedVersion = await extractReportedVersion(res);
      return {
        ok: res.ok,
        reason: res.ok ? 'http' : 'failed',
        detail: `HTTP ${res.status}`,
        reportedVersion: res.ok ? parsedVersion : null,
      };
    } catch (err) {
      return { ok: false, reason: 'failed', detail: (err as Error).message };
    }
  }

  if (health?.type === 'tcp') {
    const port = primaryHealthPort(svc);
    if (port == null) return { ok: false, reason: 'failed', detail: 'tcp health port missing' };
    const ok = await probeTcp(port, timeoutMs);
    return { ok, reason: ok ? 'tcp' : 'failed', detail: `localhost:${port}` };
  }

  if (health?.type === 'cmd') {
    if (!health.command) return { ok: false, reason: 'failed', detail: 'health.command is required for cmd health' };
    const r = await execCapture(health.command, health.args, svc.cwd ?? process.cwd(), timeoutMs);
    return { ok: r.ok, reason: r.ok ? 'cmd' : 'failed', detail: r.ok ? 'exit 0' : r.stderr.slice(-200) };
  }

  if (health?.type === 'process') {
    if (!svc.process_match) return { ok: false, reason: 'not_configured', detail: 'process_match missing' };
    const images = snapshot?.hostImages ?? await listHostProcessImages();
    if (images == null) return { ok: false, reason: 'failed', detail: 'host process listing unavailable' };
    const alive = matchProcesses([svc], images).has(svc.code);
    return { ok: alive, reason: alive ? 'process' : 'failed', detail: svc.process_match };
  }

  const listening = await listeningPortsFor(svc, snapshot);
  const ports = managedPortsForService(svc);
  const alivePort = ports.find((p) => listening.has(p.port));
  if (alivePort) {
    return { ok: true, reason: 'port', detail: `${alivePort.role}:${alivePort.port}` };
  }
  if (ports.length > 0) {
    return { ok: false, reason: 'failed', detail: `no configured port listening (${ports.map((p) => p.port).join(',')})` };
  }
  return { ok: false, reason: 'not_configured' };
}

export async function serviceHealthResults(
  catalog: Catalog,
  concurrency = catalog.monitor?.probe_concurrency ?? DEFAULT_PROBE_CONCURRENCY,
): Promise<Map<string, ServiceHealthResult>> {
  const snapshot = await readHealthSnapshot(catalog.services);
  const entries = await mapWithLimit(catalog.services, concurrency, async (svc) => {
    const result = await probeServiceHealth(svc, snapshot);
    return [svc.code, result] as const;
  });
  return new Map(entries);
}

export async function healthyServiceCodes(catalog: Catalog): Promise<Map<string, ServiceHealthResult>> {
  const results = await serviceHealthResults(catalog);
  return new Map([...results].filter(([, result]) => result.ok));
}

function primaryHealthPort(svc: Service): number | null {
  return svc.port ?? managedPortsForService(svc)[0]?.port ?? null;
}

function probeTcp(port: number, timeoutMs: number): Promise<boolean> {
  return new Promise((resolve) => {
    const socket = new Socket();
    let settled = false;
    const finish = (ok: boolean) => {
      if (settled) return;
      settled = true;
      socket.destroy();
      resolve(ok);
    };
    socket.setTimeout(timeoutMs);
    socket.once('connect', () => finish(true));
    socket.once('timeout', () => finish(false));
    socket.once('error', () => finish(false));
    socket.connect(port, '127.0.0.1');
  });
}
