/**
 * Observability (Excubitor 由来) の Drizzle SQLite スキーチE
 *
 * 物琁E��キーマ�E体�E src/db/schema.ts の applyMigrations() で投�EされめE
 * 本ファイルは drizzle-orm 経由で型安�Eに SELECT/INSERT/UPDATE するための型定義.
 *
 * 允EExcubitor は drizzle-orm/pg-core + Postgres. SQLite 化に伴ぁE��下を変換:
 *   - UUID         ↁEtext PK + app 側 crypto.randomUUID()
 *   - JSONB        ↁEtext (JSON string)
 *   - BOOLEAN      ↁEinteger({ mode: 'boolean' })
 *   - TIMESTAMPTZ  ↁEinteger({ mode: 'timestamp_ms' })
 *   - TEXT[]       ↁEtext (JSON array)
 *   - BIGSERIAL    ↁEinteger PK AUTOINCREMENT
 */

import { sqliteTable, text, integer, real } from 'drizzle-orm/sqlite-core';
import { randomUUID } from 'node:crypto';
import { AWS_COMPUTE_MIGRATIONS } from '../aws-compute/schema.js';

export const hosts = sqliteTable('hosts', {
  id: text('id').primaryKey().$defaultFn(() => randomUUID()),
  name: text('name').notNull(),
  hostname: text('hostname').notNull(),
  agent_version: text('agent_version'),
  last_heartbeat_at: integer('last_heartbeat_at', { mode: 'timestamp_ms' }),
  is_active: integer('is_active', { mode: 'boolean' }).notNull().default(true),
  created_at: integer('created_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
  updated_at: integer('updated_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
});

export const services = sqliteTable('services', {
  id: text('id').primaryKey().$defaultFn(() => randomUUID()),
  code: text('code').notNull().unique(),
  name: text('name').notNull(),
  catalog_snapshot: text('catalog_snapshot', { mode: 'json' }).notNull(),
  is_active: integer('is_active', { mode: 'boolean' }).notNull().default(true),
  created_at: integer('created_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
  updated_at: integer('updated_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
});

export const serviceInstances = sqliteTable('service_instances', {
  id: text('id').primaryKey().$defaultFn(() => randomUUID()),
  service_id: text('service_id').notNull().references(() => services.id),
  host_id: text('host_id').references(() => hosts.id),
  pid: integer('pid'),
  docker_id: text('docker_id'),
  state: text('state').notNull().default('unknown'),
  last_seen_at: integer('last_seen_at', { mode: 'timestamp_ms' }),
  started_at: integer('started_at', { mode: 'timestamp_ms' }),
  exit_code: integer('exit_code'),
  git_branch: text('git_branch'),
  git_hash: text('git_hash'),
  git_dirty: integer('git_dirty', { mode: 'boolean' }),
  package_version: text('package_version'),
  // ディスク上の版 (起動時に注入する EXCUBITOR_SERVICE_VERSION と同じ resolver)。
  disk_version: text('disk_version'),
  // health が名乗り返した版 (= いま走っているプロセスが読み込んだもの)。
  reported_version: text('reported_version'),
  port: integer('port'),
  extra: text('extra', { mode: 'json' }),
  created_at: integer('created_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
  updated_at: integer('updated_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
});

export const livenessHistory = sqliteTable('liveness_history', {
  id: integer('id').primaryKey({ autoIncrement: true }),
  service_instance_id: text('service_instance_id').notNull().references(() => serviceInstances.id),
  probed_at: integer('probed_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
  ok: integer('ok', { mode: 'boolean' }).notNull(),
  latency_ms: integer('latency_ms'),
  detail: text('detail', { mode: 'json' }),
});

export const healthAlertState = sqliteTable('health_alert_state', {
  service_code: text('service_code').primaryKey(),
  down_since: integer('down_since', { mode: 'timestamp_ms' }),
  notified_at: integer('notified_at', { mode: 'timestamp_ms' }),
  last_probe_at: integer('last_probe_at', { mode: 'timestamp_ms' }).notNull(),
  last_attempt_at: integer('last_attempt_at', { mode: 'timestamp_ms' }),
  last_error: text('last_error'),
  updated_at: integer('updated_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
});

// Excubitor の process_logs めErename. Concordia の processes (managed processes)
// 由来の process_logs と別物.
export const serviceInstanceLogs = sqliteTable('service_instance_logs', {
  id: integer('id').primaryKey({ autoIncrement: true }),
  service_instance_id: text('service_instance_id').notNull().references(() => serviceInstances.id),
  ts: integer('ts', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
  level: text('level'),
  line: text('line').notNull(),
});

export const errorRules = sqliteTable('error_rules', {
  id: text('id').primaryKey().$defaultFn(() => randomUUID()),
  name: text('name').notNull(),
  pattern: text('pattern').notNull(),
  pattern_type: text('pattern_type').notNull().default('regex'),
  severity: text('severity').notNull().default('error'),
  // 允ETEXT[]. JSON 配�E斁E���Eで持つ. アプリ側で JSON.parse/stringify.
  service_codes: text('service_codes', { mode: 'json' }),
  is_active: integer('is_active', { mode: 'boolean' }).notNull().default(true),
  created_at: integer('created_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
  updated_at: integer('updated_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
});

export const errorTasks = sqliteTable('error_tasks', {
  id: text('id').primaryKey().$defaultFn(() => randomUUID()),
  rule_id: text('rule_id').references(() => errorRules.id),
  service_instance_id: text('service_instance_id').references(() => serviceInstances.id),
  severity: text('severity').notNull().default('error'),
  summary: text('summary').notNull(),
  log_excerpt: text('log_excerpt'),
  occurrence_count: integer('occurrence_count').notNull().default(1),
  first_seen_at: integer('first_seen_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
  last_seen_at: integer('last_seen_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
  state: text('state').notNull().default('open'),
  snooze_until: integer('snooze_until', { mode: 'timestamp_ms' }),
  triaged_by: text('triaged_by'),
  triaged_at: integer('triaged_at', { mode: 'timestamp_ms' }),
  note: text('note'),
  auto_fix_state: text('auto_fix_state'),
  auto_fix_attempts: integer('auto_fix_attempts').notNull().default(0),
  auto_fix_run_id: text('auto_fix_run_id'),
  issue_dispatch_attempts: integer('issue_dispatch_attempts').notNull().default(0),
  issue_dispatch_next_at: integer('issue_dispatch_next_at', { mode: 'timestamp_ms' }),
  created_at: integer('created_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
  updated_at: integer('updated_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
});

export const autoFixRuns = sqliteTable('auto_fix_runs', {
  id: text('id').primaryKey().$defaultFn(() => randomUUID()),
  error_task_id: text('error_task_id').notNull().references(() => errorTasks.id),
  service_code: text('service_code').notNull(),
  agent: text('agent').notNull().default('claude-code'),
  state: text('state').notNull().default('pending'),
  triggered_by: text('triggered_by'),
  prompt: text('prompt'),
  started_at: integer('started_at', { mode: 'timestamp_ms' }),
  finished_at: integer('finished_at', { mode: 'timestamp_ms' }),
  exit_code: integer('exit_code'),
  stdout_tail: text('stdout_tail'),
  stderr_tail: text('stderr_tail'),
  branch: text('branch'),
  commit_hash: text('commit_hash'),
  pr_url: text('pr_url'),
  verify_result: text('verify_result'),
  error_message: text('error_message'),
  action_type: text('action_type').notNull().default('fix'),
  created_at: integer('created_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
});

/**
 * 起動セット (ランチャー) の永続化. singleton row (id=1).
 * - configured: 初回ウィザード完了済みか (0/1)
 * - auto_launch: boot 時に selection を自動起動するか (0/1)
 * - selection: 起動対象 service code の JSON 配列
 */
export const launchProfile = sqliteTable('launch_profile', {
  id: integer('id').primaryKey(),
  configured: integer('configured', { mode: 'boolean' }).notNull().default(false),
  auto_launch: integer('auto_launch', { mode: 'boolean' }).notNull().default(true),
  selection: text('selection', { mode: 'json' }).notNull().default('[]'),
  updated_at: integer('updated_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
});

/**
 * メモリ監視サンプル (時系列)。 liveness_history と同型の append-only 時系列テーブル。
 * - target_kind='service' は service_instance に紐付く (code=target_key)。
 *   source='process' (RSS ツリー集計) / 'docker' (docker stats) / 'metrics' (/metrics の heap 内訳)。
 * - target_kind='wsl' は WSL distro / vmmem に紐付く (instance なし、 target_key=distro 名 or 'vmmem')。
 * リーク検知 (memory/leak.ts) はこのテーブルの rss 時系列を window で読んで slope を計算する。
 */
export const memorySamples = sqliteTable('memory_samples', {
  id: integer('id').primaryKey({ autoIncrement: true }),
  target_kind: text('target_kind').notNull(), // 'service' | 'wsl' | 'host'
  target_key: text('target_key').notNull(),   // service code | distro 名 | 'vmmem' | 'host'
  service_instance_id: text('service_instance_id').references(() => serviceInstances.id),
  source: text('source').notNull(),           // 'process' | 'docker' | 'metrics' | 'wsl' | 'host'
  sampled_at: integer('sampled_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
  rss_bytes: integer('rss_bytes'),
  heap_used_bytes: integer('heap_used_bytes'),
  heap_total_bytes: integer('heap_total_bytes'),
  external_bytes: integer('external_bytes'),
  array_buffers_bytes: integer('array_buffers_bytes'),
  /** CPU 使用率 (%)。 service=プロセスツリーの全マシン比、 host=全体、 docker=docker stats の CPUPerc。 */
  cpu_pct: real('cpu_pct'),
  pid: integer('pid'),
  detail: text('detail', { mode: 'json' }),
});

/**
 * サービス単位の運用設定 (UI から編集できる catalog override)。 code が PK。
 * - uses_corpus: このサービスが Corpus を利用するか。 catalog の uses_corpus がデフォルト、
 *   この行があれば優先する (= 「Corpus を使う / 使わないを設定できる」 req3 の永続先)。
 * null は「未設定 = catalog のデフォルトに従う」 を意味する。
 */
export const servicePrefs = sqliteTable('service_prefs', {
  code: text('code').primaryKey(),
  uses_corpus: integer('uses_corpus', { mode: 'boolean' }),
  /** この拠点での自動起動の上書き。 catalog は全拠点共有なので拠点差はここに置く。 */
  autostart: integer('autostart', { mode: 'boolean' }),
  updated_at: integer('updated_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
});

/** サービスごとの直近の起動 git hash。デプロイ通知の比較基準。 */
export const serviceDeployments = sqliteTable('service_deployments', {
  service_code: text('service_code').primaryKey(),
  git_hash: text('git_hash').notNull(),
  updated_at: integer('updated_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
});

/**
 * 他拠点 (リモート) の Excubitor ピア。 federation で接続先と認証トークンを保持する。
 * - base_url: 相手 Excubitor backend の URL (例 https://host:17332 / Tailscale 経由)。
 * - token: 相手ノードの agent token (Authorization: Bearer に載せて federation API を叩く)。
 * - enabled: 集約/操作の対象にするか。
 * - last_ok_at / last_error: 直近の疎通結果 (UI の健全性表示用)。
 * - cf_access_id / cf_access_secret: Cloudflare Access Service Token (任意)。 ピアが CF Access の
 *   後ろにある場合、 CF-Access-Client-Id / Secret ヘッダで境界を突破する (中で agent token が authz)。
 * token と cf_access_secret は secret-box で at-rest 暗号化して保存する (config.enc と同じ master 鍵)。
 */
export const remotePeers = sqliteTable('remote_peers', {
  id: text('id').primaryKey().$defaultFn(() => randomUUID()),
  name: text('name').notNull(),
  base_url: text('base_url').notNull(),
  token: text('token').notNull(),
  cf_access_id: text('cf_access_id'),
  cf_access_secret: text('cf_access_secret'),
  enabled: integer('enabled', { mode: 'boolean' }).notNull().default(true),
  last_ok_at: integer('last_ok_at', { mode: 'timestamp_ms' }),
  last_error: text('last_error'),
  created_at: integer('created_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
  updated_at: integer('updated_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
});

/**
 * federation: この拠点がサービスを担保するかの上書き (拠点ローカル)。
 *
 * 既定では「自拠点の catalog に載っているサービス」を担保する。 同じリポジトリを複数拠点に
 * clone すると両方が担保を名乗るので、 担保しない拠点側でここに covered=0 を置く。 catalog は
 * git で全拠点に共有されるため、 拠点ごとの差はここ (各拠点の DB) にだけ持つ。
 * 行が無い code は catalog の既定に従う。
 */
export const federationCoveragePrefs = sqliteTable('federation_coverage_prefs', {
  code: text('code').primaryKey(),
  covered: integer('covered', { mode: 'boolean' }).notNull(),
  updated_at: integer('updated_at', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
});

/**
 * federation: この拠点が受けた依頼 (更新 / 再起動 / デプロイ / 反映 / 起動 / 停止) の履歴と状態。
 * 依頼は受け付けた順に 1 件ずつ実行する (src/federation/operations/runner.ts)。
 * - requester_peer_id: 依頼元ピア (本拠点の remote_peers.id)。 自拠点からの依頼は null
 * - target_kind / target_code: 'service' + サービスコード、 または 'excubitor' (自身)
 * - steps: 実行した手順の JSON 配列 ({step, ok, detail})
 * - meta: 自己再起動の検証に使う値 (期待する git hash 等) の JSON
 */
export const federationOperations = sqliteTable('federation_operations', {
  id: text('id').primaryKey(),
  requested_by: text('requested_by').notNull(),
  requester_peer_id: text('requester_peer_id'),
  target_kind: text('target_kind').notNull(),
  target_code: text('target_code'),
  action: text('action').notNull(),
  source: text('source').notNull(),
  status: text('status').notNull(),
  steps: text('steps').notNull(),
  error: text('error'),
  meta: text('meta'),
  created_at: integer('created_at', { mode: 'timestamp_ms' }).notNull(),
  started_at: integer('started_at', { mode: 'timestamp_ms' }),
  finished_at: integer('finished_at', { mode: 'timestamp_ms' }),
});

export const auditLog = sqliteTable('audit_log', {
  id: integer('id').primaryKey({ autoIncrement: true }),
  ts: integer('ts', { mode: 'timestamp_ms' }).notNull().$defaultFn(() => new Date()),
  actor: text('actor'),
  action: text('action').notNull(),
  target_type: text('target_type'),
  target_id: text('target_id'),
  payload: text('payload', { mode: 'json' }),
});

import type Database from 'better-sqlite3';

const MIGRATIONS: string[] = [
  `CREATE TABLE IF NOT EXISTS hosts (id TEXT PRIMARY KEY, name TEXT NOT NULL, hostname TEXT NOT NULL, agent_version TEXT, last_heartbeat_at INTEGER, is_active INTEGER NOT NULL DEFAULT 1, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))`,
  `CREATE TABLE IF NOT EXISTS services (id TEXT PRIMARY KEY, code TEXT NOT NULL UNIQUE, name TEXT NOT NULL, catalog_snapshot TEXT NOT NULL, is_active INTEGER NOT NULL DEFAULT 1, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))`,
  `CREATE TABLE IF NOT EXISTS service_instances (id TEXT PRIMARY KEY, service_id TEXT NOT NULL REFERENCES services(id), host_id TEXT REFERENCES hosts(id), pid INTEGER, docker_id TEXT, state TEXT NOT NULL DEFAULT 'unknown', last_seen_at INTEGER, started_at INTEGER, exit_code INTEGER, git_branch TEXT, git_hash TEXT, git_dirty INTEGER, package_version TEXT, port INTEGER, extra TEXT, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))`,
  `CREATE TABLE IF NOT EXISTS service_instance_logs (id INTEGER PRIMARY KEY AUTOINCREMENT, service_instance_id TEXT NOT NULL REFERENCES service_instances(id), ts INTEGER NOT NULL, level TEXT, line TEXT NOT NULL)`,
  `CREATE TABLE IF NOT EXISTS liveness_history (id INTEGER PRIMARY KEY AUTOINCREMENT, service_instance_id TEXT NOT NULL REFERENCES service_instances(id), probed_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), ok INTEGER NOT NULL, latency_ms INTEGER, detail TEXT)`,
  `CREATE TABLE IF NOT EXISTS health_alert_state (service_code TEXT PRIMARY KEY, down_since INTEGER, notified_at INTEGER, last_probe_at INTEGER NOT NULL, last_attempt_at INTEGER, last_error TEXT, updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))`,
  `CREATE INDEX IF NOT EXISTS idx_services_active_code ON services (is_active, code)`,
  `CREATE INDEX IF NOT EXISTS idx_service_instances_service_id ON service_instances (service_id)`,
  `CREATE INDEX IF NOT EXISTS idx_service_instance_logs_ts ON service_instance_logs (ts DESC, id DESC)`,
  `CREATE INDEX IF NOT EXISTS idx_service_instance_logs_instance_ts ON service_instance_logs (service_instance_id, ts DESC, id DESC)`,
  `CREATE INDEX IF NOT EXISTS idx_liveness_history_instance_latest ON liveness_history (service_instance_id, probed_at DESC, id DESC)`,
  `CREATE INDEX IF NOT EXISTS idx_liveness_history_instance_time ON liveness_history (service_instance_id, probed_at)`,
  `CREATE TABLE IF NOT EXISTS error_rules (id TEXT PRIMARY KEY, name TEXT NOT NULL, pattern TEXT NOT NULL, pattern_type TEXT NOT NULL DEFAULT 'regex', severity TEXT NOT NULL DEFAULT 'error', service_codes TEXT, is_active INTEGER NOT NULL DEFAULT 1, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))`,
  `CREATE TABLE IF NOT EXISTS error_tasks (id TEXT PRIMARY KEY, rule_id TEXT REFERENCES error_rules(id), service_instance_id TEXT REFERENCES service_instances(id), severity TEXT NOT NULL DEFAULT 'error', summary TEXT NOT NULL, log_excerpt TEXT, occurrence_count INTEGER NOT NULL DEFAULT 1, first_seen_at INTEGER NOT NULL, last_seen_at INTEGER NOT NULL, state TEXT NOT NULL DEFAULT 'open', snooze_until INTEGER, triaged_by TEXT, triaged_at INTEGER, note TEXT, auto_fix_state TEXT, auto_fix_attempts INTEGER NOT NULL DEFAULT 0, auto_fix_run_id TEXT, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))`,
  `CREATE INDEX IF NOT EXISTS idx_error_tasks_state_seen ON error_tasks (state, last_seen_at DESC)`,
  `CREATE INDEX IF NOT EXISTS idx_error_tasks_seen ON error_tasks (last_seen_at DESC)`,
  `CREATE TABLE IF NOT EXISTS auto_fix_runs (id TEXT PRIMARY KEY, error_task_id TEXT NOT NULL REFERENCES error_tasks(id), service_code TEXT NOT NULL, agent TEXT NOT NULL DEFAULT 'claude-code', state TEXT NOT NULL DEFAULT 'pending', triggered_by TEXT, prompt TEXT, started_at INTEGER, finished_at INTEGER, exit_code INTEGER, stdout_tail TEXT, stderr_tail TEXT, branch TEXT, commit_hash TEXT, pr_url TEXT, verify_result TEXT, error_message TEXT, action_type TEXT NOT NULL DEFAULT 'fix', created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))`,
  `CREATE INDEX IF NOT EXISTS idx_auto_fix_runs_task_created ON auto_fix_runs (error_task_id, created_at DESC)`,
  `CREATE INDEX IF NOT EXISTS idx_auto_fix_runs_created ON auto_fix_runs (created_at DESC)`,
  `CREATE TABLE IF NOT EXISTS audit_log (id INTEGER PRIMARY KEY AUTOINCREMENT, ts INTEGER NOT NULL DEFAULT (unixepoch() * 1000), actor TEXT, action TEXT NOT NULL, target_type TEXT, target_id TEXT, payload TEXT)`,
  `CREATE TABLE IF NOT EXISTS memory_samples (id INTEGER PRIMARY KEY AUTOINCREMENT, target_kind TEXT NOT NULL, target_key TEXT NOT NULL, service_instance_id TEXT REFERENCES service_instances(id), source TEXT NOT NULL, sampled_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), rss_bytes INTEGER, heap_used_bytes INTEGER, heap_total_bytes INTEGER, external_bytes INTEGER, array_buffers_bytes INTEGER, pid INTEGER, detail TEXT)`,
  // 時系列クエリ (window 読み出し) 用の複合インデックス。 CREATE TABLE の後に冪等発行する。
  `CREATE INDEX IF NOT EXISTS idx_memory_samples_target ON memory_samples (target_kind, target_key, sampled_at)`,
  `CREATE INDEX IF NOT EXISTS idx_memory_samples_target_source_latest ON memory_samples (target_kind, target_key, source, sampled_at DESC)`,
  `CREATE TABLE IF NOT EXISTS launch_profile (id INTEGER PRIMARY KEY, configured INTEGER NOT NULL DEFAULT 0, auto_launch INTEGER NOT NULL DEFAULT 1, selection TEXT NOT NULL DEFAULT '[]', updated_at INTEGER NOT NULL)`,
  `INSERT OR IGNORE INTO launch_profile (id, configured, auto_launch, selection, updated_at) VALUES (1, 0, 1, '[]', unixepoch() * 1000)`,
  `CREATE TABLE IF NOT EXISTS service_prefs (code TEXT PRIMARY KEY, uses_corpus INTEGER, updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))`,
  `CREATE TABLE IF NOT EXISTS service_deployments (service_code TEXT PRIMARY KEY, git_hash TEXT NOT NULL, updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))`,
  // federation: 他拠点 Excubitor ピア (base_url + token)。
  `CREATE TABLE IF NOT EXISTS remote_peers (id TEXT PRIMARY KEY, name TEXT NOT NULL, base_url TEXT NOT NULL, token TEXT NOT NULL, enabled INTEGER NOT NULL DEFAULT 1, last_ok_at INTEGER, last_error TEXT, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))`,
  `CREATE TABLE IF NOT EXISTS mesh_request_nonces (subject TEXT NOT NULL, nonce TEXT NOT NULL, expires_at INTEGER NOT NULL, PRIMARY KEY(subject, nonce))`,
  `CREATE INDEX IF NOT EXISTS mesh_request_nonces_expiry ON mesh_request_nonces(expires_at)`,
  // federation: 拠点ごとの担保上書き (行が無い code は catalog の既定に従う)。
  `CREATE TABLE IF NOT EXISTS federation_coverage_prefs (code TEXT PRIMARY KEY, covered INTEGER NOT NULL, updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))`,
  // federation: 受けた依頼の履歴と状態 (1 件ずつ実行、 自己再起動をまたいで結果を確定する)。
  `CREATE TABLE IF NOT EXISTS federation_operations (id TEXT PRIMARY KEY, requested_by TEXT NOT NULL, requester_peer_id TEXT, target_kind TEXT NOT NULL, target_code TEXT, action TEXT NOT NULL, source TEXT NOT NULL, status TEXT NOT NULL, steps TEXT NOT NULL DEFAULT '[]', error TEXT, meta TEXT, created_at INTEGER NOT NULL, started_at INTEGER, finished_at INTEGER)`,
  `CREATE INDEX IF NOT EXISTS idx_federation_operations_status ON federation_operations (status, created_at)`,
];

/**
 * 既存 DB へ後付けするカラム (ALTER ADD COLUMN は重複でエラーになるため table_info で冪等化)。
 * CREATE 群を流した後に発行する (空 DB でも CREATE 済みなので順序問題はない)。
 */
const ADD_COLUMNS: Array<{ table: string; column: string; ddl: string }> = [
  // メモリ監視に CPU 使用率 (%) を追加。 既存環境の memory_samples を壊さず拡張する。
  { table: 'memory_samples', column: 'cpu_pct', ddl: 'cpu_pct REAL' },
  // federation: Cloudflare Access Service Token (任意)。 既存 remote_peers を壊さず拡張。
  { table: 'remote_peers', column: 'cf_access_id', ddl: 'cf_access_id TEXT' },
  { table: 'remote_peers', column: 'cf_access_secret', ddl: 'cf_access_secret TEXT' },
  { table: 'error_tasks', column: 'issue_dispatch_attempts', ddl: 'issue_dispatch_attempts INTEGER NOT NULL DEFAULT 0' },
  { table: 'error_tasks', column: 'issue_dispatch_next_at', ddl: 'issue_dispatch_next_at INTEGER' },
  // 版の突き合わせ (scanner/version-reconcile.ts)。 ディスク側と稼働側を別々に持つ。
  { table: 'service_instances', column: 'disk_version', ddl: 'disk_version TEXT' },
  { table: 'service_instances', column: 'reported_version', ddl: 'reported_version TEXT' },
  // 拠点ごとの自動起動の上書き (launch/autostart-prefs.ts)。 null = catalog の autostart に従う。
  { table: 'service_prefs', column: 'autostart', ddl: 'autostart INTEGER' },
];

function ensureColumn(db: Database.Database, table: string, column: string, ddl: string): void {
  const cols = db.prepare(`PRAGMA table_info(${table})`).all() as Array<{ name: string }>;
  if (!cols.some((c) => c.name === column)) {
    db.exec(`ALTER TABLE ${table} ADD COLUMN ${ddl}`);
  }
}

export function applyMigrations(db: Database.Database): void {
  db.pragma('journal_mode = WAL');
  db.pragma('foreign_keys = ON');
  const tx = db.transaction(() => {
    for (const stmt of MIGRATIONS) db.exec(stmt);
    for (const stmt of AWS_COMPUTE_MIGRATIONS) db.exec(stmt);
    db.exec(`CREATE TABLE IF NOT EXISTS daily_update_state (id INTEGER PRIMARY KEY CHECK(id=1), settings TEXT NOT NULL);
      CREATE TABLE IF NOT EXISTS daily_update_runs (id TEXT PRIMARY KEY, day TEXT NOT NULL UNIQUE, started_at TEXT NOT NULL, status TEXT NOT NULL, payload TEXT NOT NULL);
      CREATE UNIQUE INDEX IF NOT EXISTS idx_daily_update_active ON daily_update_runs(status) WHERE status='running';
      CREATE TABLE IF NOT EXISTS daily_manual_updates (id TEXT PRIMARY KEY);`);
    for (const c of ADD_COLUMNS) ensureColumn(db, c.table, c.column, c.ddl);
  });
  // 監督役 (C++) も同じ DB に書く。遅延トランザクションだと読み取りから書き込みへの
  // 切り替えで busy timeout を待たずに SQLITE_BUSY になるため、最初に書き込みロックを取る。
  tx.immediate();
}


