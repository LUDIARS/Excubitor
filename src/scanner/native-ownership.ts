/**
 * runtime native の所有権の確かめ (native/src/process/native_exec.hpp と対)。
 *
 * 監督役は起動した pid・OS の生成時刻・実行ファイルのパスを service_instances に残す。死活確認では、
 * 宣言した port を LISTEN している pid が記録した pid と一致することも確かめる。別のプロセスが
 * 同じ port を持っていれば (pid の再利用や、Excubitor の外で起動した別の実体)、その port の応答は
 * このサービスの生存とみなさない。記録した pid が無い (管理外の) サービスは今までどおり port で判定する。
 */
import { sql } from 'drizzle-orm';
import { db } from '../db/client.js';
import type { Catalog, Service } from '../catalog/loader.js';
import { managedPortsForService } from '../catalog/ports.js';
import type { ServiceHealthResult } from './health.js';
import { listListeners, type PortListener } from './ports.js';

/** pid 照合の対象: runtime native で port を宣言しているサービス。 */
export function needsOwnershipCheck(svc: Service): boolean {
  return svc.runtime === 'native' && managedPortsForService(svc).length > 0;
}

/**
 * 1 サービス分の判定 (pure)。 ok の結果だけを見直し、宣言 port の LISTEN pid に記録した pid が
 * 無ければ失敗にする。 LISTEN が見えない・記録が無いときは元の結果のまま。
 */
export function verifyNativeOwnership(
  svc: Service,
  result: ServiceHealthResult,
  listeners: readonly PortListener[] | null,
  recordedPid: number | null,
): ServiceHealthResult {
  if (!result.ok || !needsOwnershipCheck(svc) || recordedPid == null || listeners == null) return result;
  const ports = new Set(managedPortsForService(svc).map((p) => p.port));
  const holders = [...new Set(listeners.filter((l) => ports.has(l.port)).flatMap((l) => l.pids))];
  if (holders.length === 0 || holders.includes(recordedPid)) return result;
  return {
    ok: false,
    reason: 'failed',
    detail: `declared port is held by pid ${holders.join(',')}, not the recorded pid ${recordedPid}`,
  };
}

function recordedPids(codes: readonly string[]): Map<string, number> {
  const out = new Map<string, number>();
  for (const code of codes) {
    const row = db().get(sql`
      SELECT si.pid AS pid
      FROM service_instances si
      JOIN services s ON s.id = si.service_id
      WHERE s.code = ${code} AND si.pid IS NOT NULL AND si.state IN ('running', 'pending')
      LIMIT 1
    `) as { pid: number | null } | undefined;
    if (row?.pid != null) out.set(code, row.pid);
  }
  return out;
}

/** 死活確認の 1 周の結果に所有権の判定をかける。 対象が無ければ LISTEN の列挙も DB も読まない。 */
export async function applyNativeOwnership(
  catalog: Catalog,
  results: Map<string, ServiceHealthResult>,
): Promise<Map<string, ServiceHealthResult>> {
  const targets = catalog.services.filter((svc) => needsOwnershipCheck(svc) && results.get(svc.code)?.ok);
  if (targets.length === 0) return results;
  let listeners: PortListener[] | null = null;
  try {
    listeners = await listListeners();
  } catch {
    listeners = null;
  }
  const pids = recordedPids(targets.map((svc) => svc.code));
  for (const svc of targets) {
    results.set(svc.code, verifyNativeOwnership(svc, results.get(svc.code)!, listeners, pids.get(svc.code) ?? null));
  }
  return results;
}
