import { z } from 'zod';
import { AndroidAppSchema } from '../android/config.js';
import { createNamedLogger } from '../shared/logger.js';
import { readFragmentServicesRaw } from './fragments.js';
import { DEFAULT_RUNTIME_CONFIG_PATH, readRuntimeConfig } from './runtime-config.js';

const logger = createNamedLogger('excubitor.catalog.loader');

// 同一 (source, code) の untrusted fragment 警告は catalog reload の度に再出力されるため、
// 警告に含める識別情報が変わらない間はプロセス内で 1 回だけ出す。
let warnedUntrustedFragments = new Set<string>();

const HealthSchema = z.object({
  // process: 管理下プロセスの pid 生存で死活を判定 (port を持たないローカルアプリ向け)。
  type: z.enum(['http', 'tcp', 'cmd', 'process']),
  url: z.string().optional(),
  command: z.string().optional(),
  args: z.array(z.string()).default([]),
  interval_sec: z.number().default(30),
  grace_period_sec: z.number().default(10),
});

const LogSourceSchema = z.union([
  z.object({ docker: z.string() }),
  z.object({ file: z.string() }),
  z.object({ process: z.enum(['stdout', 'stderr', 'both']) }),
]);

const InfisicalSchema = z.object({
  project_id: z.string(),
  environment: z.string(),
  inject: z.boolean().default(false),
  prefix: z.string().default(''),
  include: z.array(z.string()).optional(),
  exclude: z.array(z.string()).optional(),
  required_env: z.array(z.string()).optional(),
});

/**
 * 他サービスの Infisical project から NAMED secret を借りる設定 (cross-service delegation)。
 * 例: aedilis が cernere 発行のクライアント資格情報を必要とするケース。
 * `keys` で列挙したキーのみを取得する (source の secret 全量へは絶対にアクセスさせない)。
 */
const RequiresSecretSchema = z.object({
  service: z.string(),
  keys: z.array(z.string()).min(1),
});

/** Cernereに起動対象projectのcredentialをspawn直前発行させる設定。 */
const CernereLaunchCredentialsSchema = z.object({
  target_project: z.string().min(1),
  issuer_client_id_env: z.string().default('EXCUBITOR_CERNERE_CLIENT_ID'),
  issuer_client_secret_env: z.string().default('EXCUBITOR_CERNERE_CLIENT_SECRET'),
});

/**
 * 自動修正設定、E
 * - enabled: true で error_task 作�E時に Claude Code CLI を�E動起勁E
 * - max_auto_attempts: 1 error_task に対する自勁Etrigger の回数上限 (default 1 で人間判断へ)
 * - working_dir: claude めEspawn する cwd、E省略時�E catalog.cwd ぁEcompose_file の dir
 * - branch_prefix: 刁E�� branch 名�E prefix (default "excubitor/auto-fix/")
 * - create_pr: true で gh pr create まで実衁E
 */
const AutoFixSchema = z.object({
  enabled: z.boolean().default(false),
  agent: z.enum(['claude-code']).default('claude-code'),
  max_auto_attempts: z.number().int().positive().default(3),
  working_dir: z.string().optional(),
  branch_prefix: z.string().default('excubitor/auto-fix/'),
  create_pr: z.boolean().default(true),
  pr_draft: z.boolean().default(true),
  prompt_extra: z.string().optional(),
});

/**
 * メモリ監視設定 (per service)。 省略時は enabled=true で外形 RSS のみ監視する。
 * - metrics_url: Tier2 (heap 内訳)。 サービスが process.memoryUsage() 相当を JSON で返す
 *   エンドポイント (例 http://localhost:5180/api/metrics/memory)。 設定したサービスのみ heap/external を取得。
 * - leak_window_min: リーク判定の観測窓 (分)。 この窓の RSS 時系列で slope を測る。
 * - leak_threshold_mb_per_hr: この傾き (MB/時) を超え かつ 単調増加なら leak と判定し error_task を起こす。
 */
const MemoryMonitorServiceSchema = z.object({
  enabled: z.boolean().default(true),
  metrics_url: z.string().optional(),
  rss_budget_mb: z.number().positive().optional(),
  cpu_budget_pct: z.number().positive().optional(),
  leak_window_min: z.number().positive().default(60),
  leak_threshold_mb_per_hr: z.number().positive().default(50),
  /** CPU 高止まりアラートの per-service 上書き (省略時は cpu_alert グローバル値)。 */
  cpu_threshold_pct: z.number().positive().optional(),
  cpu_window_min: z.number().positive().optional(),
});

const ManagedPortSchema = z.object({
  role: z.string().default('service'),
  port: z.number().int(),
  env: z.string().optional(),
});

const ProjectVersionSchema = z.object({
  major: z.number().int().nonnegative(),
  minor: z.number().int().nonnegative(),
});

const ServiceSchema = z.object({
  code: z.string(),
  name: z.string(),
  disabled: z.boolean().default(false),
  description: z.string().optional(),
  /**
   * デプロイ/挙動クラス。 ローカルアプリ と SaaS で Excubitor の扱いを分けるための分類。
   * - saas      : 多人数向けにデプロイするバックエンド Web サービス (SaaS ランチャーが管理)
   * - infra     : LUDIARS 共有インフラ (infra/ リポの DB / queue / object store 等)
   * - personal  : 本人の PC でのみ動く単独利用ツール (Memoria local / Concordia 等)
   * - local-app : ネイティブ/デスクトップ製品 (runtime=app、 Tauri / Electron / native)
   * 未指定時は serviceTier() が runtime / project から推定する (既定 saas)。
   */
  tier: z.enum(['saas', 'infra', 'personal', 'local-app']).optional(),
  /**
   * 論理サービス (LUDIARS の 1 プロジェクチE を表す識別子、E
   * 同じ project_code を持つ catalog entry めEUI で雁E��E��示する、E
   * 侁E cernere-backend / cernere-frontend は project_code: "cernere"、E
   */
  project_code: z.string().optional(),
  /** develop clone から生成された派生サービス。 */
  develop_derived: z.boolean().default(false),
  /** develop 派生元の catalog code。ポート共有ペアの識別にも使う。 */
  develop_from: z.string().optional(),
  /** "backend" | "frontend" | "db" | "worker" などの役割タグ、E*/
  component: z.string().optional(),
  /** 主要Elistening port (host から見える�E)、E*/
  port: z.number().int().optional(),
  frontend_port: z.number().int().optional(),
  backend_port: z.number().int().optional(),
  ports: z.array(ManagedPortSchema).optional(),
  /**
   * 特例: 宣言ポートを `tailscale serve --tcp` で tailnet へ転送しているサービス。
   * true のときだけ、 tailscaled が Tailscale のアドレスで持つ同じ番号の待ち受けを
   * 占有に数えない (起動前ガード・reconcile・preflight・kill-port・表示・port 死活)。
   * tailscaled の loopback / 全アドレスの待ち受けは従来どおり占有。 scanner/tailscale-serve.ts。
   */
  tailscale_serve: z.boolean().optional(),
  frontend_url: z.string().optional(),
  /** Viewer routing is explicit opt-in because embedded apps share Ex's browser origin. */
  viewer: z.object({
    enabled: z.boolean().default(false),
    loopback_required: z.boolean().default(false),
    entry_path: z.string().regex(/^\/(?!\/)/).default('/'),
  }).optional(),
  subdomain: z.string().optional(),
  domain: z.string().optional(),
  /**
   * true のとぁEversion / git 惁E��の取得をスキチE�E (infra の DB 等、Eソースを管琁E��てなぁE��象向け)、E
   */
  monitor_only: z.boolean().default(false),
  repo: z.string().optional(),
  /**
   * - docker-compose / docker: コンテナ
   * - node: `command` を spawn する常駐サービス (port を持つ)
   * - python: node と同じく `command` を spawn する常駐サービス。 処理系が違うだけで
   *   起動・死活・制御の扱いは node と同一 (venv の python.exe を直接指すのが既定)
   * - dev-process-md: cwd の dev-process.md から起動コマンドを解決
   * - app: **ローカルアプリ (プロダクト)**。 port を持たないネイティブ/デスクトップ製品
   *   (Tauri / Electron / native exe / CLI バイナリ)。 `exec` で起動し、 死活は
   *   プロセス生存で判定、 既定では自動 respawn しない (GUI を勝手に再起動しない)。
   */
  runtime: z.enum(['docker-compose', 'docker', 'node', 'python', 'dev-process-md', 'app', 'native', 'android']),
  android: AndroidAppSchema.optional(),
  cwd: z.string().optional(),
  command: z.string().optional(),
  /**
   * 起動スクリプト (.bat / .sh / .cmd) の絶対パス。 設定すると runtime=node/python/dev-process-md の
   * `command` より優先してこのスクリプトを spawn する。 既存の start-<service>.bat
   * (git pull → 関連リポ build → npm run dev) をそのまま Excubitor から「ウィンドウ無し」で
   * 起動するための口。 cwd 省略時はスクリプトのあるディレクトリで実行する。
   * 例: start_script: ${ARS_ROOT}/start-concordia.bat
   */
  start_script: z.string().optional(),
  compose_file: z.string().optional(),
  services: z.array(z.string()).optional(),
  depends_on: z.array(z.string()).default([]),
  /**
   * docker scanner ぁEcontainer と紐付けるため�E名前パターン、E
   * - runtime=docker-compose の場合、Ecompose の container_name もしく�E
   *   `<project>-<service>` 形式�E実コンチE��名を列挙する、E
   * - runtime=docker の場合、E直接 container_name を�E挙、E
   * - 省略時�E scanner は名前一致を試みなぁE(= state は unknown のままになめE、E
   */
  container_names: z.array(z.string()).optional(),
  /**
   * 監視での扱い (spec/plan/duet-ops-requirements.md #3)。 always_on: 常に動いているべきか (省略時は autostart)。
   * false にすると停止の通知を出さない。 importance: 知らせる側が並べる順と絞り込みに使う。
   */
  watch: z.object({
    always_on: z.boolean().optional(),
    importance: z.enum(['high', 'normal', 'low']).optional(),
  }).optional(),
  autostart: z.boolean().default(false),
  // Hot-reload/watch/dev-server commands are blocked by default. Opt in per service only when needed.
  allow_hot_reload: z.boolean().default(false),
  restart_policy: z.enum(['no', 'on-failure', 'always']).default('no'),
  max_restart: z.number().default(5),
  // false の service は git hash が変わって起動しても Concordia へ service-deployed を送らない。
  // 同じ repo を共有する frontend 等で、デプロイ通知が backend と二重になるのを避けるために使う。
  // 省略時は送る (既存 fragment と既存テストの Service fixture を変えないため optional にする)。
  deploy_notify: z.boolean().optional(),
  health: HealthSchema.optional(),
  log_sources: z.array(LogSourceSchema).optional(),
  /**
   * Vestigium が吐ぁEJSONL ログのチE��レクトリ、E
   * 設定があれば observability は file-tail でこちらを読み、E
   * 旧 process-bridge (spawn ↁEstdout capture) より優先する、E
   * 例: `${ARS_ROOT}/logs/cernere`
   */
  log_path: z.string().optional(),
  /**
   * Infisical secret 注入設定。 設定があると Excubitor が起動時に該当 project の
   * secret を fetch し、 spawn する子プロセスの env にリレーする (各サービス自前 fetch を不要にする)。
   */
  infisical: InfisicalSchema.optional(),
  /**
   * 他サービスの Infisical project から NAMED secret を借りる (cross-service delegation)。
   * 各エントリの `service` (catalog code) が持つ `infisical` 設定から `keys` のみを取得し、
   * このサービスの spawn env に最優先でマージする。 例:
   *   requires_secret:
   *     - service: cernere
   *       keys: [AEDILIS_CERNERE_CLIENT_ID, AEDILIS_CERNERE_CLIENT_SECRET]
   */
  requires_secret: z.array(RequiresSecretSchema).optional(),
  /**
   * 起動ごとにCernereへcredential発行を要求し、返却値を子プロセスenvへ注入する。
   * issuer credentialはEx内部でだけ消費し、spawn子には渡さない。
   */
  cernere_launch_credentials: CernereLaunchCredentialsSchema.optional(),
  /**
   * このサービスが他サービスへ公開する topology env (URL/port 等)。
   * Excubitor が catalog から導出して全サービスの spawn env に注入する。
   * value テンプレートで `${port}` / `${host}` を展開する。
   * 例 (cernere-backend-dev):
   *   provides:
   *     CERNERE_URL: http://localhost:${port}
   *     CERNERE_WS_URL: ws://localhost:${port}
   * これで各サービスは CERNERE_URL を自前設定せずに受け取れる。
   */
  provides: z.record(z.string(), z.string()).optional(),
  /**
   * このサービス自身の spawn 時に注入する静的 env (非 secret)。 topology より優先、 secret より低優先。
   * サービス固有の port / フラグ等を catalog 1 箇所で固定したいとき (= Excubitor 内で完結) に使う。
   * 例 (discutere の port 競合回避): env: { BACKEND_PORT: "3110" }
   */
  env: z.record(z.string(), z.string()).optional(),
  /** 起動前に空値を許容しない env 名。Infisical required_env/include と合算して検査する。 */
  required_env: z.array(z.string()).default([]),
  /**
   * runtime=app / native の実行ファイルと引数。 app は絶対パス推奨。 native は cwd からの相対パスか絶対パスで、
   * shell を使わず直接起動する (スクリプト・ディレクトリ・見つからない実行ファイルは preflight で設定エラー)。
   * 例: exec: ${ARS_ROOT}/Hora/src-tauri/target/release/hora.exe
   * dev 起動 (npm run tauri dev 等) は runtime=node + command で表現する。
   */
  exec: z.string().optional(),
  exec_args: z.array(z.string()).optional(),
  /** UI / Corpus 表示用の分類。 起動方式自体には影響しない。 */
  app_kind: z.enum(['tauri', 'electron', 'native', 'cli']).optional(),
  /**
   * このサービスが Corpus (大規模 Hub) をフロント/連携基盤として利用するか。
   * - true  : Corpus 経由でフロントを統合する。 このサービスを起動セットに含めると
   *           orchestrator が Corpus も自動で起動セットに加える (Corpus を先に立てる)。
   * - false : Corpus に依存しない単独サービス (自前フロント / バックエンド単独)。
   * catalog がデフォルト値。 UI から service_prefs (DB) で上書きできる
   * (= 「Corpus を使うケース / 使わないケースを設定できる」 の実体)。 省略時は false。
   */
  uses_corpus: z.boolean().optional(),
  /**
   * 拠点で本社 Vault に一時的に届かないとき、最後に正常取得した控えで起動してよいか。
   * 省略時は true。秘匿性の高いサービスは false にすると、控えを保存せず、一時障害でも起動を止める。
   * spec/feature/vault.md#SPEC-VAULT-CACHE-FALLBACK
   */
  vault_cache_fallback: z.boolean().optional(),
  /**
   * Ergo のパッケージ更新監視 (`ergo_pkg watch`) の対象にするか。 cwd を含む checkout の root を
   * `--host` に並べる。 `{ private: true }` は非公開ホストで、 出来事を非公開用 webhook にだけ送る。
   * 詳細 spec/feature/ergo-watch-delivery.md。
   */
  ergo_watch: z.union([
    z.boolean(),
    z.object({ private: z.boolean().default(false) }),
  ]).optional(),
  /**
   * runtime=app の更新適用 (update apply) で git ff の後に走らせるビルドコマンド。
   * node の `npm install` 相当。 例: 'cargo build --release' / 'npm run build'。
   * 省略時はビルドせず取り込みのみ。
   */
  build_command: z.string().optional(),
  /**
   * host プロセススキャンで「ユーザが Excubitor 外から起動した実体」を検知するための
   * 実行ファイル名 (image name)。 例: 'hora.exe'。 省略時は Excubitor が spawn した
   * インスタンスのみ追跡する。 (host scanner 未対応の間は予約フィールド)
   */
  process_match: z.string().optional(),
  auto_fix: AutoFixSchema.optional(),
  /** メモリ監視設定。 省略時は外形 RSS のみ (Tier1) で監視する。 */
  memory: MemoryMonitorServiceSchema.optional(),
});

/**
 * WSL バックエンドのメモリ監視設定 (catalog top-level)。
 * WSL2 は全 distro が 1 つの軽量 VM (Windows 側 vmmem プロセス) を共有するため、
 * サービス単位ではなく distro / vmmem 単位で別軸監視する。
 */
const WslMonitorSchema = z.object({
  enabled: z.boolean().default(true),
  /** 監視する distro 名。 空なら `wsl -l -q` で自動検出 (docker-desktop 系は除外)。 */
  distros: z.array(z.string()).default([]),
  leak_window_min: z.number().positive().default(120),
  leak_threshold_mb_per_hr: z.number().positive().default(200),
});

/**
 * CPU 高止まりアラート設定 (catalog top-level)。 leak (メモリ) とは別軸。
 * 観測窓内で threshold_pct 以上のサンプルが sustained_ratio を超えたら error_task 起票。
 * 瞬間スパイクで起票しないよう「継続している割合」で判定する。
 */
const CpuAlertSchema = z.object({
  enabled: z.boolean().default(true),
  threshold_pct: z.number().positive().default(85),
  window_min: z.number().positive().default(15),
  sustained_ratio: z.number().min(0).max(1).default(0.8),
  min_samples: z.number().positive().default(8),
});

/**
 * 拠点のマシン資源アラート (ストレージ / メモリ / CPU)。 判定は各拠点、 通知は federation.alert_notify
 * を有効にした拠点 (本社) がピア巡回で受け取って行う。 CPU の窓・継続割合は cpu_alert を使う。
 */
const ResourceAlertSchema = z.object({
  enabled: z.boolean().default(true),
  /** 空き容量を見るパス。 空なら Ars root と Excubitor の checkout。 */
  disk_paths: z.array(z.string()).default([]),
  disk_free_warn_pct: z.number().positive().max(100).default(10),
  disk_free_critical_pct: z.number().positive().max(100).default(5),
  memory_warn_pct: z.number().positive().max(100).default(90),
  memory_critical_pct: z.number().positive().max(100).default(97),
  memory_window_min: z.number().positive().default(10),
});

/** メモリ監視のグローバル設定 (catalog top-level、 省略時は既定値)。 */
const MemoryGlobalSchema = z.object({
  resource_alert: ResourceAlertSchema.default({}),
  enabled: z.boolean().default(true),
  interval_sec: z.number().positive().default(60),
  retention_hours: z.number().positive().default(48),
  default_service_rss_budget_mb: z.number().positive().default(1024),
  default_service_cpu_budget_pct: z.number().positive().default(80),
  wsl: WslMonitorSchema.default({}),
  cpu_alert: CpuAlertSchema.default({}),
});

/**
 * Docker Engine API 接続先。 `host` は DOCKER_HOST 互換表記
 * (`tcp://127.0.0.1:2375` / `npipe:////./pipe/docker_engine` / `unix:///var/run/docker.sock`)。
 * 未設定なら env DOCKER_HOST → プラットフォーム既定 (Windows は名前付きパイプ)。
 * Rancher Desktop では名前付きパイプが wsl-helper 経由になりハンドルが残留するため、
 * WSL 内 dockerd を TCP 公開して tcp:// を指すのが推奨。
 */
const DockerEngineSchema = z.object({
  host: z.string().optional(),
});

const GlobalSchema = z.object({
  /** 全サービス共通で注入する env。 サービス固有 env / secret より低優先。 */
  env: z.record(z.string(), z.string()).optional(),
});

/** 構造化履歴と Parquet ログの保持設定。 */
const RetentionSchema = z.object({
  enabled: z.boolean().default(true),
  /** Phase 4 の設定掃除まで受理する旧ログ保持時間。 Phase 1 以降は使用しない。 */
  logs_hours: z.number().positive().default(72),
  /** liveness_history (死活履歴) の保持時間。 */
  liveness_hours: z.number().positive().default(168),
  /** 圧縮済み Parquet ログの保持日数。 */
  parquet_days: z.number().int().positive().default(90),
  /** 剪定周期 (分)。 */
  interval_min: z.number().positive().default(60),
  /** 1 バッチの削除行数上限 (書き込みロックの長期保持回避)。 */
  batch_rows: z.number().int().positive().default(50_000),
});

/** ライブリングと日次圧縮の設定。 */
const LogStoreSchema = z.object({
  ring_lines_per_service: z.number().int().positive().default(2_000),
  ring_lines_global: z.number().int().positive().default(20_000),
  compact_hour_utc: z.number().int().min(0).max(23).default(18),
});

/**
 * 監視ループの周期。 死活確認 (安い probe) と棚卸し (git / 版 / docker) を別周期で回す
 * (scanner/loop.ts)。
 */
const MonitorSchema = z.object({
  /** 死活確認 (HTTP / TCP / プロセス / port) の周期 (秒)。 */
  health_interval_sec: z.number().int().min(10).default(60),
  /** git / 版 / docker の棚卸し周期 (秒)。 */
  inventory_interval_sec: z.number().int().min(60).default(300),
  /** 同時に走らせる probe 数の上限。 */
  probe_concurrency: z.number().int().positive().default(8),
  /** 状態が変わらなくても死活履歴へ 1 行残す間隔 (秒)。 稼働率集計の粒度になる。 */
  liveness_heartbeat_sec: z.number().int().positive().default(300),
});

/** 拠点間連携 (federation) のピア巡回設定。 接続先と token は DB (remote_peers) が正本。 */
const FederationSchema = z.object({
  /** 各ピアの health を取りに行く周期 (秒)。 */
  peer_poll_sec: z.number().int().min(10).default(60),
  /** 1 ピアへの問い合わせのタイムアウト (ms)。 */
  peer_timeout_ms: z.number().int().positive().default(5_000),
  /** この秒数より古いピアの値は stale として表示する。 */
  stale_after_sec: z.number().int().positive().default(180),
  /**
   * ピアがこの秒数続けて応答しなければ「応答なし」を通知する。 通知するかどうかは拠点ごとの
   * env `EXCUBITOR_FEDERATION_ALERT_NOTIFY` (本社だけ 1)。 config は全拠点で共有されるので置かない。
   */
  peer_down_after_sec: z.number().int().positive().default(300),
});

/**
 * 通信監視 (netwatch)。 tshark (Wireshark の CLI) で通信先を集め、 国外をマークする
 * (spec/feature/network-watch.md)。 この config は全拠点で共有するので方針だけを置く。
 * キャプチャするインタフェースと tshark の場所は拠点ごとの env
 * (`EXCUBITOR_NETWATCH_INTERFACE` / `EXCUBITOR_NETWATCH_TSHARK`) で、 interface を設定した拠点だけが動かす。
 */
const NetwatchSchema = z.object({
  /** false なら env があっても動かさない (全拠点の停止スイッチ)。 */
  enabled: z.boolean().default(true),
  /** BPF のキャプチャフィルタ。 空なら既定 (接続開始 / DNS / TLS・QUIC の ClientHello / HTTP)。 */
  capture_filter: z.string().default(''),
  /**
   * tshark の `-N` (名前解決フラグ)。 g = MaxMind GeoIP。 n / N (外部 DNS) は使えない。
   * 空なら名前解決をすべて切る (国が付かなくなる)。
   */
  name_resolution: z.string().default('g'),
  /** 自国 (ISO 3166-1 alpha-2)。 これ以外の国を国外とする。 */
  home_country: z.string().regex(/^[A-Za-z]{2}$/).default('JP').transform((value) => value.toUpperCase()),
  /** 覚えておく通信先 (アドレス) の上限。 */
  max_destinations: z.number().int().min(16).max(100_000).default(5_000),
  /** DNS 応答で覚えた名前を使う期間 (秒)。 */
  dns_ttl_sec: z.number().int().min(60).default(3_600),
  /** tshark の内部状態が積み上がるので、 この分数ごとに起動し直す。 0 で無効。 */
  restart_after_min: z.number().int().min(0).default(60),
  /** 異常終了後に起動し直すまでの待ち (秒)。 */
  retry_after_sec: z.number().int().min(5).default(30),
  overlay: z.object({
    /** Tela に渡す一覧ファイル (`TELA_LIST_VIEW 1`)。 相対パスは Excubitor の cwd から。 空なら書かない。 */
    file: z.string().default('data/netwatch/overlay.telalist'),
    /** 一覧に出す行数。 */
    max_rows: z.number().int().min(1).max(256).default(12),
    /** foreign = 国外だけ、 public = 公開アドレス全部 (国外を先頭に印つき)。 */
    include: z.enum(['foreign', 'public']).default('public'),
    /** 書き出しの周期 (秒)。 */
    interval_sec: z.number().int().min(1).default(2),
  }).default({}),
  /** 検知 (送信元プロセスの特定と怪しい通信の判定)。 通信は止めない。 */
  detect: z.object({
    /** 接続表 (Windows の netstat -ano) を読む周期 (秒)。 0 で送信元プロセスを特定しない。 */
    owner_poll_sec: z.number().int().min(0).max(60).default(2),
    /** 怪しいとしない宛先ポート。 */
    allowed_ports: z.array(z.number().int().min(1).max(65535)).default([53, 80, 443, 853]),
    /** 怪しいとしないドメイン (そのドメインと配下)。 */
    trusted_domains: z.array(z.string().min(1)).default([]),
  }).default({}),
  /**
   * 遮断 (Windows ファイアウォール)。 人が API で登録したものだけを、 管理者権限の同期タスク
   * (scripts/install-netwatch-firewall.ps1 で導入) が反映する。 Excubitor は希望状態を書くだけ。
   */
  block: z.object({
    /** false なら遮断 API を止める (登録済みの遮断ファイルはそのまま残る)。 */
    enabled: z.boolean().default(true),
    /** 遮断の希望状態 (同期タスクが読む)。 相対パスは Excubitor の cwd から。 */
    file: z.string().min(1).default('data/netwatch/firewall-blocks.json'),
    /** 同期タスクの状態ファイル。 空なら %ProgramData%\Excubitor\netwatch-firewall\status.json。 */
    status_file: z.string().default(''),
    max_entries: z.number().int().min(1).max(1_000).default(256),
    default_ttl_min: z.number().int().min(1).default(60),
    /** 期限の上限 (分)。 既定 7 日。 */
    max_ttl_min: z.number().int().min(1).default(10_080),
    /** 既定の守る範囲 (loopback・LAN・Tailscale など) に足す範囲。 DNS サーバや拠点のアドレスなど。 */
    protected_addresses: z.array(z.string().min(1)).default([]),
    /** 既定の守るプログラム (svchost.exe など) に足す実行ファイル名。 */
    protected_programs: z.array(z.string().min(1)).default([]),
  }).default({}),
});

/**
 * DNS フィルタ (spec/feature/dns-filter.md)。 Excubitor が DNS を中継し、 規則に当たる名前を NXDOMAIN で止める。
 * この config は全拠点共有の方針だけ。 待ち受けるアドレスと上流は拠点ごとの env
 * (`EXCUBITOR_DNS_FILTER_LISTEN` / `EXCUBITOR_DNS_FILTER_UPSTREAM`) で、 両方を設定した拠点だけが待ち受ける。
 */
const DnsFilterSchema = z.object({
  /** false なら待ち受けも規則 API も止める (全拠点の停止スイッチ)。 */
  enabled: z.boolean().default(true),
  /** API で足す拒否規則のファイル。 相対パスは Excubitor の cwd から。 */
  rules_file: z.string().min(1).default('data/dnsfilter/rules.json'),
  max_rules: z.number().int().min(1).max(10_000).default(1_000),
  /** 期限つき規則の期限の上限 (分)。 既定 365 日。 期限を省いた規則は期限なし。 */
  max_ttl_min: z.number().int().min(1).default(525_600),
  /** 既知の DoH / 暗号化 DNS の入口 (と Firefox・iCloud プライベートリレーの canary) を止める。 */
  block_doh: z.boolean().default(true),
  /** 常に止めるドメイン (配下を含む)。 */
  blocked_domains: z.array(z.string().min(1)).default([]),
  /** 止めないドメイン (配下を含む)。 拒否のどの規則より優先する。 */
  allowed_domains: z.array(z.string().min(1)).default([]),
  /** 既定 (loopback・LAN・Tailscale・link-local) に足す、 問い合わせを受ける相手の範囲。 */
  allowed_clients: z.array(z.string().min(1)).default([]),
  /** 上流の応答を待つ時間 (ms)。 */
  upstream_timeout_ms: z.number().int().min(200).max(10_000).default(3_000),
  /** 同時に中継する問い合わせの上限。 超えたら SERVFAIL。 */
  max_in_flight: z.number().int().min(1).max(10_000).default(256),
  /** メモリに置く直近の問い合わせの件数。 */
  query_log_size: z.number().int().min(10).max(20_000).default(1_000),
});

const CatalogSchema = z.object({
  project_versions: z.record(ProjectVersionSchema).default({}),
  services: z.array(ServiceSchema),
  /** カタログ全体に適用するグローバル設定。 */
  global: GlobalSchema.optional(),
  /** メモリ監視のグローバル設定 (interval / 保持期間 / WSL)。 */
  memory_monitor: MemoryGlobalSchema.default({}),
  /** Docker Engine API の接続先 (wsl-helper 迂回用)。 */
  docker: DockerEngineSchema.default({}),
  /** 構造化履歴と Parquet ログの保持期間。 */
  retention: RetentionSchema.default({}),
  /** ログのライブ保持と日次圧縮。 */
  log_store: LogStoreSchema.default({}),
  /** 監視ループ (死活確認 / 棚卸し) の周期。 */
  monitor: MonitorSchema.default({}),
  /** 拠点間連携のピア巡回。 */
  federation: FederationSchema.default({}),
  /** 通信監視 (tshark) と Tela への一覧。 */
  netwatch: NetwatchSchema.default({}),
  /** DNS フィルタ (中継と名前の拒否)。 */
  dns_filter: DnsFilterSchema.default({}),
});

export type Service = z.infer<typeof ServiceSchema>;
export type Catalog = z.infer<typeof CatalogSchema>;
export type RequiresSecret = z.infer<typeof RequiresSecretSchema>;

export type Tier = 'saas' | 'infra' | 'personal' | 'local-app';

/** 表示順 (SaaS ランチャー → infra → personal → local-app)。 */
export const TIER_ORDER: Tier[] = ['saas', 'infra', 'personal', 'local-app'];

/**
 * サービスの tier を解決する。 catalog で明示されていればそれを使い、
 * 無ければ runtime から推定する (runtime=app → local-app、 それ以外 → saas)。
 * infra / personal は曖昧さがあるため catalog 明示を推奨 (推定は saas 既定に倒す)。
 */
export function serviceTier(svc: Service): Tier {
  if (svc.tier) return svc.tier;
  if (svc.runtime === 'app') return 'local-app';
  return 'saas';
}

export function loadCatalog(runtimeConfigPath = DEFAULT_RUNTIME_CONFIG_PATH): Catalog {
  const runtimeConfig = readRuntimeConfig(runtimeConfigPath);
  const servicesByCode = new Map<string, { service: Service; source: string }>();
  const conflictedCodes = new Set<string>();
  const currentUntrustedFragments = new Set<string>();
  const warningsSeenThisLoad = new Set(warnedUntrustedFragments);

  // 各 service definition の正本は、所有 repository 直下の excubitor.catalog.yaml だけ。
  // 1 source の破損は個別に隔離し、同 code の複数所有は危険なので service 単位で fail-closed にする。
  for (const fragment of readFragmentServicesRaw().entries) {
    const validation = ServiceSchema.safeParse(fragment.service);
    if (!validation.success) {
      logger.warn(
        {
          source: fragment.source,
          code: (fragment.service as { code?: unknown } | null)?.code,
          issues: validation.error.issues.map((issue) => ({
            code: issue.code,
            path: issue.path.join('.'),
            message: issue.message,
          })),
        },
        'invalid catalog fragment service ignored',
      );
      continue;
    }

    if (!fragment.trusted) {
      const warnKey = `${fragment.source.length}:${fragment.source}:${validation.data.code}`;
      currentUntrustedFragments.add(warnKey);
      if (!warningsSeenThisLoad.has(warnKey)) {
        warningsSeenThisLoad.add(warnKey);
        logger.warn(
          { source: fragment.source, code: validation.data.code },
          'untrusted catalog fragment service ignored',
        );
      }
      continue;
    }

    const code = validation.data.code;
    const previous = servicesByCode.get(code);
    if (previous) {
      servicesByCode.delete(code);
      conflictedCodes.add(code);
      logger.warn(
        { code, sources: [previous.source, fragment.source] },
        'conflicting service-owned catalogs ignored',
      );
      continue;
    }
    if (conflictedCodes.has(code)) {
      logger.warn(
        { code, source: fragment.source },
        'additional conflicting service-owned catalog ignored',
      );
      continue;
    }
    servicesByCode.set(code, { service: validation.data, source: fragment.source });
  }

  const services = [...servicesByCode.values()].map((entry) => entry.service);
  if (services.length === 0) {
    logger.warn('no trusted service-owned catalogs discovered');
  }
  const catalog = CatalogSchema.parse({
    ...runtimeConfig,
    services,
  });
  warnedUntrustedFragments = currentUntrustedFragments;
  return catalog;
}



