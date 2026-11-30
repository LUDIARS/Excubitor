/**
 * Vault の操作 (本社: 値と「使用する環境変数」の管理、拠点: 本社から受け取った値の控え)。
 *
 * 管理 API の平文は sharedEntries が選んだ共有項目だけ。サービス用の値は従来の注入・拠点配布経路を使う。
 */

import { createKeyStore, loadOrCreateDek, type KeyStore } from './keystore.js';
import { openValue, sealValue } from './vault-crypto.js';
import { ProjectVaults } from './project-vaults.js';
import { canWriteEntry, entryVisibility, sharedEntryCandidates, visibilityForEnv, type SharedVaultEntry, type VaultEntryView } from './vault-entry-view.js';
import { ENV_NAME_PATTERN, readVault, vaultDir, vaultFilePath, writeVault, type VaultDoc, type VaultVisibility } from './vault-store.js';

export interface VaultStatus {
  keystore: KeyStore['kind'];
  source_peer_id: string | null;
  entries: VaultEntryView[];
  bindings: Record<string, Array<{ name: string; present: boolean }>>;
  /** 拠点の上書き: サービス → 本社の値より優先する変数名 (値は entries)。 */
  overrides: Record<string, Array<{ name: string; present: boolean }>>;
  cached_services: Array<{ code: string; fetched_at: number }>;
  projects: Array<{ id: string; name: string; entries: VaultStatus['entries']; bindings: VaultStatus['bindings'] }>;
}

export interface ServiceVaultEnv {
  env: Record<string, string>;
  visibility: Record<string, VaultVisibility>;
  /** 紐付けてあるのに値が未登録の変数名。 */
  missing: string[];
}

export class VaultError extends Error {
  constructor(readonly code: 'invalid_name' | 'invalid_value' | 'invalid_service' | 'invalid_project' | 'secret_entry_exists' | 'shared_entry_exists', message: string) {
    super(message);
    this.name = 'VaultError';
  }
}

export interface VaultOptions {
  dir?: string;
  keyStore?: KeyStore;
  now?: () => number;
  /** Internal: project documents share the root DEK but authenticate their own scope. */
  projectId?: string;
}

const SERVICE_CODE_PATTERN = /^[A-Za-z0-9][A-Za-z0-9_.-]{0,127}$/;
const MAX_VALUE_BYTES = 64 * 1024;

export class Vault {
  private readonly dir: string;
  private readonly keyStore: KeyStore;
  private readonly now: () => number;
  private dek: Promise<Buffer> | null = null;
  private readonly projects: ProjectVaults | null;
  private readonly projectId: string | undefined;
  private readonly projectStores = new Map<string, Vault>();

  constructor(options: VaultOptions = {}) {
    this.dir = options.dir ?? vaultDir();
    this.keyStore = options.keyStore ?? createKeyStore(this.dir);
    this.now = options.now ?? Date.now;
    this.projectId = options.projectId;
    this.projects = options.projectId ? null : new ProjectVaults(this.dir);
  }

  /** Opening is read-only; register explicitly before writing a new project. */
  forProject(id: string): Vault {
    if (!this.projects) throw new Error('nested project Vaults are not supported');
    const existing = this.projectStores.get(id);
    if (existing) return existing;
    const store = new Vault({ dir: this.projects.directory(id), keyStore: this.keyStore, now: this.now, projectId: id });
    this.projectStores.set(id, store);
    return store;
  }

  registerProject(id: string, name = id): void {
    if (!this.projects) throw new Error('nested project Vaults are not supported');
    this.projects.register({ id, name });
  }

  setProjectBindings(id: string, code: string, names: readonly string[]): void {
    if (!this.projects?.list().some((p) => p.id === id)) throw new VaultError('invalid_project', 'unknown project Vault');
    if (names.length && this.projects.list().some((p) => p.id !== id && this.forProject(p.id).bindingsFor(code).length)) {
      throw new VaultError('invalid_project', 'service is already bound to another project Vault');
    }
    this.forProject(id).setBindings(code, names);
  }

  status(): VaultStatus {
    const doc = this.read();
    const usedBy = (name: string) => [...new Set([...Object.entries(doc.bindings), ...Object.entries(doc.overrides)]
      .filter(([, names]) => names.includes(name)).map(([code]) => code))].sort();
    const withPresence = (map: Record<string, string[]>) => Object.fromEntries(Object.entries(map).map(([code, names]) => [
      code,
      names.map((name) => ({ name, present: Object.hasOwn(doc.entries, name) })),
    ]));
    return {
      keystore: this.keyStore.kind,
      source_peer_id: doc.source_peer_id,
      entries: Object.entries(doc.entries)
        .map(([name, entry]) => ({ name, updated_at: entry.updated_at, used_by: usedBy(name), visibility: entryVisibility(entry) }))
        .sort((a, b) => a.name.localeCompare(b.name)),
      bindings: withPresence(doc.bindings),
      overrides: withPresence(doc.overrides),
      cached_services: Object.entries(doc.cache)
        .map(([code, cache]) => ({ code, fetched_at: cache.fetched_at }))
        .sort((a, b) => a.code.localeCompare(b.code)),
      projects: (this.projects?.list() ?? []).map((project) => {
        const status = this.forProject(project.id).status();
        return { ...project, entries: status.entries, bindings: status.bindings };
      }),
    };
  }

  async sharedEntries(name?: string): Promise<SharedVaultEntry[]> {
    if (name !== undefined) assertName(name);
    if (sharedEntryCandidates(this.read().entries, name).length === 0) return [];
    const key = await this.key();
    // Re-read after the last await so a concurrently unmarked value stays private.
    return sharedEntryCandidates(this.read().entries, name)
      .map(([entryName, entry]) => ({ name: entryName, value: openValue(key, this.aad(entryName), entry.sealed), updated_at: entry.updated_at }))
      .sort((a, b) => a.name.localeCompare(b.name));
  }

  async setEntry(name: string, value: string): Promise<void> {
    await this.writeEntry(name, value, 'secret');
  }

  async setSharedEntry(name: string, value: string): Promise<void> {
    await this.writeEntry(name, value, 'shared');
  }

  private async writeEntry(name: string, value: string, visibility: VaultVisibility): Promise<void> {
    assertName(name);
    if (typeof value !== 'string') throw new VaultError('invalid_value', 'value must be a string');
    if (Buffer.byteLength(value, 'utf8') > MAX_VALUE_BYTES) throw new VaultError('invalid_value', 'value is too large');
    assertWritableEntry(this.read(), name, visibility);
    const sealed = sealValue(await this.key(), this.aad(name), value);
    this.update((doc) => {
      assertWritableEntry(doc, name, visibility);
      doc.entries[name] = { sealed, updated_at: this.now(), visibility };
    });
  }

  setVisibility(name: string, visibility: VaultVisibility): VaultVisibility | undefined {
    assertName(name);
    const doc = this.read();
    const entry = getEntry(doc, name);
    if (!entry) return undefined;
    const previous = entryVisibility(entry);
    if (previous !== visibility) {
      doc.entries[name] = { ...entry, visibility, updated_at: this.now() };
      this.save(doc);
    }
    return previous;
  }

  /**
   * 複数件をまとめて取り込む (Infisical から)。Vault は変数名の名前空間が 1 つなので、
   * 既にある同名が別の値なら上書きせず conflicts で返す (別 project の同名で他サービスの値を壊さないため)。
   */
  async importEntries(
    values: Record<string, string>,
    options: { dryRun?: boolean } = {},
  ): Promise<{ imported: string[]; unchanged: string[]; conflicts: string[] }> {
    const names = Object.keys(values).sort();
    for (const name of names) assertName(name);
    // A dry run against a new project must not even create the root DEK.
    if (options.dryRun) {
      const doc = this.read();
      if (names.every((name) => !getEntry(doc, name))) return { imported: names, unchanged: [], conflicts: [] };
    }
    const key = await this.key();
    const doc = this.read();
    const imported: string[] = [];
    const unchanged: string[] = [];
    const conflicts: string[] = [];
    for (const name of names) {
      const existing = getEntry(doc, name);
      if (!existing) imported.push(name);
      else if (openValue(key, this.aad(name), existing.sealed) === values[name]) unchanged.push(name);
      else conflicts.push(name);
    }
    // dryRun は分類だけ返して書かない (一括移行の事前確認用)。
    if (options.dryRun || imported.length === 0) return { imported, unchanged, conflicts };
    for (const name of imported) doc.entries[name] = { sealed: sealValue(key, this.aad(name), values[name]!), updated_at: this.now(), visibility: 'secret' };
    this.save(doc);
    return { imported, unchanged, conflicts };
  }

  deleteEntry(name: string): boolean {
    return this.removeEntry(name);
  }

  deleteSharedEntry(name: string): boolean {
    assertName(name);
    return this.removeEntry(name, 'shared');
  }

  private removeEntry(name: string, visibility?: VaultVisibility): boolean {
    const doc = this.read();
    const entry = getEntry(doc, name);
    if (!entry || (visibility !== undefined && entryVisibility(entry) !== visibility)) return false;
    delete doc.entries[name];
    this.save(doc);
    return true;
  }

  setBindings(code: string, names: readonly string[]): void {
    if (!SERVICE_CODE_PATTERN.test(code)) throw new VaultError('invalid_service', 'invalid service code');
    for (const name of names) assertName(name);
    const unique = [...new Set(names)].sort();
    this.update((doc) => {
      if (unique.length === 0) delete doc.bindings[code];
      else doc.bindings[code] = unique;
    });
  }

  /** 拠点の上書き: 本社から受け取る値より優先する変数名 (空で外す)。 */
  setOverrides(code: string, names: readonly string[]): void {
    if (this.projectId) throw new Error('site overrides belong to the shared Vault');
    if (!SERVICE_CODE_PATTERN.test(code)) throw new VaultError('invalid_service', 'invalid service code');
    for (const name of names) assertName(name);
    const unique = [...new Set(names)].sort();
    this.update((doc) => {
      if (unique.length === 0) delete doc.overrides[code];
      else doc.overrides[code] = unique;
    });
  }

  /** 拠点の上書きの値。上書きが無ければ null。値が未登録の名前は missing に入る。 */
  async overrideEnvFor(code: string): Promise<ServiceVaultEnv | null> {
    const doc = this.read();
    const names = doc.overrides[code];
    if (!names || names.length === 0) return null;
    return this.open(doc, names);
  }

  bindingsFor(code: string): string[] {
    return this.read().bindings[code] ?? [];
  }

  setSourcePeer(peerId: string | null): void {
    this.update((doc) => { doc.source_peer_id = peerId; });
  }

  sourcePeerId(): string | null {
    return this.read().source_peer_id;
  }

  /** 本社: サービスに紐付けた変数の値。紐付けが無ければ null。 */
  async envFor(code: string): Promise<ServiceVaultEnv | null> {
    const shared = await this.ownEnvFor(code);
    const projects = (this.projects?.list() ?? []).filter((p) => this.forProject(p.id).bindingsFor(code).length > 0);
    if (projects.length > 1) throw new Error(`service ${code} is bound to multiple project Vaults`);
    const project = projects[0] ? await this.forProject(projects[0].id).ownEnvFor(code) : null;
    if (!project) return shared;
    // A missing project value must not silently fall back to a shared credential.
    const env = { ...shared?.env, ...project.env };
    for (const name of project.missing) delete env[name];
    const missing = [...new Set([...(shared?.missing ?? []).filter((name) => !Object.hasOwn(project.env, name)), ...project.missing])];
    const visibility = visibilityForEnv(Object.keys(env), { ...shared?.visibility, ...project.visibility });
    return { env, missing, visibility };
  }

  private async ownEnvFor(code: string): Promise<ServiceVaultEnv | null> {
    const doc = this.read();
    const names = doc.bindings[code];
    if (!names || names.length === 0) return null;
    return this.open(doc, names);
  }

  private async open(doc: VaultDoc, names: readonly string[]): Promise<ServiceVaultEnv> {
    const key = await this.key();
    const values: Array<[string, string]> = [];
    const classifications: Array<[string, VaultVisibility]> = [];
    const missing: string[] = [];
    for (const name of names) {
      const entry = getEntry(doc, name);
      if (!entry) {
        missing.push(name);
        continue;
      }
      values.push([name, openValue(key, this.aad(name), entry.sealed)]);
      classifications.push([name, entryVisibility(entry)]);
    }
    return { env: Object.fromEntries(values), missing, visibility: Object.fromEntries(classifications) };
  }

  /** Excubitor 自身が使う値 (サービスの紐付けを介さない)。未登録の名前は結果に含めない。 */
  async valuesOf(names: readonly string[]): Promise<Record<string, string>> {
    for (const name of names) assertName(name);
    const doc = this.read();
    const present = names.filter((name) => Object.hasOwn(doc.entries, name));
    if (present.length === 0) return {};
    const key = await this.key();
    return Object.fromEntries(present.map((name) => [name, openValue(key, this.aad(name), doc.entries[name]!.sealed)]));
  }

  /** 拠点: 本社から受け取った値を控える。 */
  async cacheEnv(code: string, env: Record<string, string>, visibility: Record<string, VaultVisibility> = {}): Promise<void> {
    const key = await this.key();
    const sealed = Object.fromEntries(Object.entries(env).map(([name, value]) => [name, sealValue(key, cacheAad(code, name), value)]));
    this.update((doc) => { doc.cache[code] = { env: sealed, fetched_at: this.now(), visibility: visibilityForEnv(Object.keys(env), visibility) }; });
  }

  async cachedEnv(code: string): Promise<{ env: Record<string, string>; fetched_at: number; visibility: Record<string, VaultVisibility> } | null> {
    const cached = this.read().cache[code];
    if (!cached) return null;
    const key = await this.key();
    return {
      env: Object.fromEntries(Object.entries(cached.env).map(([name, sealed]) => [name, openValue(key, cacheAad(code, name), sealed)])),
      fetched_at: cached.fetched_at,
      visibility: visibilityForEnv(Object.keys(cached.env), cached.visibility),
    };
  }

  /** 拠点: 控えを破棄する (失効・拒否時、または fallback 禁止サービス)。 */
  dropCachedEnv(code: string): void {
    if (!(code in this.read().cache)) return;
    this.update((doc) => { delete doc.cache[code]; });
  }

  private key(): Promise<Buffer> {
    this.dek ??= loadOrCreateDek(this.keyStore).catch((error: unknown) => {
      this.dek = null;
      throw error;
    });
    return this.dek;
  }

  private aad(name: string): string {
    return this.projectId ? JSON.stringify(['project', this.projectId, name]) : name;
  }

  private read(): VaultDoc {
    return readVault(vaultFilePath(this.dir));
  }

  private update(mutate: (doc: VaultDoc) => void): void {
    const doc = this.read();
    mutate(doc);
    this.save(doc);
  }

  private save(doc: VaultDoc): void {
    writeVault(doc, vaultFilePath(this.dir));
  }
}

function assertName(name: string): void {
  if (name === '__proto__' || !ENV_NAME_PATTERN.test(name)) throw new VaultError('invalid_name', `invalid environment variable name: ${name}`);
}

function getEntry(doc: VaultDoc, name: string): VaultDoc['entries'][string] | undefined {
  return Object.hasOwn(doc.entries, name) ? doc.entries[name] : undefined;
}

function assertWritableEntry(doc: VaultDoc, name: string, visibility: VaultVisibility): void {
  const existing = getEntry(doc, name);
  if (canWriteEntry(existing && entryVisibility(existing), visibility)) return;
  if (visibility === 'shared') throw new VaultError('secret_entry_exists', 'a secret entry already uses this name');
  throw new VaultError('shared_entry_exists', 'a shared entry already uses this name');
}

/** 控えは本社の値と取り違えないよう AAD にサービスコードを含める。 */
function cacheAad(code: string, name: string): string {
  return `cache:${code}:${name}`;
}

let shared: Vault | null = null;

/** プロセス内で共有する Vault (鍵の復号を 1 回にする)。 */
export function sharedVault(): Vault {
  shared ??= new Vault();
  return shared;
}
