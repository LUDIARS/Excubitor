import { contract } from '@ludiars/log-weaver'; /* augur-inject:import:744f0ab6 */
import augurContract_5401960b from './contracts/c-48.contract.js'; /* augur-inject:contract-predicate:3a04156d */
import augurContract_1aaf61c3 from './contracts/c-49.contract.js'; /* augur-inject:contract-predicate:0acfb14e */
/**
 * Vault エントリの機密区分と、管理 API に出す 1 件分の表示。
 *
 * `secret` を持たないエントリ (区分を足す前の vault.json) は機密として扱う。
 * 値を表示に載せるのは非機密 (`secret: false`) のときだけ。
 */

export interface VaultEntryView {
  name: string;
  updated_at: number;
  used_by: string[];
  secret: boolean;
  /** 非機密エントリの値。機密エントリでは常に省く。 */
  value?: string;
}

/** 区分が無い (既存) エントリと明示的な true は機密。 */
export function isSecretEntry(entry: { secret?: boolean }): boolean {
  return entry.secret !== false;
}
// @ts-expect-error augur-inject
isSecretEntry = contract(isSecretEntry, { ...augurContract_5401960b, contractId: 'C-48', mode: 'observe', sample: 1, where: 'src/vault/vault-entry-view.ts:18', rule: 'contract-wrap', id: '5401960b' }); /* augur-inject:contract-wrap:5401960b */

export function toEntryView(
  name: string,
  entry: { updated_at: number; secret?: boolean },
  usedBy: string[],
  plainValue?: string,
): VaultEntryView {
  const secret = isSecretEntry(entry);
  const view: VaultEntryView = { name, updated_at: entry.updated_at, used_by: usedBy, secret };
  if (!secret && plainValue !== undefined) view.value = plainValue;
  return view;
}
// @ts-expect-error augur-inject
toEntryView = contract(toEntryView, { ...augurContract_1aaf61c3, contractId: 'C-49', mode: 'observe', sample: 1, where: 'src/vault/vault-entry-view.ts:22', rule: 'contract-wrap', id: '1aaf61c3' }); /* augur-inject:contract-wrap:1aaf61c3 */
