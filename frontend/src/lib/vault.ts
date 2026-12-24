/** Vault 管理 API のクライアント。共有値は shared API で取得する。 */
import { EMPTY_JSON_BODY } from './json-request';


export type VaultVisibility = 'secret' | 'shared';
export interface SharedVaultEntry { name: string; value: string; updated_at: number }

export interface VaultStatus {
  keystore: 'dpapi' | 'file';
  source_peer_id: string | null;
  entries: Array<{ name: string; updated_at: number; used_by: string[]; visibility: VaultVisibility }>;
  bindings: Record<string, Array<{ name: string; present: boolean }>>;
  overrides: Record<string, Array<{ name: string; present: boolean }>>;
  cached_services: Array<{ code: string; fetched_at: number }>;
  projects: Array<{ id: string; name: string; entries: VaultStatus['entries']; bindings: VaultStatus['bindings'] }>;
}

async function send<T>(method: string, path: string, body?: unknown): Promise<T> {
  const res = await fetch(path, {
    method,
    ...(method === 'GET' ? {} : EMPTY_JSON_BODY),
    ...(body === undefined ? {} : { body: JSON.stringify(body) }),
  });
  const data = await res.json().catch(() => null) as { error?: string; message?: string } | null;
  if (!res.ok) throw new Error(data?.message ?? data?.error ?? `HTTP ${res.status}`);
  return data as T;
}

export const fetchVaultStatus = () => send<VaultStatus>('GET', '/api/v1/vault');
const scopeQuery = (project?: string) => project ? `?project=${encodeURIComponent(project)}` : '';
export const saveVaultProject = (id: string, name: string) =>
  send<{ ok: true }>('PUT', `/api/v1/vault/projects/${encodeURIComponent(id)}`, { name });
export const saveVaultEntry = (name: string, value: string, project?: string) =>
  send<{ ok: true }>('PUT', `/api/v1/vault/entries/${encodeURIComponent(name)}${scopeQuery(project)}`, { value });
export const fetchVaultShared = (project?: string) =>
  send<{ entries: SharedVaultEntry[] }>('GET', `/api/v1/vault/shared${scopeQuery(project)}`);
export const saveSharedVaultEntry = (name: string, value: string, project?: string) =>
  send<{ ok: true }>('PUT', `/api/v1/vault/shared/${encodeURIComponent(name)}${scopeQuery(project)}`, { value });
export const saveVaultVisibility = (name: string, visibility: VaultVisibility, project?: string) =>
  send<{ ok: true }>('PUT', `/api/v1/vault/entries/${encodeURIComponent(name)}/visibility${scopeQuery(project)}`, { visibility });
export const deleteVaultEntry = (name: string, project?: string) =>
  send<{ ok: true }>('DELETE', `/api/v1/vault/entries/${encodeURIComponent(name)}${scopeQuery(project)}`);
export const saveVaultBindings = (code: string, names: string[], project?: string) =>
  send<{ ok: true }>('PUT', `/api/v1/vault/bindings/${encodeURIComponent(code)}${scopeQuery(project)}`, { names });
export const saveVaultOverrides = (code: string, names: string[]) =>
  send<{ ok: true }>('PUT', `/api/v1/vault/overrides/${encodeURIComponent(code)}`, { names });
export const saveVaultSource = (peerId: string | null) =>
  send<{ ok: true }>('PUT', '/api/v1/vault/source', { peer_id: peerId });
