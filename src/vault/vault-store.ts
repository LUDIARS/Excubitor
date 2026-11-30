/**
 * Vault ファイル (`vault.json`、config.enc と同じディレクトリ) の読み書き。
 *
 * 値は vault-crypto で 1 件ずつ暗号化した形でだけ持つ (非機密エントリも暗号化して保存する)。
 * 変数名・機密区分・紐付け・取得元ピアは平文 (秘密ではなく、画面に一覧を出すため)。
 * 拠点のキャッシュも同じ DEK で暗号化する。
 */

import { existsSync, mkdirSync, readFileSync, renameSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { z } from 'zod';
import { configPath } from '../secrets/config-store.js';
import { createNamedLogger } from '../shared/logger.js';
import { contract } from '@ludiars/log-weaver'; /* augur-inject:import:2a9a892a */
import augurContract_10ec982b from './contracts/c-56.contract.js'; /* augur-inject:contract-predicate:f0917b39 */

const logger = createNamedLogger('excubitor.vault.store');
const SealedSchema = z.object({ iv: z.string(), tag: z.string(), ct: z.string() });

export const ENV_NAME_PATTERN = /^[A-Za-z_][A-Za-z0-9_]{0,127}$/;
export const VaultVisibilitySchema = z.enum(['secret', 'shared']);
export type VaultVisibility = z.infer<typeof VaultVisibilitySchema>;

const StoredEntrySchema = z.object({
  sealed: SealedSchema,
  updated_at: z.number(),
  visibility: VaultVisibilitySchema.optional(),
  secret: z.unknown().optional(),
});

type StoredEntry = z.infer<typeof StoredEntrySchema>;
type VaultEntry = Omit<StoredEntry, 'visibility' | 'secret'> & { visibility: VaultVisibility };

const VaultDocSchema = z.object({
  version: z.literal(1),
  /** 変数名 → 暗号化した値。保存済みの旧区分も読み込む。 */
  entries: z.record(StoredEntrySchema).default({}),
  /** サービスコード → そのサービスが使う変数名 (「使用する環境変数」)。 */
  bindings: z.record(z.array(z.string())).default({}),
  /**
   * 拠点: サービスコード → 本社の値より優先する変数名 (拠点の上書き)。値は entries に置く。
   * 拠点ローカルで本社へは送らない。
   */
  overrides: z.record(z.array(z.string())).default({}),
  /** 拠点: 値を受け取る本社のピア id。本社自身は null。 */
  source_peer_id: z.string().nullable().default(null),
  /** 拠点: 本社から受け取った値の控え。本社に届かないときだけ使う。 */
  cache: z.record(z.object({
    env: z.record(SealedSchema),
    fetched_at: z.number(),
    visibility: z.record(VaultVisibilitySchema).default({}),
  })).default({}),
});

export type VaultDoc = Omit<z.infer<typeof VaultDocSchema>, 'entries'> & { entries: Record<string, VaultEntry> };

export function normalizeVaultEntry(entry: StoredEntry, name: string): VaultEntry {
  const { sealed, updated_at, secret } = entry;
  const visibility = entry.visibility ?? (secret === false ? 'shared' : 'secret');
  if (typeof secret === 'boolean') logger.info({ entry_name: name, secret, visibility }, 'legacy vault entry visibility normalized');
  return { sealed, updated_at, visibility };
}
// @ts-expect-error augur-inject
normalizeVaultEntry = contract(normalizeVaultEntry, { ...augurContract_10ec982b, contractId: 'C-56', mode: 'observe', sample: 1, where: 'src/vault/vault-store.ts:55', rule: 'contract-wrap', id: '10ec982b' }); /* augur-inject:contract-wrap:10ec982b */

export function vaultDir(): string {
  return process.env.EXCUBITOR_VAULT_DIR?.trim() || dirname(configPath());
}

export function vaultFilePath(dir = vaultDir()): string {
  return join(dir, 'vault.json');
}

export function emptyVault(): VaultDoc {
  return { version: 1, entries: {}, bindings: {}, overrides: {}, source_peer_id: null, cache: {} };
}

export function readVault(path = vaultFilePath()): VaultDoc {
  if (!existsSync(path)) return emptyVault();
  const doc = VaultDocSchema.parse(JSON.parse(readFileSync(path, 'utf8')));
  const entries = Object.fromEntries(Object.entries(doc.entries).map(([name, entry]) => [name, normalizeVaultEntry(entry, name)]));
  return { ...doc, entries };
}

/** 途中で落ちても壊れたファイルを残さないよう、一時ファイルに書いてから置き換える。 */
export function writeVault(doc: VaultDoc, path = vaultFilePath()): void {
  mkdirSync(dirname(path), { recursive: true });
  const tmp = `${path}.${process.pid}.tmp`;
  writeFileSync(tmp, JSON.stringify(doc, null, 2), { encoding: 'utf8', mode: 0o600 });
  renameSync(tmp, path);
}
