import { contract } from '@ludiars/log-weaver'; /* augur-inject:import:1eceba1f */
import augurContract_8ced5c6d from './dispatch-policy.contract.js'; /* augur-inject:contract-predicate:c1c57d91 */
export interface DispatchReceipt {
  peerId: string;
  digest: string;
}

type DispatchPlan =
  | { kind: 'submit' | 'reconcile'; peerId: string }
  | { kind: 'failed'; reason: string };

/** @implements SPEC-REVISOR-OS-BUILD C-48 */
export function planBuildDispatch(os: string, expiresAt: number, now: number, peerId: string | null,
  receipt: DispatchReceipt | null, digest: string): DispatchPlan {
  if (receipt) {
    return receipt.digest === digest
      ? { kind: 'reconcile', peerId: receipt.peerId }
      : { kind: 'failed', reason: 'request_identity_conflict' };
  }
  if (expiresAt <= now) return { kind: 'failed', reason: 'request_expired' };
  if (os === 'linux') return { kind: 'failed', reason: 'codex_cloud_transport_unavailable' };
  if (os !== 'macos') return { kind: 'failed', reason: 'unsupported_os' };
  return peerId ? { kind: 'submit', peerId } : { kind: 'failed', reason: 'macos_peer_not_configured' };
}
// @ts-expect-error augur-inject
planBuildDispatch = contract(planBuildDispatch, { ...augurContract_8ced5c6d, contractId: 'C-48', mode: 'observe', sample: 1, where: 'src/revisor-build/dispatch-policy.ts:11', rule: 'contract-wrap', id: '8ced5c6d' }); /* augur-inject:contract-wrap:8ced5c6d */
