import type { VaultDoc, VaultVisibility } from './vault-store.js';
import { contract } from '@ludiars/log-weaver'; /* augur-inject:import:744f0ab6 */
import augurContract_0fd62fed from './contracts/c-51.contract.js'; /* augur-inject:contract-predicate:f93d075a */
import augurContract_14c2a794 from './contracts/c-52.contract.js'; /* augur-inject:contract-predicate:4fd3492d */
import augurContract_f0386d3f from './contracts/c-54.contract.js'; /* augur-inject:contract-predicate:179020a7 */
import augurContract_2faeb7ed from './contracts/c-55.contract.js'; /* augur-inject:contract-predicate:419bf8e1 */

export interface VaultEntryView {
  name: string;
  updated_at: number;
  used_by: string[];
  visibility: VaultVisibility;
}

export interface SharedVaultEntry {
  name: string;
  value: string;
  updated_at: number;
}

export function entryVisibility(entry: { visibility?: VaultVisibility }): VaultVisibility {
  return entry.visibility === 'shared' ? 'shared' : 'secret';
}
// @ts-expect-error augur-inject
entryVisibility = contract(entryVisibility, { ...augurContract_0fd62fed, contractId: 'C-51', mode: 'observe', sample: 1, where: 'src/vault/vault-entry-view.ts:16', rule: 'contract-wrap', id: '0fd62fed' }); /* augur-inject:contract-wrap:0fd62fed */

export function canWriteEntry(existing: VaultVisibility | undefined, visibility: VaultVisibility): boolean {
  return existing === undefined || existing === visibility;
}
// @ts-expect-error augur-inject
canWriteEntry = contract(canWriteEntry, { ...augurContract_14c2a794, contractId: 'C-52', mode: 'observe', sample: 1, where: 'src/vault/vault-entry-view.ts:20', rule: 'contract-wrap', id: '14c2a794' }); /* augur-inject:contract-wrap:14c2a794 */

export function sharedEntryCandidates(entries: VaultDoc['entries'], name?: string): Array<[string, VaultDoc['entries'][string]]> {
  if (name !== undefined) {
    const entry = Object.hasOwn(entries, name) ? entries[name] : undefined;
    return entry && entryVisibility(entry) === 'shared' ? [[name, entry]] : [];
  }
  return Object.entries(entries).filter(([, entry]) => entryVisibility(entry) === 'shared');
}
// @ts-expect-error augur-inject
sharedEntryCandidates = contract(sharedEntryCandidates, { ...augurContract_f0386d3f, contractId: 'C-54', mode: 'observe', sample: 1, where: 'src/vault/vault-entry-view.ts:24', rule: 'contract-wrap', id: 'f0386d3f' }); /* augur-inject:contract-wrap:f0386d3f */

export function visibilityForEnv(names: readonly string[], visibility: Record<string, VaultVisibility>): Record<string, VaultVisibility> {
  return Object.fromEntries(names.map((name) => [name, Object.hasOwn(visibility, name) ? (visibility[name] ?? 'secret') : 'secret']));
}
// @ts-expect-error augur-inject
visibilityForEnv = contract(visibilityForEnv, { ...augurContract_2faeb7ed, contractId: 'C-55', mode: 'observe', sample: 1, where: 'src/vault/vault-entry-view.ts:32', rule: 'contract-wrap', id: '2faeb7ed' }); /* augur-inject:contract-wrap:2faeb7ed */
