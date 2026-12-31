# Excubitor — サービス監視・設定・ログ UI + local-control client

LUDIARS 全サービスの **死活監視 / ログ集約 / 設定編集 / エラー検知 / 自動修正** を集約する
運用 UI。起動・停止・再起動は Ex backend ではなく persistent local supervisor が所有する。
一度 Concordia へ吸収 (2026-05-17) したが、責務分割
(**Concordia=AI 協調支援 / Excubitor=サービス監視**) により再稼働。Concordia で稼働実績の
あった observability 層を SQLite 化して移植した。

設計書は [`spec/plan/design.md`](spec/plan/design.md) が正本。旧
[`spec/plan/v0.1-design.md`](spec/plan/v0.1-design.md)
(Postgres + Infisical-relay 時代) は破棄。

## 構成

| モジュール | 役割 |
|--------------|--------|
| `src/catalog/` | 各サービス所有 `${ARS_ROOT}/<repo>/excubitor.catalog.yaml` を集積 + DB sync + file watch。中央 service catalog と fallback は持たない。内容 hash cache / last-known-good / polling fallback で source 単位に障害を隔離する。Excubitor 固有設定は `excubitor.config.yaml`。詳細 [`catalog/FRAGMENTS.md`](catalog/FRAGMENTS.md) |
| `src/scanner/` | 監視ループ 2 本 (`loop.ts`)。死活確認 `health-loop.ts` (既定 60 秒、HTTP/TCP/プロセス/port の probe → DB + health キャッシュ `health-cache.ts`) と棚卸し `inventory-loop.ts` (既定 5 分、docker / git / 版)。git は `.git` 直読み (`git-fs.ts`) + checkout ごとに `git status` 1 回 (`git-inventory.ts`)、プロセス一覧は process snapshot を流用。周期は `excubitor.config.yaml` の `monitor:`。design.md §18 |
| `src/local-control/` | versioned IPC、persistent supervisor、`excubitorctl` client、状態永続化 |
| `src/control/` | supervisor が利用する service adapter。HTTP route は local-control IPC の proxy |
| `src/process/` | supervisor 配下の spawn/stop/reconcile primitives。backend から直接所有しない |
| `src/log/` | docker-tail / file-tail (Vestigium JSONL, 共有ルート `logs-root.ts` 配下の `<code>/` を全サービス自動発見) / process-log-tail → log bus + error-detector + SSE (`/logs` 単一/横断, `/logs/recent`) |
| `src/scanner/ports.ts` | ポート衝突検知 (netstat/ss/tasklist 解析 → 重複宣言 / LISTEN 占有 / foreign 衝突)。 `/api/v1/ports` |
| `src/docker/` | Docker Engine API クライアント (子プロセス無し)。 `docker ps` / `docker stats` の置換。 wsl-helper ハンドルリーク対策、 spec/feature/docker-engine-api.md |
| `src/memory/` | メモリ + **CPU** 監視。 プロセスツリー RSS / docker stats / WSL / **マシン全体 (host)** を周期サンプリング → 時系列 + leak 検知。 CPU% は累積 tick の tick 間 delta から算出 (`cpu-rate.ts`)。 `/api/v1/memory/summary` (services/wsl/host) |
| `src/netwatch/` | **通信監視**。 tshark (Wireshark CLI) を子プロセスで起動し、 DNS 応答 / TLS・QUIC の SNI / HTTP Host / TCP SYN のフィールドだけを読んで (ペイロードなし) 通信先にドメインと国 (Wireshark の MaxMind) を付け、 `home_country` 以外を国外としてマーク。 キャプチャは env `EXCUBITOR_NETWATCH_INTERFACE` を設定した拠点だけ。 `/api/v1/netwatch/status`・`/destinations`、 Tela 用一覧 `data/netwatch/overlay.telalist` (`TELA_LIST_VIEW 1`)。 送信元プロセスを netstat -ano と突き合わせて特定し、 サービス (とその子孫) の通信を外し、 サービス以外の怪しい通信 (IP 直接 / 許可外ポート) を判定する (検知は止めない)。 遮断は人が `/api/v1/netwatch/blocks` で登録した IP・CIDR / プログラムだけを、 管理者が導入した SYSTEM の同期タスク (`scripts/install-netwatch-firewall.ps1`、 保護された %ProgramData% の写しを実行) が Windows ファイアウォールのグループ `Excubitor-netwatch` に外向き Block で反映する (期限付き、 LAN・Tailscale などは拒否)。 spec/feature/network-watch.md |
| `src/dnsfilter/` | **DNS フィルタ**。 Excubitor が UDP / TCP の DNS を受けて上流 1 つへそのまま中継し、 規則に当たる名前 (配下を含む) には NXDOMAIN を返す。 判定は許可 (`allowed_domains`) → API の規則 → `blocked_domains` → 既知の DoH (Firefox / iCloud の canary を含む)。 待ち受けと上流は拠点ごとの env `EXCUBITOR_DNS_FILTER_LISTEN` / `EXCUBITOR_DNS_FILTER_UPSTREAM` (両方ある拠点だけ、 上流は IP 1 つで別経路へ逃げない)。 問い合わせを受けるのは loopback・LAN・Tailscale だけ (範囲外は捨てる)。 直近の問い合わせはメモリだけ。 `/api/v1/dns-filter/status`・`/queries`・`/rules`。 解決したアドレスは通信監視の名前付けへ渡す。 PC の DNS の切り替えは管理者が `scripts/set-dns-excubitor.ps1`。 IP 直打ちは止まらない (netwatch の検知と遮断の担当)。 spec/feature/dns-filter.md |
| `src/update/` | git pull (更新適用、 pull 後に submodule を記録済みの版へ同期) + アップデート/ブランチ状況確認 (`/api/v1/services/:code/update`・`/branches`・`/api/v1/updates`) |
| `src/federation/` | **拠点メッシュ**。 各拠点の Ex が Tailscale / Cloudflare Mesh 上で互いをピア登録 (remote_peers) し、 相手の health (担保サービス + キャッシュ済み死活 + つながり + 拠点情報 + 依頼の履歴) を巡回キャッシュ (`peer-poller.ts`)。 疎通は相互登録が要る (自分の token で署名し、相手が登録済みピアの token で検証、`peer-auth.ts`)。 集約は `/api/v1/federation/mesh`、 担保の拠点別上書きは `/api/v1/federation/coverage/:code`。 拠点への依頼 (更新 / 再起動 / デプロイ / 反映 / 起動 / 停止、 Ex 自身も) は `operations/` (1 件ずつ実行、 自己再起動は supervisor handoff、 外部に出られない拠点は依頼元から git bundle)。 他拠点向け公開面 (`/api/v1/federation/health\|node\|operations\|git/bundle`) は拠点間専用リスナー (`listener.ts`) にだけ載せる。 spec/feature/federation-mesh.md |
| `src/cf-tunnel/` | **Cloudflare Tunnel ルート管理ブローカー**。 CF API トークンを外へ出さず public hostname ルート (ingress) を list/add/remove (`/api/v1/cf-tunnel/routes`)。 変更は allowlist (env `EXCUBITOR_CF_TUNNEL_ALLOWED_HOSTNAMES` → config store 設定) の hostname のみ (fail-closed)、 catch-all は保護。 CF API トークンは Vault (WebUI「環境変数」) の `CF_API_TOKEN` / `CF_ACCOUNT_ID` から読む (env 直指定が優先、Infisical は使わない)。 allowlist は設定 UI (`/api/v1/config/cf-tunnel`) でも編集可。 spec/feature/cf-tunnel-routes.md |
| `src/vault/` | **Vault** (Infisical の置き換え)。 本社が暗号化した環境変数とサービスごとの「使用する環境変数」を `vault.json` に持ち、 起動時に env 注入 (最優先)。 鍵は DPAPI / 0600 ファイル。 拠点は取得元ピアを設定して本社から受け取り、 控えを持つ。 `/api/v1/vault/shared` は共有マーク付きの値を読み書きする。 spec/feature/vault.md |
| `src/secret-launcher/` | native exe へ秘密を渡す起動ラッパー。 起動ユーザーだけが読めるフォルダ (`%LOCALAPPDATA%\LUDIARS\secret-launch\<名前>`) に一時ファイルを書いてパスだけを渡し、 準備・終了・失敗のどれでも消し、 次の起動で残りを掃除し、 出力から値を隠す。 spec/feature/secret-launcher.md |
| `src/local-postgres/` | **管制の PC の Postgres 18** (catalog `pg-local`、Concordia / Revisor の DB)。 EDB の zip を版と SHA-256 で固定して導入し、 initdb (builtin C.UTF-8・SCRAM・loopback だけ・ログに文と値を出さない)、 仮想アカウントの Windows サービスとデータの ACL (管理者の手順)、 ロールと DB を作る。 パスワードは superuser も含めて本体が乱数で作って Vault の secret に入れ (人が入れる秘密は 0)、 起動ラッパー経由で initdb / psql に渡し、 `CONCORDIA_DATABASE_URL` / `REVISOR_DATABASE_URL` を作ってサービスに紐付ける。 Vault を書くのは本体だけなので、 CLI (`npm run local-postgres`) はループバックの `/api/v1/local-postgres` を呼ぶ。 spec/feature/local-postgres.md |
| `src/garnet-app/` | **管制の PC のアプリ用 KVS** (catalog `garnet-app`、Concordia / Revisor の KVS)。 共有の `garnet` とは別の Garnet 2.2 (net10.0) を、 .NET 10 ランタイムと一緒に版と SHA-256 で固定して `%LOCALAPPDATA%` に導入し、 メモリだけ (AOF・チェックポイント・storage tier なし、 作業フォルダが空でなければ起動しない)・`--memory` の上限・loopback だけで動かす。 ユーザーは `concordia` / `revisor` (default は無効、 admin・dangerous を除く)。 パスワードは本体が乱数で作って Vault の secret に入れ (人が入れる秘密は 0)、 `garnet-app` にはハッシュだけを渡し、 起動ラッパーの一時ファイルの ACL で起動する。 `CONCORDIA_KVS_URL` / `REVISOR_KVS_URL` をサービスに紐付ける。 CLI は `npm run garnet-app`、 API はループバックの `/api/v1/garnet-app`。 spec/feature/garnet-app.md |
| `src/pg-test/`・`src/garnet-test/`・`src/test-clusters/`・`packages/test-db/` | **テスト用の Postgres と KVS** (catalog `pg-test`・`garnet-test`)。 `pg-local`・`garnet-app` と同じ固定版のバイナリで、 データ・ポート・資格情報は別。 `pg-test` は起動のたびに空から initdb し、 その起動だけの superuser で `CREATEDB` だけのロール `ludiars_test` を作って superuser のパスワードを捨てる。 `garnet-test` は `garnet-app` と同じ起動 (メモリだけ、 ハッシュだけの ACL)。 資格情報は本体が乱数で作って Vault の secret に入れ (`npm run test-clusters -- credentials`、 API `/api/v1/test-clusters`)、 `TEST_DATABASE_URL` / `TEST_KVS_URL` は `revisor` にだけ紐付ける。 `packages/test-db` は使い捨ての DB (ひな形からの複製)・キーの接頭辞を作って消す共通の道具 (vitest / node:test、 env が無ければ失敗)、 使う側へは `vendor.mjs` で `lib/test-db` に写す。 GitHub Actions の雛形つき。 spec/feature/test-clusters.md |
| `src/pg-backup/` | **`pg-local` の夜のバックアップ** (catalog `pg-backup`)。 常駐して予定の時刻 (保存期間の掃除の後) に 1 晩 1 回、 backup_reader で snapshot を取って行数を数え、 同じ snapshot で `pg_dump -Fc` (保存期間の短い表は行を除く) を AES-256-GCM の塊ごとの認証で暗号化して `%LOCALAPPDATA%\LUDIARS\pg-backup` に置く。 鍵は本体が乱数で作って Vault の secret に入れる (`npm run pg-backup -- key`、 人が入れる秘密は 0)。 世代は成否に関係なく経過時間で消し (job と本体の両方)、 世代の日数がバックアップに入るデータのいちばん短い保存期間を超えると job は起動しない。 戻す練習 (`drill`: 別の DB に戻して件数を比べて消す) と戻す手順 (`restore` → 掃除と再消去の `step` → `publish` で入れ替え → `discard`)。 API はループバックの `/api/v1/pg-backup`。 spec/feature/pg-backup.md |
| `src/aws-compute/` | **AWS 計算ジョブ**。登録された EC2 / ECS Fargate 実行先を Vault の資格情報で起動・照会・停止する。SQLite 台帳、期限監視、実行先ごとの孤立資源棚卸しを持つ。ループバックの `/api/v1/aws-compute`、MCP、WebUI「AWS 計算」から操作する。 spec/feature/aws-compute.md |
| `src/colab/` | Colab 拠点ランナー。登録済みプログラムの本人同席実行、SQLite 履歴、期限停止、Cr メッシュ経由の成果回収。 [仕様](spec/feature/colab-site-runner.md) |
| `src/mcp/` | MCP サーバ (stdio, `npm run mcp`)。 稼働中 backend を叩きログ/死活/ポート/メモリCPU を公開 + 制御 (control/update/branch/federation) |
| `src/remote-mcp/` | **Duet (claude.ai) 向けリモート MCP**。別プロセス (catalog `excubitor-remote-mcp`、既定で停止、loopback のみ)。OAuth の認可サーバ兼リソースサーバ (PKCE S256、事前登録 client 1 件、refresh rotation)、本人確認は `/oauth/authorize` の Cloudflare Access JWT + email 許可リスト。ツールは一覧・状態・起動・停止・再起動 (停止・再起動は確認 token の 2 段階)・Concordia の spawn。許可リストは `excubitor.config.yaml` の `remote_mcp:` (`"*"` で全サービス)。本人の email は Vault env、Access の team/AUD は runtime-config から読む。停止・全失効は `npm run remote-mcp:ctl`。公開手順と未実装は spec/feature/remote-mcp-duet.md §12–13 |
| `src/auto_fix/` | error_task から Claude Code CLI を spawn して修正 PR まで |
| `src/release/` | リリースマニフェスト (`releases/*.yaml`) から自己完結ランナブル配布物を焼く (build→assemble→launcher→archive)。 spec/release.md / `npm run release` |
| `src/service-runner.ts` | local-control supervisor entrypoint |
| `src/server.ts` | monitor/config/log backend entrypoint。`bootObservability()` + Hono serve |
| `frontend/` | Monitor / Catalog / Errors の Web UI (Vite + React) |
| `native/` | **C++ 移行** (計画 [`spec/plan/native-migration.md`](spec/plan/native-migration.md))。 CMake・C++23、 Lapilli native は `lib/lapilli` サブモジュールを使う。 段1の `excubitorctl` (Node 版と出力一致、 `native/tests/parity/ctl-parity.mjs`) 、段0・段2の `ex-native` (catalog・config.enc・Vault・子の環境変数を読む `dump catalog` / `dump env`、PC の実データで `native/tests/parity/common-parity.mjs` が一致)、段3a の監督役の IPC サーバー (`native/src/supervisor/`、`supervisor-ipc-parity.mjs` で Node のサーバーと一致)、段3b のプロセスの見分けと引き取り (`native/src/process/`、`process-parity.mjs` で PC の実プロセスと一致)。 Node 版の正解は `scripts/native/dump.ts` (読むだけ)。 Node 側の移植済み部分を変えたら C++ 側か正解も同じ PR で直す。 [README](native/README.md) |

## 技術スタック

- Node.js >= 22 / TypeScript (ESM, tsx watch)
- Hono + @hono/node-server (backend **17332** / `EXCUBITOR_PORT`、loopback only)。拠点間専用リスナーは **17335** (catalog の `ports` role federation、`EXCUBITOR_FEDERATION_LISTEN` 設定時のみ、メッシュ側アドレスにだけ bind)
- **SQLite** (better-sqlite3 + drizzle-orm)。DB は `data/excubitor.sqlite`
- frontend: React。production WebUI は backend **17332** から配信し、Vite dev server のみ **17333**
- ログ: pino / Vestigium (`@ludiars/vestigium`)

## 起動と制御

```bash
npm install
npm --prefix frontend install
npm run build
npm --prefix frontend run build
npm run service    # persistent supervisor の foreground/dev 起動

# 別ターミナル。package bin 導入済みなら excubitorctl でも同じ
npm run ctl -- excubitor status --json
npm run ctl -- excubitor restart --json
npm run ctl -- service concordia restart --json
npm run ctl -- service concordia kill-port --port=17332 --json
```

- `start-excubitor.bat` は build 後に `npm run ctl -- excubitor start --json` を実行する。
- mutating CLI は supervisor 不在時に導入済みの OS service manager へ起動を要求する。
  CLI の子として supervisor を直接 spawn しない。Web API は起動を試みず 503 で fail-fast し、
  backend 内 process manager へ silent fallback してはならない。常用 supervisor は OS service が所有する。
- OS service definition は絶対パスの Node + `dist/service-runner.js` を起動する。
  npm / PowerShell wrapper を挟まず、custom service name は検証済みの `--service-name=<name>` で渡す。
  Windows だけは Task の action を窓無しランチャー (`scripts/windows-hidden-launcher.cs` を install 時に
  `data/excubitor-hidden-launcher-<hash>.exe` へビルド) にし、Node をその引数で渡す。node.exe を直接起動すると
  起動のたびにコンソールが確保され、既定ターミナルへの引き渡しで窓が一瞬出る (neco 2026-10-11、design.md §17.7)。
  ランチャーは GUI subsystem で Node を CREATE_NO_WINDOW で起動して終了を待つだけで、Node は Task の Job に残る。
  導入済みの Task は `scripts/set-service-headless.ps1` で action だけ書き換える (手で足した Node 引数を保つ)。
- サービスや Excubitor の再起動の前に `excubitorctl preflight [<code>...]` で、足りない物を何も変えずに全部調べられる (C++ 版だけ。[仕様](spec/feature/startup-preflight.md))。
- Windows installer は `excubitorctl` と同じアカウント・Limited権限の scheduled task を作る。
  Integrity Level が通常CLIと異なるWindows Service/NSSMはlocal-control ownerとしてサポートしない。
  named pipe は account + `EXCUBITOR_SERVICE_NAME` ごとに分離する。
- 同名の旧 Windows Service/NSSM を検出した installer は既定で fail-fast し、停止・削除・task 上書きを
  行わない。移行は elevated PowerShell の `scripts/install-service.ps1 -MigrateLegacyService` に限り、
  旧登録を保持したまま停止・無効化する。task 起動失敗時は旧 start mode/state を復旧する。
- `scripts/uninstall-service.ps1` は既定で scheduled task だけを削除する。旧 Windows Service を戻す操作は
  migration record を使う明示的な `-RestoreLegacyService` とし、NSSM service を黙示的に remove しない。
- Web control API は local tool proxy。UI の制御エラーには同等の `npm run ctl -- ...`
  fallback command を表示する。
- emergency (`kill-port` / `claude-port-fix`) も local supervisor の service queue を通す。
- JSON mode は stdout に protocol response だけを出し、診断は stderr に出す。

## tier (ローカルアプリ / SaaS の挙動分離)

catalog の各サービスは `tier` でデプロイ/挙動クラスを分ける (SaaS ランチャーから着手):

| tier | 対象 | 扱い |
|------|------|------|
| `saas` | デプロイするバックエンド Web サービス | SaaS ランチャーの既定対象 |
| `infra` | LUDIARS 共有インフラ (infra/ の DB / queue 等) | SaaS の依存として起動 |
| `personal` | 本人 PC 専用ツール (Memoria local / Concordia / Conciliator / Quaestor / Custos) | SaaS ランチャー対象外 |
| `local-app` | ネイティブ/デスクトップ製品 (runtime=app) | 別系統 (ローカルランチャー) |

- 解決は `serviceTier()` (catalog 明示 → 無ければ runtime 推定、 既定 saas)。
- ランチャー plan は `GET /api/v1/launch/plan?tier=saas,infra` で絞り込む。
- **フロントエンドは catalog から除外** (フロント統合=Corpus)。 backend 単独になった論理サービスは
  管理名から役割サフィックス (`-backend` 等) を外し純粋名にする (cernere / actio)。
- サービス固有の静的 env は catalog の `env:` で注入 (例 discutere `BACKEND_PORT: "3110"` で
  Nuntius(3100) との port 競合を回避)。 優先順位: topology < `env:` < secret。
- 他拠点で動くサービスへ全サービスを向けるときは拠点ごとの env `EXCUBITOR_TOPOLOGY_HOSTS`
  (`code=host,...`、例 `cernere=100.84.227.24`) で topology の host を上書きする (`<CODE>_URL` と
  `provides` の `${host}` に効く)。catalog は全拠点共有なので拠点差は catalog に書かない。不正な値は警告して無視する。
- runtime=native は自分自身が実行ファイルのサービス (例: Conflux の `bin/conflux`)。`cwd` 起点の `exec` を `exec_args` で shell なしに直接起動し、スクリプトや見つからない実行ファイルは preflight で設定エラーにする。pid・生成時刻・実行ファイルのパスが記録と一致したときだけ再起動後も管理下に戻し、health では宣言 port の待ち受け pid が記録した pid と一致することも確かめる (spec/plan/breakaway-launcher-process-ownership-fable-packet.md の「実装: runtime native」)。
- runtime=app は port を持たないため、 `process_match` (image 名) で host プロセススキャンし
  「Excubitor 外から起動した実体」 の生存も死活に反映する (scanner/host-process.ts)。

## 注意

- 通常起動・secret-agent は Vault-only。Infisical の接続・移行 import・設定画面は廃止。
  secret-agent の token はサービスごと (Ex が起動するサービスには env `EXCUBITOR_AGENT_TOKEN` で渡す)。
  旧共有 token は `EXCUBITOR_SECRET_AGENT_LEGACY_TOKEN=reject` まで互換で受ける。config.enc / remote_peers の
  master 鍵は KeyStore (DPAPI / 0600) に置く (spec/feature/local-secret-hardening.md)。
  共有／プロジェクト binding と source peer の詳細は spec/feature/vault.md を参照。
- 子の stdout/stderr は pipe ではなく **ファイル fd** に向ける (`data/process-logs/<code>.{out,err}.log`)。
  backend が落ちても子が EPIPE で死なない。ライブログ/エラー検知は backend 復旧後に tail へ再接続する。
  上限 (`EXCUBITOR_PROCESS_LOG_MAX_MB`、既定 32MB) 超過分は open (=サービス起動/再起動) 時に
  `<file>.1` へローテーション (稼働中の rename は不可のため open 時のみ)。
- 起動のたびに Excubitor 自身がこのプロセスログへ起動記録を追記する (`src/log/lifecycle-log.ts`、行頭 `[excubitor]`)。
  out 側に build 開始・`===== start` (command / cwd / version / 起動方式)・`spawned pid=`、err 側に
  ビルド失敗と起動失敗を `[excubitor-start-failure]` 付きで書く。既定エラールール "Excubitor start failure"
  がこの印でエラータスクを作るので、起動失敗はログ画面とエラー一覧で見える。
- **win32 の managed service は必ず Job Object 脱出 spawn (job-breakaway) で起動する**。supervisor は Scheduled Task の Job 内で動き `detached: true` では子が Job を継承するため、WMI (Win32_Process.Create) 経由で Job 外に生成し pid を adopted 管理に載せる (`src/process/breakaway-spawn.ts`、判定は `src/process/spawn-strategy.ts`)。win32 で child 起動 (supervisor の直接の子) を選ぶ手段は無い。旧 `EXCUBITOR_SPAWN_STRATEGY` は読まず、残っていれば warn を 1 回出す (design.md §17.6)。なお 2026-09 に supervisor の再起動・死亡で配下が全滅した直接の原因は Task の Job ではなく、Node (libuv) が `detached` なしの子を親の寿命に縛る Job だった。managed service は launcher の寿命から切り離して起動する (2026-10-11 からは下記の窓無しコンソール起動で満たす)。supervisor が死んでもサービスは残り、再起動時は reconcile が生存 pid を再採用して何もしない。
  **WMI で出すのは短命 launcher (`src/process/breakaway-launcher.ts`) だけ**で、実プロセスを起動し実 pid を返したら即終了する。起動を `cmd.exe /c "... 1>>log"` の形でコマンドラインに永続化しない (cmd.exe の `>>` は書き込み共有を許さずログを掴むため、残骸が次の起動を無出力で即死させていた。design.md §17.4)。
- **サービスは窓の無いコンソール (CREATE_NO_WINDOW) を持たせて起動する** (`src/process/hidden-console-spawn.ts`、design.md §17.7)。
  Node の `detached` (DETACHED_PROCESS) で起動するとサービスはコンソールを持たず、配下の git / cmd 等が起動のたびに
  新しいコンソールを確保して窓が一瞬出る。SW_HIDE のコンソールも既定ターミナル (Windows Terminal) への引き渡しで窓が出る。
  WMI の launcher は `CreateFlags=8` でコンソールを持たない。Excubitor 自身の起動はすべて `windowsHide: true` でコンソール窓を出さない。 既存 start-<service>.bat (pull/build/dev 一式) は
  catalog の `start_script` に絶対パスを置けば `command` より優先してヘッドレス起動する。
- **supervisor 自身のログは `data/process-logs/excubitor-supervisor.log`** (`src/local-control/supervisor-log.ts`)。
  Task 起動では stdout がどこにも繋がらないためファイルにも書く。想定外の例外・拒否は fatal を同期書き込みしてから
  exit(1) し、再起動は Scheduled Task に任せる (`RestartCount 999` / 1 分間隔。旧 3 回は過負荷で使い切り、
  2026-10-29 に朝まで停止した)。導入済みの Task は再インストールで設定が変わる。
- **LogSafeMode** (`EXCUBITOR_LOG_SAFE_MODE=1` / `--no-logs`): file-tail / process-log-tail /
  error-detector / parquet 圧縮を止め、自身の pino も warn へ落として起動する。 ログ I/O 起因の
  障害切り分け用 (監視/制御/WebUI/ログ読み出しは動く)。 状態は `/health` の `log_safe_mode`。
- `uses_corpus` (catalog) は UI から `service_prefs` (DB) で上書きできる。 起動セットに含めると Corpus を自動補完。
- `autostart` も拠点ごとに `service_prefs.autostart` で上書きできる (`PUT /api/v1/services/:code/autostart-pref`
  `{ autostart: true | false | null }`、null で catalog に戻す)。例: Cernere は GROMAC でだけ常駐させる。
- 宣言ポートの採用 (reconcile) は docker の転送プロセス (OrbStack / Docker Desktop / vpnkit / docker-proxy 等) を
  サービスの実体として採らない。採ると stop / restart が全コンテナを止める。
- 宣言ポートを `tailscale serve --tcp` で tailnet へ転送するサービスは、catalog に特例フラグ `tailscale_serve: true` を付ける。
  付けたサービスだけ、tailscaled が Tailscale のアドレス (100.64.0.0/10・fd7a:115c:a1e0::/48) で持つ同じ番号の待ち受けを
  占有に数えない (起動前ガード・reconcile・preflight・kill-port・表示・port 死活。`src/scanner/tailscale-serve.ts`)。
  フラグが無いと起動前ガードが tailscaled を止めにいく。design.md §17.4.3。
- update / deploy の git 取り込みは cwd を含む checkout の root で行い (cwd が `Cernere/server` のようなサブディレクトリでも可、
  2 段まで・ワークスペース root は採らない)、依存の install は cwd で行う。
- **他拠点連携 (federation)**: ピアの認証は各ノードの mesh token (secret-agent の token とは別、
  `EXCUBITOR_MESH_TOKEN` or `mesh.token`。初回は旧 agent token の値で作る) を Bearer で交換する。
  token は `/api/v1/federation/self` では返さず、`npm run agent-token -- mesh` で取り出す
  (spec/feature/local-secret-hardening.md)。 ローカル DB (remote_peers) に
  相手の base_url + token を保存するため (token は at-rest 暗号化) DB ファイル自体を機密扱いにする。 他拠点向け公開面
  (`/api/v1/federation/` の health / node / operations / git/bundle) だけが token + 相互登録の署名で開き、 ピア管理 (CRUD) は loopback 依存。
  拠点名は `EXCUBITOR_NODE_NAME` (既定 hostname)。 拠点間通信は Tailscale / Cloudflare Mesh のプライベート網だけで行う
  (各拠点は外へ出られない前提)。 他拠点から届く口は拠点間専用リスナー (`EXCUBITOR_FEDERATION_LISTEN` にメッシュ側
  アドレス、 0.0.0.0 / :: は起動拒否、 接続元は `EXCUBITOR_FEDERATION_ALLOW_CIDRS` 既定 100.64.0.0/10 等) だけで、
  本体 17332 は loopback のまま。 ヘルスは各拠点がキャッシュした値を返し、 画面・API を開いても probe も拠点間通信も増えない。
  担保は既定 = 自拠点 catalog の有効サービス、 拠点差は DB (`federation_coverage_prefs`) で上書きし catalog には書かない。
  疎通は **相互登録が必須**: 呼び出し側は相手の token を Bearer に載せ、自分の token で要求を HMAC 署名する。受け側は
  自分が登録しているピアの token で検証できた要求だけ通す (未登録は 403 `peer_not_registered`、時刻窓 ±5 分 + nonce で再送拒否)。
  拠点への依頼は非同期 (202 + 依頼 id)。履歴は DB (`federation_operations`)。update / deploy の取得元は拠点ごとの
  env `EXCUBITOR_UPDATE_SOURCE` (`origin` 既定 / `mesh` = 依頼元から git bundle)。旧同期 API (federation control/update) は廃止。
- catalog の全サービス化 (dev.ps1 16 サービスの autostart 登録) と Corpus コネクタ・dev.bat 移行は
  設計書 §9 の Phase C/D で対応予定。 ローカルアプリ (local-app) の catalog 追加 (#90) は exec
  パスを各リポのビルド出力で実在確認してから (hora-app 以外は follow-up)。

## Health の絶対ルール

health のリクエスト経路に DB 照会、PR/レビュー取得、履歴集計、外部通信、プロセス起動、ファイル走査を追加しない。状態はバックグラウンドで収集してメモリへ公開し、health はキャッシュとプロセス識別情報だけを返す。初回未取得と古い観測を明示し、要求時の再収集へフォールバックしない。認証のピア情報もメモリ参照し、変更・失効時は即座に更新する。詳細: spec/feature/service-overview.md#SPEC-EX-HEALTH-CACHE-ONLY。
