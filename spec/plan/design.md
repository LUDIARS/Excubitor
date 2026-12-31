# Excubitor 再稼働 設計書 (v0.2)

> 本書は 2026-05-31 起草。 2026-05-17 に obsolete 化し Concordia へ吸収された Excubitor を、
> **「LUDIARS サービス監視・運用コア」専用サービス** として再稼働させるための設計。
> 旧 `spec/v0.1-design.md` (Postgres + Infisical-relay 時代) の設計は破棄し、本書を正本とする。
>
> **2026-07-12 lifecycle amendment:** persistent local supervisor と `excubitorctl` を
> lifecycle の正本とする。本節の変更および §16 は、Ex backend が process lifecycle を
> 所有すると記した旧 §§6 / 12 / 15 より優先する。
>
> **2026-08-04 catalog ownership amendment:** service definition の正本は各所有リポ直下の
> `excubitor.catalog.yaml` のみ。中央 service catalog と fallback は禁止する。本 amendment は
> `catalog/services.yaml` を正本とした旧記述より優先する。Excubitor 固有の運用 policy は
> `excubitor.config.yaml` に分離する。

---

## 1. 背景と目的

### 1.1 きっかけ

現状 LUDIARS のローカル開発では `E:/Document/Ars/dev.bat` → `dev.ps1` で対象サービスを選択し、
各サービスを別ウィンドウで `npm run dev` 起動している (16 サービスのトグル選択 UI)。
これは「並べて起動するだけ」で、以下が手作業 / 不在のまま:

- 起動後の死活確認 (落ちたウィンドウを目視)
- ログの集約 (ウィンドウを個別に見る)
- エラー検知・通知 (なし)
- 再起動 (ウィンドウを閉じて起動し直す)
- 一括起動順序 / 依存 (なし)

Corpus が大規模 Hub の役割を担っていくにあたり、サービスの lifecycle と観測を一貫した
ローカル契約で扱う必要がある。ただし HTTP server の停止を lifecycle 停止へ波及させないため、
**起動 / 再起動は local supervisor、ログ集約 / エラー検知 / 死活モニターは Ex backend**
という process boundary を設ける。

### 1.2 責務分割の決定 (2026-05-31)

ユーザ判断により責務を明確に分離する:

| サービス | 責務 |
|---|---|
| **Concordia** | **AI 協調支援に専念** — multi-agent session の協調・記録・chat・persona・report・delegation。LLM セッションの世界。 |
| **Excubitor backend** (本書) | **サービス監視・設定・ログ UI** — catalog / 死活監視 / ログ集約 / 設定編集 / エラー検知 / 自動修正。lifecycle API は local supervisor への proxy。 |
| **Excubitor local supervisor** | **lifecycle authority** — Ex 自身と catalog service の start / stop / restart / status、restart policy、PID/process handle、operation serialization。 |
| **Corpus** | 大規模 Hub。 Excubitor にコネクタ接続し、運用情報を集約フロントに載せる。 |

→ 2026-05-17 に Concordia へ吸収した observability 層を **Concordia から抜いて Excubitor に戻す**。
ただし**ゼロからの再構築ではなく、Concordia 上で稼働実績のあるコードを移植する** (decision-metrics:
作業コスト最小・解決度同等。再実装は二重実装になり非推奨)。

---

## 2. スコープ

### 2.1 In scope (v0.2)

1. **catalog** — 各サービス所有 `excubitor.catalog.yaml` を source ごとに検証・cache・監視して集積する。
2. **scanner** — docker / プロセス / git / package version の周期スキャン → 死活 state。
3. **local-control** — persistent supervisor + versioned IPC + `excubitorctl`。API/UI は同じ IPC の proxy。
4. **process** — supervisor が `autostart`、secret 注入、restart policy を所有。backend は状態を観測する。
5. **log** — docker-tail / file-tail (Vestigium JSONL、 共有ログルート配下の `<code>/` を全サービス自動発見) / process-log-tail を log bus に集約 + 保存。
6. **error** — error_rules でパターン検知 → error_tasks triage キュー + 通知。
7. **auto_fix** — error_task から Claude Code CLI を spawn し修正 PR まで (任意)。
8. **Web UI** — Monitor / Catalog / Errors / LogsDrawer (Concordia から移植)。
9. **Corpus コネクタ** — Excubitor が multi-hub backend を公開し、Corpus が運用情報を集約。

### 2.2 Out of scope (v0.2)

- 旧 Excubitor の **Infisical-relay** (secret CRUD を 1 か所から)。各サービス自前 fetch のまま。
- リモートホスト常駐 agent (hosts テーブルは残すが、当面 localhost 1 ホスト運用)。
- reviews (`/ludiars-review` 連携) — Concordia 側に残すか Excubitor に移すかは §7 で別途判断。
- `dev.ps1` の対話 UI 撤去 — 当面は併存させ、Excubitor 安定後に段階移行。

---

## 3. アーキテクチャ

### 3.1 全体像

```
operator ── excubitorctl ──┐
                           ├── versioned local IPC ── persistent supervisor
Web UI ── control API ─────┘                              │
                                                        ├── Ex backend :17332
                                                        └── catalog services

Corpus ── HTTP ── Ex backend ── scanner / log / error / config / SQLite
                       └────── control routes are IPC proxies only
```

supervisor は Ex backend と別プロセスであり、backend の HTTP listener や event loop が停止しても
CLI から利用できる。CLI と API が process manager を別々に呼ぶ二重 writer は禁止する。

### 3.2 技術スタック (Concordia 観測層と同一)

- ランタイム: Node.js >= 22, TypeScript (ESM, tsx watch で hot reload)
- HTTP: Hono + @hono/node-server
- DB: **SQLite** (better-sqlite3 + drizzle-orm)。 Concordia で SQLite 化済みの schema をそのまま流用。
- catalog: js-yaml + zod
- ログ: pino / Vestigium (`@ludiars/vestigium`) JSONL reader
- Web: React + Vite + Tailwind + Foundation UI (Concordia web から該当ページを移植)
- 起動: supervisor=`npm run service`、client=`npm run ctl -- ...` / `excubitorctl ...`

### 3.3 ポート割当

PORT-MAP では旧 Excubitor の 17331 は Concordia web に再割当済み。**17332 / 17333 が空き**なので:

| プロセス | port | env | 備考 |
|---|---|---|---|
| Excubitor backend | **17332** | `EXCUBITOR_PORT` | loopback only |
| Excubitor web | **17333** | (vite.config) | loopback only |

→ `infra/PORT-MAP.md` を更新する (本 PR には含めず、移植実装 PR で行う)。

---

## 4. モジュール構成 (移植元 = `Concordia/src/observability/`)

そのまま移植 (パスを `src/observability/` → `src/` に戻す):

| Excubitor (新) | 移植元 (Concordia) | 内容 |
|---|---|---|
| `src/catalog/{loader,fragments,sync,watcher}.ts` | `observability/catalog/` | service-owned catalog 集積 + DB sync + file watch/polling |
| `src/scanner/{docker,git,host,loop,sync}.ts` | `observability/scanner/` | 周期スキャン → state / git / version |
| `src/control/{manager,docker-compose}.ts` | `observability/control/` | start / stop / restart |
| `src/process/{manager,autostart,dev-process-md,inject}.ts` | `observability/process/` | 子プロセス管理 + 一括起動 + secret 注入 |
| `src/log/{bus,docker-tail,file-tail,process-log-tail,error-detector,vestigium-reader}.ts` | `observability/log/` | ログ集約 + エラー検知 |
| `src/auto_fix/{runner,investigate,seed}.ts` | `observability/auto_fix/` | 自動修正 |
| `src/db/{client,schema}.ts` | `observability/db/` | SQLite client + drizzle schema |
| `src/app.ts` | `observability/index.ts` の router 部 | Hono router |
| `web/src/pages/{Monitor,Catalog,Errors}.tsx` + `components/LogsDrawer.tsx` | `Concordia/web/src/...` | Web UI |
| `excubitor.config.yaml` | 新規 | Excubitor 固有の監視・保持・ログ policy。service definitions は禁止。 |

### 4.1 新規 / 改修モジュール

| モジュール | 内容 |
|---|---|
| `src/server.ts` | Excubitor 単独の bootstrap (Concordia の `bootObservability()` 相当を main 化)。 |
| `src/hub/backend.ts` | **Corpus multi-hub backend** エンドポイント (§7)。 |
| `src/notify/` | エラー通知のアダプタ。 当面は Vestigium ログ + (任意) Concordia chat / Nuntius へ webhook。 |

---

## 5. データモデル

Concordia で SQLite 化済みの schema (`observability/db/schema.ts`) をそのまま採用。 主テーブル:

| テーブル | 役割 |
|---|---|
| `hosts` | 監視ホスト (当面 localhost 1 行)。 |
| `services` | catalog snapshot (code unique + catalog_snapshot JSON)。 |
| `service_instances` | インスタンス状態 (state / pid / docker_id / git_branch / git_hash / port / package_version)。 |
| `liveness_history` | 死活プローブ履歴 (ok / latency_ms)。 |
| `service_instance_logs` | 集約ログ行 (ts / level / line)。 |
| `error_rules` | 検知ルール (pattern / pattern_type / severity / service_codes)。 |
| `error_tasks` | エラー triage キュー (state: open/ack/resolved/dismissed/snoozed + auto_fix_state)。 |
| `auto_fix_runs` | 自動修正実行ログ (branch / commit / pr_url / verify_result)。 |
| `audit_log` | 操作監査 (actor / action / target)。 |

- DB ファイル: `E:/Document/Ars/Excubitor/data/excubitor.sqlite` (gitignore)。 Concordia の DB とは分離。
- migration: Concordia の `applyMigrations()` 相当を Excubitor 用に切り出す (新規 DB なので最新 schema を 1 本にまとめてよい)。
- 注意: SQLite migration で新規カラム用 INDEX は ALTER の後に冪等発行する ([[feedback_sqlite_create_index_after_alter]])。

### 5.1 catalog Service スキーマ (zod)

Concordia の `catalog/loader.ts` の `ServiceSchema` を継承。主フィールド:

- `code` / `name` / `project_code` / `component` / `port`
- `runtime`: `docker-compose | docker | node | python | dev-process-md | app | android`
  - `node` と `python` は同じ経路。 `cwd` を起点に `command` の先頭トークンを実行ファイルとして spawn するだけで、
    処理系の違いは Excubitor 側に影響しない (venv の python.exe を直接指すのが既定)。
  - 分類の正本は `src/catalog/runtime-kind.ts`。 制御・autostart・再採用・メモリ監視の対象判定はこの述語を使う。
- `cwd` / `command` / `compose_file` / `services` / `container_names`
- `autostart` (bool) / `restart_policy` (`no|on-failure|always`) / `max_restart`
- `deploy_notify` (bool, 既定 true): false なら git hash の変化を検知しても Concordia へ service-deployed を送らない (同じ repo を共有する frontend などの二重通知を避ける)
- `health` (`http|tcp|cmd` + interval / grace)
- `log_sources` / `log_path` (Vestigium JSONL を優先)
- `infisical` (project_id / environment / inject / prefix)
- `auto_fix` (enabled / branch_prefix / create_pr / pr_draft)

---

## 6. dev.bat / dev.ps1 代替

### 6.1 現状の置換対象

`dev.ps1` の 16 サービス (Cernere / Corpus / Actio / Schedula / Aedilis / Bibliotheca / Nuntius /
Concordia / Conciliator / Custos / Quaestor / Praeforma / Imperativus / Signum / Ludellus / 各repo fragmentで登録される派生サービス)
を catalog に `runtime: node` (or `docker-compose`) として全登録する。
現状 catalog は 17 entry (infra 4 + 一部サービス) なので、**不足分を追記して全サービス化**する。

### 6.2 一括起動フロー

```
local supervisor 起動
  → loadCatalog()
  → runAutostart(catalog)      # autostart:true の service を順次 spawn
      └ inject secret (process env)   # .env を残さない
      └ restart_policy に従い監視
  → Ex backend を起動
      └ scanner / log bus / error detector 開始
```

- `dev-services.json` の選択 (goal-set 等) は、catalog の `autostart` フラグ + UI トグルに移行。
- Web UI の操作は control API → local IPC の順で supervisor に代理実行する。
- HTTP 停止時は `npm run ctl -- service <code> <action> --json` を直接実行する。
- `start-excubitor.bat` は build 後に `npm run ctl -- excubitor start --json` を実行する。

### 6.3 起動順序 / 依存

v0.2 では catalog の記載順 + `health` の grace_period で素朴に直列化。 厳密な依存グラフ
(`depends_on`) は v0.3 以降の課題 (infra → Cernere → 各サービス、の順序保証)。

---

## 7. Corpus 連携

### 7.1 Corpus のコネクタ機構

Corpus は `ServiceConnector` 抽象で各サービスの **multi-hub backend** を HTTP で叩く
(`Corpus/DESIGN.md §4`)。Corpus 側は「サービスの backend を叩く HTTP クライアントに徹する」。

### 7.2 Excubitor 側の対応

Excubitor は multi-hub backend エンドポイント群を公開し、Corpus に `connectors/excubitor.ts` を追加:

| メソッド | パス | 用途 |
|---|---|---|
| GET | `/api/hub/summary` | サービス数 / up / down / error_task 件数のサマリ (Hub カード用) |
| GET | `/api/hub/services` | サービス一覧 + state (`/api/v1/services` の hub 整形) |
| GET | `/api/hub/errors` | open な error_tasks |
| POST | `/api/hub/services/:code/control` | local supervisor への start/stop/restart proxy (Corpus からの操作、要認可) |

- 認可: Corpus は接続先の認可をそのまま尊重 (Corpus は再認可しない)。Excubitor は loopback only +
  操作系 (`control`) は actor ヘッダ + audit_log 記録。
- 宣言的レンダリング: Corpus が UI を JSON 宣言で描く方針 ([[project_corpus]]) なので、
  `/api/hub/summary` は Corpus の descriptor が読みやすい flat JSON で返す。

---

## 8. API (backend :17332)

移植元 (`observability/index.ts`) の router をそのまま継承:

| メソッド | パス | 用途 |
|---|---|---|
| GET | `/api/v1/services` | サービス一覧 + 最新 instance state |
| GET | `/api/v1/services/:code` | 単一サービス詳細 |
| GET | `/api/v1/services/:code/logs/recent?limit=` | 直近ログ |
| POST | `/api/v1/services/:code/control` | `{action: start\|stop\|restart}` を local supervisor IPC へ proxy |
| GET | `/api/v1/error-tasks?state=` | エラー triage キュー |
| PATCH | `/api/v1/error-tasks/:id` | state / note / snooze 更新 |
| POST | `/api/v1/error-tasks/:id/auto-fix` | 自動修正 trigger |
| POST | `/api/v1/error-tasks/:id/investigate` | 調査 trigger |
| GET/POST | `/api/v1/error-rules` | ルール一覧 / 追加 |
| GET | `/api/v1/auto-fix/runs?error_task_id=` | 自動修正実行履歴 |
| (§7) | `/api/hub/*` | Corpus multi-hub backend |

操作系の actor ヘッダは `x-excubitor-actor` に統一 (Concordia 移植時の `x-concordia-actor` 互換は撤去)。
HTTP response は supervisor の operation ID / state / error を保持する。backend 内で直接
spawn/kill へ fallback してはならない。

---

## 9. 移植計画 (実装 PR の手順)

> 本設計書 PR とは別に、移植実装 PR を立てる ([[feedback_ai_pr_size]]: 1 PR 集約)。
> 2 リポ (Excubitor + Concordia) + Corpus を触るが [[feedback_max_5_repos_warn]] の 5 未満。

### Phase A — Excubitor に観測層を戻す

1. Concordia `src/observability/**` を Excubitor `src/**` にコピー (import パスを書き換え)。
2. `observability/index.ts` の `bootObservability()` を Excubitor `src/server.ts` の main 化。
3. 各サービス定義を所有リポ直下の `excubitor.catalog.yaml` へ置き、Excubitor は集積のみ担当する。
4. Concordia web の `pages/{Monitor,Catalog,Errors}.tsx` + `LogsDrawer.tsx` を Excubitor `web/` に移植。
5. `package.json` deps を観測層が要るものに整理 (hono / better-sqlite3 / drizzle-orm / js-yaml / vestigium / zod)。
6. port 17332/17333、 DB パス、 dev-process.md、 CLAUDE.md / README の obsolete 表記を除去 + 再稼働版に更新。
7. `actor` ヘッダ等の Concordia 固有名を Excubitor へ。

### Phase B — Concordia から観測層を抜く (縮退)

1. `Concordia/src/observability/` 削除。
2. `Concordia/src/server.ts` の `bootObservability()` 呼び出し + `app.ts` の `observabilityRouter` mount 削除。
3. `Concordia/web/src/pages/{Catalog,Errors}.tsx` + ナビ項目 + `LogsDrawer` 削除 (Monitor は session 用に残すか要確認)。
4. `Concordia/catalog/services.yaml` 削除。
5. observ 専用 deps が他で未使用なら整理。
6. PORT-MAP / 各 memory (project_concordia_absorbs_excubitor, project_excubitor) を更新。

> ⚠️ Concordia は現在 3 セッションが同時に触っている可能性 ([[feedback_concurrent_session_branch]])。
> Phase B 着手前に `/v1/monitor/conflicts?repo=Concordia` で確認し、必要なら worktree 隔離。

### Phase C — Corpus コネクタ

1. Corpus `server/connectors/excubitor.ts` を追加 (§7)。
2. Excubitor `/api/hub/*` を実装。
3. Corpus の Hub カードに Excubitor サマリを表示。

### Phase D — dev.bat 移行

1. catalog 全サービス化 + autostart 検証。
2. `dev.bat` を Excubitor 起動に置換 (`dev.ps1` の対話 UI は当面残置)。

---

## 10. 決定指標による評価 (decision-metrics)

| 案 | AI 学習量 | 作業コスト | 解決度 | 主目的一致 |
|---|---|---|---|---|
| **A. Excubitor へ移植 (本書)** | 中 (2 リポ間の責務分割設計) | 中 (コピー + import 書換 + 縮退) | ◎ 5 | ◎ 5 (運用コア独立) |
| B. Concordia のまま拡張 | 低 | 小 | ○ 4 | △ 3 (AI 協調と運用が同居) |
| C. ゼロから再構築 | 中 | **大** (稼働コードを捨てる) | ○ 4 | ◎ 5 |

→ **A を採用** (ユーザ判断: Concordia=AI 支援専念 / 監視=Excubitor)。C は二重実装で作業コスト過大のため不採用。

---

## 11. 未決事項

1. **reviews** (`/ludiars-review` 連携) を Excubitor / Concordia どちらに残すか。
   - 監視・運用寄りなら Excubitor、AI セッション寄りなら Concordia。要ユーザ判断。
2. Concordia `Monitor` ページ (session 監視) と Excubitor `Monitor` (サービス監視) の名前衝突 → Excubitor 側を `Services` 等にリネーム検討。
3. error 通知の宛先 (Concordia chat / Nuntius / Discord) — v0.2 はログ + Corpus サマリのみ、通知は v0.3。
4. リモートホスト agent (hosts 複数) の再導入時期。
5. `depends_on` による起動順序保証 (§6.3) の v0.3 設計。

---

## 付録: 関連メモリ

- [[project_excubitor]] — 旧 Excubitor (obsolete)
- [[project_concordia_absorbs_excubitor]] — 2026-05-17 の吸収 (本書で逆行)
- [[project_concordia]] — AI 協調側に専念
- [[project_corpus]] — 大規模 Hub / コネクタ機構 / 宣言的レンダリング
- [[reference_ludiars_port_map]] — port 割当 (17332/17333 を使用)
- [[feedback_no_dev_server]] — dev-process.md 規約

---

## 12. v0.3 — ランチャー + Infisical relay (2026-06-04)

ユーザ指示: 「Excubitor をランチャー + 統合管理サービスとして確立。起動したら何を立ち上げるかを設定する画面を出し、決定したサービスの backend を立ち上げ Corpus / Cernere と繋げる」「環境変数を各サービス自前 Infisical fetch ではなく Excubitor からリレー。Excubitor が必要情報を Infisical から個別取得し、事前に起動チェックする」。

### 12.1 起動セット (launch profile)

- `launch_profile` singleton (id=1): `configured` / `auto_launch` / `selection (code[])`。
- **初回ウィザード + 次回自動**: 初回 (`configured=false`) は UI が起動セット選択画面 (Launch タブ) を強制表示。保存すると `configured=true`。以降の boot で `auto_launch` なら保存済み selection を自動起動 (`bootObservability` 末尾)。
- モジュール: `src/launch/profile.ts` (永続化) / `order.ts` (起動順 tier、pure) / `grouping.ts` (project 別 plan、pure) / `preflight.ts` (起動前チェック) / `orchestrator.ts` (一括 起動/停止) / `router.ts` (API)。

### 12.2 起動順序 (tier)

infra(0) → Cernere(1) → Corpus(2) → corpus submodule 依存サービス(3) → leaf(5)。tier 単位で control を呼び、tier 間に 1.5s 待ち。Cernere / Corpus を起動セットに含めれば leaf より先に上がるので「Corpus / Cernere と繋げる」が成立 (Corpus は discovery で leaf の port + manifest を拾う)。

### 12.3 Vault-only runtime (2026-10-03)

通常起動と secret-agent の正本は Ex 所有の共有／プロジェクト Vault。
process/inject.ts と secrets/resolve.ts は resolveVaultEnv を共用し、Infisical fetch を行わない。
requires_secret は消費サービスの binding に限定し、不足時は失敗する。
preflight は identity を検査せず、注入 env と必須キーを一度の解決で検査する。
.env 生成・平文コピーはしない。暗号化 runtime config のプロセス env 注入は維持する。
既存 source peer/federation/暗号化控えを再利用し、同期・可用性方針を追加しない。
詳細は spec/feature/vault.md と spec/feature/secret-agent.md。
Infisical 一回限り import と移行互換設定は残すが通常起動の fallback に使わない。

- **動的project credential**: `cernere_launch_credentials`を持つserviceは、Exが実spawn直前に
  launch IDと32-byte secretを生成してCernereへ送る。Cernereがissuer grantを検査して暗号化
  永続化・現行hash rotateを完了した場合だけ、target用credentialを子envへ注入する。
  Ex自身のissuer secretは`requires_secret`で取得するが子envから必ず除外する。

### 12.4 API 追加

- `GET /api/v1/launch/plan` — profile + project 別サービス (state/startable/tier 付き)
- `PUT /api/v1/launch/profile` — 起動セット保存 (= ウィザード完了 / 設定変更)
- `POST /api/v1/launch/preflight` — 起動前チェック
- `POST /api/v1/launch/start` / `POST /api/v1/launch/stop` — 一括 起動 / 停止
- `GET /api/v1/projects` — project 別グルーピング (既存 frontend Catalog の参照先が未実装だったのを追加)

### 12.5 同梱した boot バグ修正 (fresh DB で起動できなかった)

raw INSERT が `created_at`/`updated_at`/`ts` を渡しておらず、これらが NOT NULL (default 無し) のため fresh DB では catalog sync / rule seed / scanner が全て NOT NULL 制約で落ちていた。CREATE TABLE 側に `DEFAULT (unixepoch()*1000)` を付与 + `liveness_history` テーブルが MIGRATIONS に欠落していたのを追加。node サービスは scanner が instance 行を作らないため、`updateState` で instance 行を冪等確保 (UPDATE が no-op にならないように)。

### 12.6 残課題

- 後続: 各サービスの env-cli / dotenv / 自前 Infisical 取得を Vault-only 契約へ移す。
- Infisical identity は移行 import 完了まで保持。通常起動の必須条件にはしない。
- `/api/v1/launch/start` の実走 smoke (Corpus + leaf を実際に起動して Corpus discovery が拾うか)。

---

## 13. v0.4 — 設定ファイル (Infisical identity) の暗号化保存 (2026-06-04)

ユーザ指示: 「起動時に設定ファイルを確認し Infisical 設定があれば使う、 無ければ入力を促す。 設定は salt をかけて保存」「全部 Excubitor の設定に入れておく」「config は AppData あたりに暗号化して保存し AI から普通に見れないように」。

### 13.1 設定ストア (`src/secrets/config-store.ts` + `crypto.ts`)
- 保存先: **AppData (リポジトリ外)** — `%APPDATA%/Excubitor/config.enc` (非Win は `$XDG_CONFIG_HOME` or `~/.config/Excubitor/`)。`EXCUBITOR_CONFIG_PATH` で上書き可。作業ツリーに置かないので AI/git から普通には見えない。
- **ファイル全体を salt 付き AES-256-GCM で暗号化** (scrypt 鍵導出)。siteUrl やサービスマッピングも含め平文を残さない。読めても EncryptedBlob `{v,salt,iv,tag,data}`。
- master 鍵: `EXCUBITOR_MASTER_KEY` (env) → 無ければ KeyStore (win32 は DPAPI、他は 0600) のランダム鍵。鍵が変わると復号失敗 → 未設定扱いで再入力を促す。旧版の `hostname` + user 由来の鍵で暗号化したデータは読み込み時に暗号化し直す ([local-secret-hardening](../feature/local-secret-hardening.md#SPEC-SECURITY-MASTER-KEY-STORE))。
- 中身 (復号後): `infisical` (Excubitor の machine identity: siteUrl/environment/clientId/clientSecret) + `services[code]` (各サービスの Infisical マッピング = catalog yaml の代替、こちらを優先)。「全部 Excubitor の設定に入れておく」。

### 13.2 boot フロー
- `bootObservability()` 冒頭で `applyInfisicalToEnv()`: 設定ファイルに identity があれば `process.env.INFISICAL_*` に注入 (既存 env 優先) → `secrets/infisical.ts` の relay がそのまま動く。無ければ warn ログ + UI が入力を促す。
- inject / preflight は `resolveServiceInfisical(code)` で **設定ファイル優先 → catalog フォールバック**。

### 13.3 API / UI
- `GET /api/v1/config/infisical` — identity 状態 (configured / siteUrl / clientId ヒント / 保存先パス、**平文 secret は返さない**) + サービスマッピング。
- `PUT /api/v1/config/infisical/identity` — identity 保存 (暗号化) + 即 env 反映。
- `PUT /api/v1/config/infisical/services` — サービスマッピング一括保存。
- frontend に **Config タブ**: identity 入力フォーム + サービス別 project_id マッピング編集表。

### 13.4 検証
crypto round-trip / 改竄検知 / 平文非含有の vitest 5 ケース。スモークで PUT→暗号化ファイル生成 (平文 secret 無し) + GET で状態復元を確認。

---

## 14. v0.5 — メモリ監視 + リーク検知 (2026-06-18)

ユーザ指示:「Node.js プロセスと WSL バックエンドのメモリコストが高い。メモリリークの可能性があるので、各サービスのメモリモニターを監視基盤に導入する」。死活監視 (liveness_history) と同型の時系列監視軸を Excubitor に追加する。

### 14.1 採取軸 (collector = 1 tick で全ターゲット)
`src/memory/` に分離。OS 呼び出しは tick あたり 1 回に集約し、サービス数に対して O(1) に抑える。

- **process (Tier1, 全 node/app 無改修)** — `process-sampler.ts`。`npm run dev` は shell→npm→node の木構造で spawn されるため、service_instances.pid 単体では実メモリを取りこぼす。OS から全プロセスの (pid, ppid, RSS) を 1 回取得し、instance pid を根とする**部分木の RSS を合算**する。Windows=PowerShell CIM (`Win32_Process` WorkingSetSize)、POSIX=`ps -eo pid=,ppid=,rss=`。
- **docker** — `docker-sampler.ts`。`docker stats --no-stream --format '{{json .}}'` の MemUsage を container 名 → catalog 突合でバイト化。
- **metrics (Tier2, opt-in)** — `metrics-sampler.ts`。RSS だけでは JS heap か native(external) か切り分けられない。catalog `memory.metrics_url` を設定したサービスは `process.memoryUsage()` 相当 JSON を晒し、heap/external 内訳を取得する。
- **wsl** — `wsl-sampler.ts`。WSL2 は全 distro が 1 VM を共有し Windows 側 `vmmem`/`vmmemWSL` が実メモリを抱える(=タスクマネージャの「メモリ食い」の正体)。2 軸採取: ① distro 内部 `wsl -d <d> -- cat /proc/meminfo` の `MemTotal - MemAvailable`、② Windows 側 vmmem の WorkingSet。wsl.exe の UTF-16 出力は `WSL_UTF8=1` で UTF-8 化。

### 14.2 データモデル
- `memory_samples` (append-only 時系列): `target_kind`('service'|'wsl') / `target_key`(code|distro|'vmmem') / `service_instance_id`(FK, wsl は null) / `source` / `sampled_at` / `rss_bytes` / `heap_*` / `external_*` / `array_buffers_*` / `pid` / `detail`(JSON)。複合 index `(target_kind, target_key, sampled_at)`。
- 保持期間 `retention_hours`(既定 48h) を超えた行は tick ごとに剪定。

---

## 15. v0.6 — ランチャー賢化 (ウィンドウ無し起動 / start-bat / Corpus 設定 / 横断ログ / ポート衝突 / カード) (2026-06-26)

ユーザ指示:「サービス起動時はウィンドウを作らず起動・再起動も Excubitor から」「Concordia/Memoria 等の start-xxxx.bat 系に対応」「Corpus を使う/使わないケースを設定できるように」「ログを集積しサービス毎に取得、 オンメモリで持たず全サービスをストリームで確認、 API + MCP 対応」「ポート衝突を回避・検知」「カードを大きく詳細 + 最近の更新内容」。

### 15.1 ウィンドウ無し起動 (req1)
> 2026-08-02 更新: Windows の既定 spawn 戦略は §17 (job-breakaway) へ移行した。
> 2026-09-19 更新: Windows で child 起動を選ぶ経路は廃止した (§17.6)。本節の「Windows は
> detached を外す」規定は適用先が無くなり、履歴として残す。窓抑止の要件自体は不変で、
> job-breakaway 側 (launcher の `ShowWindow=0` と `windowsHide`) が満たす。
> 2026-10-11 更新: 窓抑止は §17.7 (サービスに窓の無いコンソールを持たせる) が満たす。

- `process/manager.ts` の spawn を **Windows では `windowsHide: true` のみ (detached を外す)** で起動する。
  - **背景の罠**: `windowsHide` が立てる `CREATE_NO_WINDOW` は、 `detached` が立てる `DETACHED_PROCESS` と併用すると CreateProcess 仕様で**無視される** ([process-creation-flags](https://learn.microsoft.com/windows/win32/procthread/process-creation-flags))。 当初 `detached:true + windowsHide:true` を併用したため窓抑止が効かず、 コンソール非保持の `cmd.exe` が自前で新規コンソール窓を出していた (#req1 の再発)。
  - **対処**: Windows は親プロセス終了で子を連鎖終了しないため、 再起動耐性に `detached` は不要 (boot 時の pid 再採用 reconcile/adoptProcess は不変)。 `CREATE_NO_WINDOW` の子は親と別コンソールを持つので Excubitor 側 Ctrl-C の巻き添えも無い。 停止は `taskkill /T /F`、 ログは fd 直結で detached と無関係。
  - 非 Windows は setsid/プロセスグループ生存のため従来どおり `detached: true` を維持。 再起動は既存 control restart。

### 15.2 start-<service>.bat 対応 (req2)
- ServiceSchema に `start_script` (絶対パス) を追加。 runtime=node/dev-process-md で設定されていれば `command` より優先して spawn する (cwd 省略時はスクリプトの dir)。 既存 start-*.bat の「関連リポ pull → build → npm run dev」一式をそのままヘッドレス起動できる。
- catalog 配線: concordia / memoria-server / bibliotheca / quaestor / tirocinium / discutere。 `pause` は stdin=ignore で EOF 即抜け、 `env:`(BACKEND_PORT 等) は spawn env 経由で bat → npm → node が継承する。
- preflight に start_script 実在チェックを追加。

### 15.3 Corpus 利用設定 (req3)
- ServiceSchema `uses_corpus` (catalog デフォルト) + `service_prefs` テーブル (UI override、 code PK)。 解決は `launch/corpus-prefs.ts`: prefs → catalog → false。
- `PUT /api/v1/services/:code/corpus-pref` で UI から切替 (null で catalog デフォルトに戻す)。 plan / projects に実効値を載せる。
- orchestrator: 起動セットに uses_corpus=true のサービスが含まれれば Corpus を自動補完 (tier 順で先に上がる)。

### 15.4 ログ集積 横断 + MCP (req4)
- `GET /api/v1/logs` (全サービス横断 SSE、 `?codes=` で絞り) / `GET /api/v1/logs/recent` (横断の永続化済み直近、 `?codes=&limit=`)。 既存の per-service SSE / recent は維持。 オンメモリには貯めず bus → SQLite に永続化、 ライブは SSE。
- MCP サーバ `src/mcp/server.ts` (`npm run mcp`、 stdio)。 稼働中 backend を叩く薄いクライアント。 tools: list_services / service_detail / recent_logs (code or codes 横断) / ports / error_tasks。

### 15.5 ポート衝突検知 (req5)
- `scanner/ports.ts`: netstat(-ano) / ss / tasklist を解析 (parse* は pure)。 `buildPortReport` で ① catalog 重複宣言 ② LISTEN 占有 ③ 停止中サービスの port を foreign が占有 (= 起動阻害) を検出。
- `GET /api/v1/ports` + preflight に port 占有チェック (warn) 統合。 実カタログから actio/schedula の :3000 重複を検出済み。

### 15.6 カード拡大 (req6)
- Monitor を行 → 拡大カード (`component-card`) に。 state バッジ / runtime / tier / version / git branch@hash / bat・Vg バッジ / port 衝突バッジ / Corpus ON-OFF トグル / 「更新履歴」 展開で最近のコミット (`GET /api/v1/services/:code/commits` = `update/checker.ts recentCommits`)。
- `/api/v1/projects` を service_instances から git/version/last_seen で補完。 ポート衝突は上部バナーにも集約表示。

### 14.3 リーク検知 (`leak.ts`, pure)
単純な閾値超過は GC の鋸歯状(sawtooth)を誤検知するため 2 指標を併用:
1. **slope** — 観測窓 RSS の最小二乗回帰の傾き (bytes/h)。増加トレンドの強さ。
2. **monotonicRatio** — 連続差分のうち非減少の割合。鋸歯状を弾く。

`leaking` = slope ≥ 閾値 かつ monotonicRatio ≥ 0.6 かつ 最新 ≥ ベースライン×1.15。`suspect` = slope ≥ 閾値×0.5 かつ monotonicRatio ≥ 0.5。判定は collector(書込) と router(読出) が**同一の detectLeak を共有**。leaking は既存 `error_tasks` triage に起票(同一ターゲットは `[memory-leak] <key>` prefix で dedup、occurrence_count++)→ 既存の調査/自動修正フローに乗る。

### 14.4 設定 (service-owned catalog / Excubitor runtime config)
- per-service `memory: { enabled, metrics_url?, leak_window_min(60), leak_threshold_mb_per_hr(50) }`。
- Excubitor `excubitor.config.yaml` の `memory_monitor: { enabled, interval_sec(60), retention_hours(48), wsl: { enabled, distros[], leak_window_min(120), leak_threshold_mb_per_hr(200) } }`。distros 空 = 自動検出(docker-desktop 系除外)。

### 14.5 API / UI
- `GET /api/v1/memory/summary` — 全ターゲットの最新値 + leak 判定 + sparkline 用ダウンサンプル系列。leaking → suspect → RSS 降順でソート。
- `GET /api/v1/memory/series?kind=&key=&window_min=&source=` — 1 ターゲットの詳細時系列。
- frontend **Memory タブ**: サービス / WSL のカードグリッド(RSS 大表示 + SVG sparkline + verdict バッジ + 傾き/単調率 + heap 内訳)。

### 14.6 検証
- pure: `units` / `process-sampler`(木合算・cycle 耐性) / `docker-sampler` / `wsl-sampler`(meminfo/distro/vmmem parse) / `leak`(flat/leaking/sawtooth/窓外除外)。
- 実 SQLite(in-memory): `store`(列往復・latestPerTarget grouping・prune・raiseLeakTask dedup)。fake-deps では拾えない実 SQL 経路を実走検証。**`error_tasks.first_seen_at/last_seen_at` は NOT NULL かつ SQL default 無し**のため INSERT で明示的に入れる(既存 error-detector の同型 INSERT は両列を省略している = 別途要確認の潜在課題)。

---

## 16. v0.7 — HTTP 非依存の local-control plane (2026-07-12)

### 16.1 採用判断

one-shot CLI だけでは command 終了後に exit listener / restart policy / operation queue が消える。
また Ex backend 自身からの restart は、kill 後の spawn を同じプロセスで完了できない。
このため、OS が起動・復旧する **persistent local supervisor** と、そこへ IPC request を送る
stateless **`excubitorctl` client** を採用する。

### 16.2 所有権と禁止事項

- supervisor だけが Ex backend / catalog service の process lifecycle を変更する。
- backend は monitor / config editor / log viewer / error triage を主責務とする。
- Web control API は IPC proxy。IPC 不通時に in-process spawn/kill へ fallback しない。
- CLI/API の request は target ごとに直列化し、operation ID で再送を冪等化する。
- state / endpoint は repo の build output ではなく runtime data として永続化する。

### 16.3 CLI 契約

```text
npm run ctl -- service <code> <start|stop|restart|status> --json
npm run ctl -- excubitor <start|stop|restart|status> --json
npm run ctl -- service <code> <kill-port|claude-port-fix> [--port=<n>] --json

# package bin を導入した環境
excubitorctl service <code> <action> --json
excubitorctl excubitor <action> --json
```

JSON mode の stdout は単一の protocol response とし、診断は stderr に分離する。非 JSON mode と
exit code は人手運用向け、API proxy は JSON schema と `ok` を検証する。

### 16.4 自己 restart handoff

supervisor は Ex restart/stop を受理・永続化して operation ID を返した後、deferred operation として
backend を停止する。これにより HTTP response の送信元が終了しても supervisor が新 backend の
spawn と readiness 判定を完了できる。PID 単独ではなく process identity を照合し、別プロセスを
誤停止しない。

運用手順、Windows 障害条件、受入試験は [`local-control.md`](local-control.md) を正本とする。

---

## 17. v0.8 — win32 job-breakaway spawn (2026-08-02)

### 17.1 背景 (§15.1 の前提が崩れた)

§15.1 は「Windows は親終了で子を連鎖終了しないので detached 不要」を前提にしていたが、
supervisor を Scheduled Task が起動する構成では **Task Scheduler が起動プロセスを Job Object に
入れる**。子プロセスは `detached: true` でも Job を継承する (`detached` は
CREATE_NEW_PROCESS_GROUP / DETACHED_PROCESS であって CREATE_BREAKAWAY_FROM_JOB ではない)。
結果、Task 停止時の Job tree-kill で supervisor / backend / 全 managed service が道連れになる
(2026-08-02 実測: いずれも `IsProcessInJob=true`)。

### 17.2 決定

- **win32 の managed service spawn 既定を `job-breakaway` にする** (`src/process/breakaway-spawn.ts`)。
  WMI `Win32_Process.Create` は WmiPrvSE 側でプロセスを生成するため、呼び出し元の Job に入らない。
- 非 win32 の既定は従来どおり `child` (detached + プロセスグループ)。
- ~~`EXCUBITOR_SPAWN_STRATEGY=child|job-breakaway` で明示上書きできる~~ → **2026-09-19 廃止 (§17.6)**。
  戦略は実行 OS だけで決まる。

### 17.3 契約

- 生成後は pid だけを受け取り、boot 時 reconcile と同じ **adopted (pid 管理)** に載せる。
  停止は `taskkill /T /F`、クラッシュ復帰は AdoptedProcessReaper (catalog の
  `restart_policy` / `max_restart` 準拠) が担う。`child` 戦略の exit listener +
  指数バックオフは breakaway 経路には無い。
- 子の env には起動 credential が含まれるため、**コマンドラインに載せない**。spec 全体を
  base64 JSON にして PowerShell の stdin へ流し、`Win32_ProcessStartup.EnvironmentVariables`
  で渡す。ShowWindow=0 (SW_HIDE) で §15.1 の窓抑止要件を維持する。
  (2026-10-11 追記: SW_HIDE だけでは窓が一瞬出るため、launcher は `CreateFlags=8` (DETACHED_PROCESS)
  でコンソールを持たせない。§17.7)
- stdin へ流すスクリプトは **1 行 = 完結した 1 ステートメント** にする。Windows PowerShell 5.1 の
  `-Command -` は行末で継続する構文 (`@{` を開いたままの複数行ハッシュテーブル、複数行 try/catch 等) を
  受けると、エラーも例外も出さず exit code 0 / 出力ゼロで終わる (2026-08-03 実測)。この不変条件は
  `buildCreateScript` の登録テストが行形状で機械的に検査する。無出力は
  `runPowerShellViaStdin` が stderr 付きで失敗させる (無言の成功報告を作らない)。
- ログは supervisor が fd を所有せず、**短命 launcher が開いた fd** を実プロセスが継承して
  `data/process-logs/<code>.{out,err}.log` へ直接書く (§17.5)。tail / error-detector は従来どおり
  backend 側がファイルを読む。fd を持たないだけで **サイズ上限ローテーションの契機は
  `child` 戦略と同じ「起動/再起動時のみ」** で、`ensureProcessLogPaths` が
  `EXCUBITOR_PROCESS_LOG_MAX_MB` 超過分を `<file>.1` へ退避してから パスを返す。
- 起動直後に作成時刻付きで identity を照合し、即死は fail-fast する (無言の成功報告を作らない)。
  `Win32_Process.Create` が返す pid は `Get-Process` が `StartTime` を読めるより先行しうるため、
  照合は `waitForProcessIdentity` が **既定 3s / 100ms 間隔で再試行**する。再試行しても
  **成功条件は作成時刻一致のみ** (照合不能を成功へ緩めない) で、期限を過ぎたら fail-closed。
  再試行中は pid を `pending` として永続化済みなので、supervisor が落ちても boot 時の突合が拾う。

### 17.4 v0.8.1 — 起動をコマンドラインで永続化しない (2026-08-08)

**背景 (実測)**: WMI は stdio のリダイレクトを持たないため、当初は
`cmd.exe /d /s /c "<command> 1>>out.log 2>>err.log"` を生成していた。この cmd.exe は
**サービスの生存期間ずっと居座り**、しかも cmd.exe の `>>` は **書き込み共有を許さずに**
ログを開く。そのため取りこぼした旧インスタンス (またはハンドルを継承したその子孫) が
ログを掴んでいると、次の起動の cmd.exe はリダイレクト先を開けず **1 バイトも書かないまま即死**し、
supervisor からは §17.3 の照合失敗 (`could not be verified after breakaway spawn`) にしか見えない。
ログが空なので原因も読めず、失敗するたびに残骸が増えるので自然回復もしない。

2026-08-08 の GLab 起動不能はこれだった。8/4 に取り残された cmd.exe (とその子孫) が
`glab.{out,err}.log` を保持し続け、以後どの start も同形で落ちていた。宣言ポート (§port-guard) は
空いていたため「ポートを空けても直らない」形になり、切り分けを長引かせた。

**決定 (neco 裁定 2026-08-08)**: 起動をコマンドラインで永続化するのをやめる。Job 外へ WMI で
出すのは **短命の launcher** (`src/process/breakaway-launcher.ts` / 実行入口
`breakaway-launcher-main.ts`) だけにし、launcher が

1. ログを **Node の通常の append open** (共有を許す) で開き、
2. 実プロセスを `child_process.spawn` で起動し (argv をそのまま渡すので引用のずれが無い)、
3. **実 pid か spawn エラー**を結果ファイルへ原子的に書いて即座に終了する。

**契約**:

- `spawnOutsideJob` が返す pid は launcher ではなく **実プロセス**の pid。以後の adopted 管理・
  identity 照合・`taskkill /T /F` はすべてこの pid を指す。
- launcher へ渡す起動 spec も **env 経由** (`EXCUBITOR_BREAKAWAY_SPEC`、base64 JSON)。
  コマンドラインに載るのは node、source 実行に必要な loader 登録、launcher のパスだけで、
  credential とサービスの command / argv は従来どおりコマンドラインに出ない。launcher は
  spec を自分の env から取り除いてから子へ env を渡す (Windows の大小文字違いも予約名として除去)。
- 結果ファイルは `data/process-logs/.breakaway-<uuid>.json`。成否にかかわらず supervisor が消す。
  既定 20s 以内に現れなければ fail-closed (launcher の pid を添えて報告する)。
- **spawn 失敗は理由付きで返る**。`spawn npm ENOENT` のような原因が結果ファイル経由で
  supervisor まで届くため、「無出力で即死」という診断不能な失敗形が無くなる。
- Windows は親の終了で子を道連れにしないため launcher は `detached` を付けない
  (§15.1: DETACHED_PROCESS は CREATE_NO_WINDOW を無効化して窓を開く)。launcher は WmiPrvSE
  配下 = Job 外で生成されるので、その子である実プロセスも Job 外に残る。
- `shell` の要否は `child` 戦略と同じ判定 (`runtime !== 'app'`)。`npm` / `.bat` を入口にする
  サービスでは Windows の仕様上 cmd.exe が 1 つ挟まるが、**その cmd.exe はログのハンドルを
  コマンドラインのリダイレクトで持たない** (fd は launcher が開いて継承させる) ため、
  上記の相互ロックは構造的に起きない。

### 17.4.1 v0.8.2 — launcher は `spawn` 直後に終了しない (2026-08-09)

**背景 (実測)**: §17.4 の launcher は `spawn` イベントを受けたら `unref()` → 結果ファイル
書き込み → **即終了**していた。しかし `spawn` は `CreateProcess` の成功を意味するだけで、
子が実行に入ったことは意味しない。launcher がその直後に終了すると **子は起動に入る前に
消える**。最小再現: 同一の `spawn` を「即 `process.exit(0)`」する親と「300ms 待ってから
`process.exit(0)`」する親で行うと、前者は子が一行も出力せず痕跡も残さないのに対し、
後者は正常に立ち上がる。

この形は §17.3 の照合失敗 (`could not be verified after breakaway spawn`) と区別できない。
2026-08-09 時点で `concordia-control` / `concordia-cost` / `genius` を含む **node ランタイムの
サービスが Excubitor 経由では 1 つも起動できない**状態になっていた。cmd.exe を入口にする
サービスの子は生き残るため、症状は「node だけ起動できない」ように見え、`§17.4` の
「ログのハンドル排他」と誤診しやすい。

**不変条件**: **サービスの子プロセスは Excubitor 側 (supervisor / launcher) の寿命に
依存しない**。launcher がいつ終了しても子は生き残り、supervisor が再起動しても
切り離された子を再発見できる。待ち時間で緩和するのではなく、この 2 点を満たす。

**決定**: 経路ごとに満たし方を変える。

1. **`shell` を挟まない起動** (runtime=node の `command` 直起動、runtime=app の `exec`)
   — `detached: true` で構造的に切り離す。launcher が即終了しても子は残り、
   launcher が開いたログ fd もそのまま効く。待ちは不要。
2. **`shell` 経由** (`npm` / `.bat` を入口にするサービス) — `detached` は付けない。
   DETACHED_PROCESS の cmd.exe はコンソールを持たず、その子へ std ハンドルを渡せなく
   なるため **ログが落ちる** (2026-08-09 実測: 子は生き残るが stdout が空になる)。
   こちらは `spawn` 後 `CHILD_SETTLE_TIMEOUT_MS` (既定 750ms) だけ `process.kill(pid, 0)`
   で子の生存を見張ってから結果を書く (`awaitChildStartup`)。
   - 子が既に終了している場合は待ち切らずに抜ける (短命コマンドで無駄に待たない)。
   - **「消えた = 失敗」とは扱わない**。正常終了と起動前の消失は pid の生死だけでは
     区別できないため、その判定は §17.3 の identity 照合に任せる。
   - 待ち時間は supervisor 側の結果待ち (既定 20s) に対して十分短く取る。

**再発見**: どちらの経路でも `spawnOutsideJob` が返すのは実プロセスの pid であり、
`updateInstanceStatus` で spawn 直後に永続化される。supervisor 再起動時は
`reconcile.ts` が永続 pid + 起動時刻の identity 照合で生存プロセスを再採用する
(§17.3 と同じ照合なので、PID 再利用を掴まない)。子は Job 外に残るため
`detached` の有無にかかわらず見つかる。

### 17.4.2 v0.8.3 — cmd.exe は本当に要るときだけ挟む (2026-08-09)

**背景 (実測)**: `shell` の要否を `svc.runtime !== 'app'` で決めていたため、`node ...` が
入口のサービスまで `cmd.exe /d /s /c "..."` を経由していた。これが 2 つの契約を壊す。

- **pid 契約が破れる。** §17.4 は「`spawnOutsideJob` が返すのは実プロセスの pid」だが、
  shell を挟むと返るのは cmd.exe の pid になる。cmd.exe は実サービスより先に消えるため
  §17.3 の identity 照合が「即死した」と判定する。実測 (2026-08-09): supervisor に
  §17.4.1 を載せた直後の `concordia-control` は worker が確かに起動していたのに
  (`control worker started` がログに出る)、返り pid はその親の cmd.exe で、既に消滅
  していた。**起動を試すたびに Excubitor が把握しない worker が 1 本ずつ残った。**
- **§17.4.1 の構造的な切り離しに乗れない。** cmd.exe は自前のコンソールを確保するので
  `detached` を付けると窓が出る (§15.1)。shell 経由は猶予待ちで凌ぐしかない。

cmd.exe が本当に必要なのは `.cmd` / `.bat` を入口にするサービス (npm, `start_script`) だけ。

**決定**: 先頭語を実行ファイルへ解決してから spawn する
(`src/process/executable-resolver.ts`)。

- 解決先が `.cmd` / `.bat` **以外** → 絶対パスで直接起動 (`shell: false`)。
  §17.4.1 の `detached` 経路に乗り、返り pid は実サービス、窓も出ずログも取れる。
- 解決先が `.cmd` / `.bat` → 従来どおり `shell: true` (cmd.exe が要る)。このとき絶対パスへ
  置換すると `Program Files` 等の空白を cmd.exe が誤解析するため、解決は種別判定だけに使い、
  起動には元の command token を渡す。
- **解決できない → `shell: true` にフォールバック**。ここで失敗させると、これまで
  起動できていた入口を落とす。
- 探索は cwd → PATH の順、拡張子無指定は PATHEXT 順 (CreateProcess と同じ)。
  env 名は大小文字を問わず引く (Windows の env は case-insensitive)。
- win32 以外は cmd.exe の話が無いので常に `shell: false`。

`runtime: 'app'` は従来どおり `exec` を直接起動する (解決を通さない)。

**追補 (2026-10-05) — npm / npx は node で直接起動する**: `.cmd` に解決された `npm` / `npx` も、
cmd.exe 経由のままだと同じ pid 契約破れが残っていた。launcher は shell 経由の子に `detached` を
付けられないため、cmd.exe は Node (libuv) が launcher の寿命に縛る Job に入る。この Job は
SILENT_BREAKAWAY_OK なので孫 (npm の node) は外れて生き残り、launcher の終了で **cmd.exe だけ**が
消える。返り pid (cmd.exe) は即死に見え (`exited immediately after breakaway spawn`)、実サービスは
管理外で残る。実測: Discutere (`npm run dev:server`) で起動のたびに `npm → tsx watch → node` の木が
1 本ずつ残り、ポート 3110 を取り合った。

`npm.cmd` / `npx.cmd` に解決されたら、同じフォルダの `node.exe` + 同梱 CLI
(`node_modules/npm/bin/npm-cli.js` / `npx-cli.js`、`%APPDATA%\npm` の global prefix にあれば
そちらを優先 — シムと同じ選択) の直起動に置き換える (`ResolvedCommand.prefixArgs` に CLI js)。
shell が要らないので `detached` で切り離せ、返り pid は長生きする npm 本体になる。node.exe か CLI が
見つからなければ従来どおり cmd.exe 経由。`start_script` 等の他の `.bat` / `.cmd` は対象外。

### 17.4.3 v0.8.4 — 生き残った pid を捨てない / 宣言ポートで拾い直す (2026-08-10)

**背景 (実測)**: 2026-08-10、`concordia` の起動で Excubitor は `stopped` / `pid=null` を
報告し続けたが、実体は pid 32456 で 11111 を保持して正常稼働していた。リレーされた pid 6384 は
§17.4.2 が言う cmd.exe で、その子が実サービスだった。

§17.4.2 はリレーされる pid を正す。だが**記録が失われた後の回復手段が無い**ことが、それとは
別の欠陥として残っていた。

- `recordSpawnFailure` は状態を `crashed` にすると同時に **pid を NULL で上書き**していた。
  照合できなかっただけで実体が生きている場合、Excubitor はその実体へ二度と到達できない —
  停止も再起動も対象を持たず、次の起動は EADDRINUSE でしか失敗を知らせない。
- `reconcile.ts` は永続 pid の突合しか行わない。pid の記録そのものが消えていれば、boot 時に
  拾い直す入口が無い。

**決定**: プロセスは Excubitor の子ではない (Job 外に出す設計の必然) が、**pid は必ず
Excubitor が知っている**状態を保つ。

1. **生存 pid を捨てない**。`recordSpawnFailure(code, err, survivingPid)` は、pid が生きて
   いれば `crashed` の行にその pid を残す。boot 時の通常の identity 突合は、この
   `crashed` + pid の行も対象にし、照合できた identity を `running` として再永続化する。
   起動の失敗と pid の保持は両立させる。
2. **boot 時に宣言ポートで突合する** (`adoptDeclaredPortOwners`)。永続 pid で再採用できな
   かった `node` / `dev-process-md` / `app` のうち、catalog で一意に宣言されたポートを生存 pid が
   握っているものは、その pid を実体として adopt し `running` に戻す。`port` /
   `frontend_port` / `backend_port` / `ports` は同じ宣言集合として扱う。同じポートを複数サービスが
   宣言している場合、同じポートに複数の生存 pid がいる場合、または pid が既に別サービスの
   管理下にある場合は所有者を決められないため採用しない。作成時刻は突合相手が無いため実測値を
   identity として採り、同じ pid が同じポートを保持していることを再走査で確認してから、pid と
   identity を永続化する (`readProcessIdentity`)。

宣言ポートを握る生存プロセスを実体として扱うのは、仮にそれが別物でも**起動を妨げる占有**として
同じく Excubitor が把握すべきものだからで、いずれにせよ「知らない」まま放置してよい pid では
ない。adopt 後の停止が `taskkill /T /F` である点は §17.5 の留意事項と同じ。

**特例: tailscale serve の転送 (2026-12-09)**。`tailscale serve --tcp <port> tcp://127.0.0.1:<port>`
は、tailscaled が tailnet 側のアドレス (100.64.0.0/10・fd7a:115c:a1e0::/48) で同じ番号を待ち受けて
loopback へ転送する。サービス自身の `127.0.0.1:<port>` とは衝突しないが、ポート番号だけで占有を
見ると tailscaled が「取りこぼした旧インスタンス」になり、起動前ガードが tailscaled を止めにいく
(止められなければ起動失敗)。reconcile も tailscaled を実体として採り得る (figmentum-audio-web で発生)。
転送は特例なので、catalog で `tailscale_serve: true` を付けたサービスに限り、**tailscaled が
Tailscale のアドレスで持つ待ち受け**を占有から外す (`scanner/tailscale-serve.ts` の
`listenersForService`)。対象は起動前ガード・`adoptDeclaredPortOwners`・preflight・kill-port・
ポートレポート・所有判定・port 死活のすべて。tailscaled が loopback / 全アドレスで持つ待ち受けと、
プロセス名を引けない待ち受けは従来どおり占有として扱う (fail-closed)。リスナー列挙
(`listListeners`) はこのために待ち受けアドレスの内訳 (`bindings`) を返す。

### 17.4.4 照合失敗の 2 種を分けて出す (2026-09-04)

§17.3 の identity 照合が失敗したとき、原因は性質の違う 2 つに分かれる。**対処が正反対**なので、
エラー文言とログの両方で区別する (`ProcessIdentityFailureReason`)。

| reason | 状態 | 対処 | §17.4.3 の回収対象か |
|---|---|---|---|
| `exited` | pid がもう存在しない。起動そのものが失敗した | stderr (`data/process-logs/<code>.err.log`) を読む | **対象外**。回収すべき pid が無い |
| `unreadable` | pid はある、または不在を確認できず、作成時刻を読めない / 一致しない。**プロセスは生き残りうる** | pid を確認し §17.4.3 の手順で回収する | **対象**。`recordSpawnFailure` が pid を保持し、boot の identity 突合と `adoptDeclaredPortOwners` が拾い直す |

判定は `probeProcessStartedAt` が行う。`Get-Process -ErrorAction Stop` / `ps -p` の非ゼロには
pid 不在だけでなく、timeout・権限・コマンド起動失敗も含まれうるため、非ゼロ時は
`process.kill(pid, 0)` で存在を独立に確認する。PID 不在を確認できた場合だけ `exited` とし、
存在確認も不確かな場合は生存 pid を見失わないよう `unreadable` に倒す。応答があるのに時刻が
取れない (空出力・解釈不能) 場合と、時刻は取れたが期待値と一致しない場合も `unreadable` とする。

`recordSpawnFailure` による生存 pid の保持と boot 時の再採用方針 (§17.4.3) は両方の reason で
変えない。生きている pid を渡せるのは `unreadable` の側だけだが、判定を呼び出し側に委ねず
`spawnReservedService` が一律に pid を渡す形は維持する — 「起動は失敗したが pid は知っている」
という §17.4.3 の不変条件を、reason の分岐で崩さないため。

### 17.5 既知の制約

- `Win32_Process.Create` は成功したが PowerShell 応答の受領前に timeout した場合、または
  launcher が結果を書く前に supervisor 側が期限を迎えた場合、pid を受け取れず孤児プロセスが
  残りうる。運用上は次回 start 前に `/api/v1/ports` の LISTEN 占有と
  host プロセススキャンで検出する。孤児が残っても §17.4 以降は **ログのハンドルで次の起動を
  塞ぐことはない** (塞ぐのは宣言ポートだけで、そちらは port-guard が停止する)。
- 起動直後の identity 照合を最大 **10s** 再試行するため、**即死 → その間に pid が再利用された**場合は
  無関係なプロセスが tolerance (30s) 内の作成時刻を持ちうる。単発照合より窓が広い。win32 の pid
  再利用は即時ではないため実害は低いが、adopt 後の停止は `taskkill /T /F` である点に留意する。
  - 旧値は 3s。照合 1 回のコスト (powershell + `Get-Process`) が**アイドルでも 1.0〜2.5s**
    (2026-08-12 実測) で、起動と同時に走る他プロセスが CPU を取ると 1 回目で使い切って
    リトライが入らず、正常に listen しているプロセスまで「照合不能」で失敗扱いになっていた
    (実測: Genius が応答しているのに supervisor は stopped / pid=null)。照合が返す値は
    正しく、**予算が足りていなかった**。伸ばしても成功時の所要は変わらない (照合できた時点で
    抜ける) が、即死したサービスの失敗検知はその分遅れる。
- **未実機検証**: `Win32_ProcessStartup.EnvironmentVariables` による env 引き渡しと、
  WmiPrvSE 生成プロセスのセッション/トークンは登録テスト (PowerShell を差し替えたユニット)
  では確認できない。win32 実機で「子が catalog の `env:` と起動 credential を受け取ること」
  「Job 外に出ていること (`IsProcessInJob=false`)」を初回導入時に実測する。
- 再起動抑制の粒度が `child` 戦略より粗い。AdoptedProcessReaper の retry カウンタは
  start 成功で 0 に戻るため、reap 間隔 (既定 5s) より長く生きてから落ちるサービスは
  `max_restart` に到達せず再起動し続ける。`child` 戦略の指数バックオフ + 累積
  restartCount と等価ではない。
- 全 managed service が adopted 管理になるため、AdoptedProcessReaper の生存確認
  (`verifyProcessIdentity`) が **サービス数 × 5 秒間隔で `powershell.exe` を起動する**。
  サービス数が増えたら照合の一括化 (1 回の PowerShell で全 pid を返す) を検討する。

### 17.6 win32 の child 起動を廃止する (2026-09-19)

**事象**: 2026-09-19 16:53:06 (JST)、外部 fragment の catalog trust を反映するために supervisor を
`Stop-ScheduledTask` → `Start-ScheduledTask` で入れ替えた瞬間、Concordia / Revisor / Memoria /
Praeforma / concordia-cost / actio-web / Elegantia / Figmentum web と外部 fragment の Web サービスが
同時に消えた。落ちた側の err.log は空で、Memoria は `previous run ended 2026-09-19T07:53:06.928Z` を残した。
autostart 対象は数十秒以内に新 pid で再 spawn されたため「Cc は残った」ように見え、autostart 外の
Web 系だけが落ちたまま残った。2026-09-06 の同時死 (problem_logs/2026-09-06-*) と同じ機構である。

**原因**: ユーザ環境変数 (`HKCU\Environment`) に `EXCUBITOR_SPAWN_STRATEGY=child` が残っていた。
job-breakaway が 2026-08-12 に照合予算不足で失敗し続けた時期の回避策と推定される (audit_log の
breakaway 失敗記録は 08-12 が最後)。この値のせいで win32 でも child 起動になり、サービスは
supervisor の**直接の子**として `detached` なしで起動された (§15.1 の win32 分岐。実測: ppid=supervisor)。
Windows の Node (libuv) は `detached` なしで起動した子を、親だけがハンドルを持つ
`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` の Job に入れる。親が終了するとハンドルが閉じ、子は OS に一斉終了させられる。
supervisor が終わった理由 (Task の停止 / 未捕捉例外) は関係ない。2026-09-06 の problem log が
「launcher を通らない spawn 経路が別に存在する」と書いた経路の正体はこの上書きだった。

**機構の訂正 (2026-09-19 実測)**: 本節の初版と problem log は「Scheduled Task の Job ごと終了した」と
していたが誤り。根拠は 2 つ。

1. 反映のための 1 回目の supervisor 再起動 (18:36) で、旧 supervisor の直接の子だった Ex backend
   (`detached: true` で起動) は `Stop-ScheduledTask` を生き延びた。Task の停止は detached の子を殺していない。
2. 使い捨ての親 node から `detached` なし / ありの子を 1 つずつ起動し、親だけを `taskkill /F` (`/T` なし)
   で終了すると、`detached` なしの子だけが消え、`detached` の子は残った。

- `IsProcessInJob(h, NULL)` は「どれかの Job に属するか」しか返さない。`detached` なしの子を 1 つでも
  起動した node は自分自身も True になる (実測)。子プロセスを起動するサービス (Concordia / Revisor /
  Memoria の tsx など) が job-breakaway 後も True と出るのはこのためで、supervisor の Job にいることを
  意味しない。生存の判定は supervisor 再起動前後の pid 比較で行う。
- 守るべき不変条件は「supervisor と launcher は managed service を `detached` で起動する」こと。
  §17.4.1 の「launcher が `spawn` 直後に終了すると子が消えた」(2026-08-09) もこの機構で説明でき、
  `detached: true` で直ったのもそのためである。shell (cmd.exe) を挟む起動は `detached` を付けないため、
  launcher 終了時にどこまで残るかは未検証。

**決定**:

- win32 は **必ず** job-breakaway で起動する。win32 で child 起動を選ぶ手段 (env / option) を持たない。
  判定は `src/process/spawn-strategy.ts` の `spawnsOutsideJob()` に一本化した。
- `EXCUBITOR_SPAWN_STRATEGY` は読まない。値が残っていれば 1 プロセス 1 回だけ warn を出す
  (従わないことを観測可能にするため。fail-fast にしないのは、残骸 1 つで全 spawn を止めないため)。
- child 起動は POSIX 専用とし、常に `detached: true` (自前プロセスグループ) で起動する。
  `shouldDetachSpawn` と §15.1 の win32 分岐は削除した。
- 登録テストは起動経路の判定だけを `vi.mock('./spawn-strategy.js')` で差し替え、どの OS でも
  child / job-breakaway の両ライフサイクルを検証する。

**前提の再確認 (2026-09-19 実測)**: job-breakaway 起動は 3 回連続で成功 (0.8〜1.1s)、
生成プロセスは 3 つとも `IsProcessInJob=false`。08-12 の失敗を直した 4078bb8 (照合予算 10s) 以降の
経路で動いている。

**反映**: supervisor の再起動が要る (spawn は supervisor が持つ)。再起動の瞬間は、supervisor の直接の子として
起動済みの既存サービスが最後の 1 回だけ巻き添えになる。以後に起動したサービスは supervisor の子ではなくなり、
supervisor の再起動・死亡を生き延びる。

**反映結果 (2026-09-19)**: 18:36 に反映し、autostart 外のサービスを起動し直した後、18:39 に supervisor を
もう一度再起動した。稼働中の全サービス (17) の pid と health は前後で変わらず、supervisor の auto-launch も
すべて `already running` で素通りした。

### 17.7 サービスに窓の無いコンソールを持たせる (2026-10-11)

**背景 (実測、neco「Ex でターミナルが毎回一瞬出る挙動をいい加減直す」)**: Excubitor が起動したサービス
(control-worker / cost-worker / tsx watch 等) はどれも **コンソールを持っていなかった**
(conhost.exe の子が無い)。launcher が実プロセスを Node の `detached: true` = DETACHED_PROCESS で
起動していたためである。コンソールの無いプロセスが console app (git / cmd / powershell 等) を
起動すると、OS はその子に新しいコンソールを確保する。

- 子側が `windowsHide` を付けない (サービス本体・依存ライブラリ・npm / tsx の内部) と、窓がそのまま開く。
- `windowsHide` を付けても、std に fd を継承させる起動では libuv が CREATE_NO_WINDOW を付けず SW_HIDE だけになる。
- 既定のターミナルが Windows Terminal の環境では、SW_HIDE のコンソールでも Windows Terminal への
  引き渡し (`OpenConsole.exe -Embedding`) が起き、窓が一瞬出る。実測では、引き渡しの起動時刻が
  supervisor / Quaestor の cmd.exe / python / Memoria の各コンソール確保と秒単位で一致した。

サービス側の spawn を 1 つずつ直しても、依存の中までは追えない。

**決定**: コンソールは **窓の無いもの (CREATE_NO_WINDOW) だけ** を作り、サービスにそれを 1 つ持たせて
子孫に継承させる。

1. **実プロセス** — launcher は Node の spawn をやめ、CreateProcessW を直接呼ぶ PowerShell ヘルパーで
   起動する (`src/process/hidden-console-spawn.ts`)。フラグは
   `CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT`。
   - Node の spawn では作れない: `detached` は DETACHED_PROCESS (CREATE_NO_WINDOW は無視される)、
     `detached` 無しは libuv が launcher の寿命に縛る Job (KILL_ON_JOB_CLOSE、§17.6) に入れる。
   - ヘルパーは launcher の libuv Job に入るが、その Job は SILENT_BREAKAWAY_OK なので、
     ヘルパーが作った実プロセスは Job に入らない。**§17.4.1 の不変条件 (子は launcher の寿命に依存しない) は
     shell 経由でも構造的に満たされ**、`awaitChildStartup` の起動猶予待ちは廃止した。shell 経由の cmd.exe も
     実サービスの親として生き残るので、返り pid (cmd.exe) が即死に見える問題 (§17.4.2 追補) も起きない。
   - ログはヘルパーが `FILE_APPEND_DATA` + 共有 (READ|WRITE|DELETE) で開いて std ハンドルとして渡す
     (§17.4 のロック問題を起こさない)。stdin は NUL。継承させるハンドルは
     `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` でこの 3 本に限る (ヘルパーの stdout パイプを子が掴むと結果を読み終われない)。
   - 子の env (起動 credential) はヘルパーの stdin に JSON で流し、コマンドラインに載せない。stdin / stdout は
     UTF-8 に固定する (既定の cp932 だと日本語の env が化けて JSON が壊れる)。JSON の解析失敗の文言は固定文にして、
     入力 (env) を例外文に載せない。
   - ヘルパーの C# は初回だけ Add-Type でコンパイルし、`%TEMP%\excubitor\hidden-console-spawn-<ソースの sha256 先頭12桁>.dll`
     を使い回す。起動のたびのコンパイル (csc.exe) は負荷下で 15 秒を超え、supervisor の結果待ち (20 秒) に収まらない (実測)。
   - コマンドラインは CommandLineToArgvW の規則で引用する (libuv と同じ)。shell 経由は Node の
     `shell: true` と同じ `<ComSpec> /d /s /c "<command> <args...>"`。絶対パスの実行ファイルは
     `lpApplicationName` に渡して探索させない。
2. **launcher** — WMI の `Win32_ProcessStartup.CreateFlags = 8` (DETACHED_PROCESS) でコンソールを持たせない
   (SW_HIDE のコンソールも引き渡しで窓が出るため)。launcher は何も表示せず、ヘルパーは pipe の stdio +
   `windowsHide` で起動するので、ヘルパーも窓の無いコンソールになる。

**検証**: `src/process/breakaway-console.test.ts` が WMI → launcher → 実プロセスを通しで起動し、
実プロセスの直下に conhost.exe が 1 つあること (窓の無いコンソールを持つ)、そのプロセスが `windowsHide` 無しで
起動した cmd.exe の直下に conhost.exe が無いこと (新しいコンソールを作らない) を確かめる (win32 のみ)。

3. **supervisor** — Scheduled Task が node.exe を直接起動すると、起動のたびにコンソールが確保され
   引き渡しが起きる (実測: supervisor 起動と同じ秒に `OpenConsole -Embedding`)。neco 判断 (2026-10-11) で
   「Node を直接 main process として起動する」規定を改め、Task の action を窓無しランチャーにした。
   - `scripts/windows-hidden-launcher.cs` (GUI subsystem) を install 時に PowerShell の Add-Type で
     `data/excubitor-hidden-launcher-<sha256 先頭12桁>.exe` へビルドする。名前にハッシュを入れて、実行中の Task が
     掴む exe を上書きしない。ランチャーは自分のコマンドラインの 2 語目以降を CREATE_NO_WINDOW で起動し、
     終了を待って exit code を返す (Task の状態 = supervisor の生死)。`CREATE_BREAKAWAY_FROM_JOB` は付けないので
     Node は Task の Job に残る。ただし `Stop-ScheduledTask` が終了させるのはランチャーだけで、Node (supervisor) は
     生き残る (実測 2026-10-12: Task は Ready / LastTaskResult 0x41306、旧 pid は生存)。そのため入れ替え
     (windows-supervisor-restart.ts) は Stop の後に数秒だけ旧 supervisor の終了を待ち、残っていれば Stop 前に取得した
     プロセスハンドルの `Process.Kill()` で終了させる (pid / 名前での kill や新規プロセス起動はしない)。
   - 不採用: `conhost.exe --headless <node>` は stdin が EOF (NUL / 空) だと client が動く前に終了する (実測)。
     Task Scheduler は std ハンドルを渡さないため使えない。
   - 導入済みの Task は `scripts/set-service-headless.ps1` が action だけを書き換える。install-service.ps1 の再実行は
     Task を作り直し、手で足した Node 引数 (`--env-file=...` 等) を落とすため。
   - 検証: `src/local-control/supervisor-headless-console.test.ts` がランチャーを実際にビルドし、その下の Node が
     窓の無いコンソールを持つこと・子が新しいコンソールを作らないこと・exit code が返ることを確かめる (win32 のみ)。

## 18. v0.9 — 監視ループの軽量化と拠点メッシュ (2026-09-21) {#SPEC-MONITOR-LIGHTWEIGHT}

neco 指示 (2026-09-21): 各 Ex をメッシュ状につなぎ担保サービスと拠点間ヘルスを確認できるようにする。
あわせてモニター処理をもう少し軽量な形で作り直す。拠点メッシュ側の仕様は
[`spec/feature/federation-mesh.md`](../feature/federation-mesh.md) (SPEC-FEDERATION-MESH /
SPEC-FEDERATION-COVERAGE / SPEC-FEDERATION-HEALTH-CACHE)。ここでは監視ループ側を書く。

### 18.1 以前の形と重さ

1 本の 5 分ループ (`scanner/loop.ts`) が docker → source git → host process → disk version → health を
順に回していた。93 サービス (node 46 / app 44 / docker-compose 3) の実測で、1 周あたりの子プロセス起動は:

- git: source git 同期と disk version 同期が別々に `readGitInfo` を呼び、1 サービスあたり
  `git rev-parse` ×2 + `git status` ×1 を 2 回 = 約 550 回
- tasklist: host process スキャン・health snapshot・port のプロセス名解決で 3 回
- netstat: 1 回

死活は 5 分遅れで、その割に 1 周が重かった。また loop は起動時の catalog を握ったままで、reload に追随していなかった。

### 18.2 決定

**SPEC-MONITOR-LIGHTWEIGHT** — 監視は安い死活確認と重い棚卸しを別周期で回し、子プロセス起動を
サービス数ではなく checkout 数・周回数に比例させる。

- **2 本に分ける** (`scanner/loop.ts`)
  - 死活確認 (`health-loop.ts`、既定 60 秒): host process スキャン → health probe → DB 更新 →
    health キャッシュ差し替え → 停止 / 復旧通知
  - 棚卸し (`inventory-loop.ts`、既定 5 分): docker → source git → disk version
  - 周期は `excubitor.config.yaml` の `monitor:` で変える。loop は catalog を live 参照し reload に追随する。
  - 周回は「完了してから次を予約」(`shared/periodic.ts`)。1 周が長引いても重ならない。
- **git は `.git` を直接読む** (`scanner/git-fs.ts`)。HEAD / loose ref / packed-refs / worktree の
  `gitdir` + `commondir` / detached HEAD を読み、branch と 12 桁 hash を子プロセス無しで出す。
  読めない形式 (reftable 等) だけ `git rev-parse` に委ねる。
- **git 情報は 1 周で checkout ごとに 1 回** (`scanner/git-inventory.ts`)。docker / source git /
  disk version の 3 段が同じ読み手を共有し、`git status` は checkout 数ぶんだけ走る。
- **プロセス一覧は process snapshot を使い回す**。OS の全プロセス走査は process-snapshot ループ (60 秒) だけが行い、
  host process スキャン・health の process 判定・port のプロセス名解決は鮮度内の snapshot を読む。
  snapshot が無い (起動直後など) ときだけ tasklist / ps を起動する。
- **health snapshot は要るものだけ取る** (`scanner/health.ts`)。port 判定のサービスが無ければ netstat を起動せず、
  process 判定のサービスが無ければプロセス一覧も引かない。port 判定は LISTEN port の集合だけを使い、
  プロセス名 (tasklist) は引かない。
- **probe の同時数に上限** (`monitor.probe_concurrency`、既定 8、`shared/map-limit.ts`)。全サービス同時で
  socket / 子プロセスの山を作らない。
- **DB 書き込みを 1 トランザクションに** (`health-state.ts` / `host-process.ts`)。
- **死活履歴は変化時と heartbeat だけ** (`monitor.liveness_heartbeat_sec`、既定 300 秒)。状態が変わったとき、
  または直前の行から heartbeat 間隔が過ぎたときだけ `liveness_history` へ書く。稼働率集計
  (`scanner/downtime.ts`) は状態の変わり目があれば正しく出るので、粒度は以前の 5 分走査と変わらない
  (変化の検出は 60 秒粒度に細かくなる)。周期が短くなったので、info ログも状態変化があった周だけに出す。
- **health キャッシュ** (`scanner/health-cache.ts`)。死活確認の各周の結果をメモリに丸ごと差し替えで保持し、
  拠点間の health 応答はここを読む。

### 18.3 効果の見込み (93 サービス、5 分あたり)

| | 以前 | 以後 |
|---|---|---|
| git 起動 | 約 550 | checkout 数ぶんの `git status` = 42 (2026-09-21 実測。90 サービスの source dir が 42 checkout に収まり、HEAD は 42 件とも `.git` 直読みで解決できた) |
| tasklist | 3 | 0 (snapshot があれば) |
| netstat | 1 | 5 (死活確認 60 秒 × 5 周。port 判定のサービスがあるときだけ) |
| 死活の遅れ | 最大 5 分 | 最大 60 秒 |
| liveness_history 行 | 93 / 5 分 | 状態変化 + heartbeat (93 / 5 分が上限) |

### 18.4 触っていないもの

- process-snapshot ループ (PowerShell CIM を 60 秒ごと) は今回そのまま。常駐 PowerShell 化などは別途。
- メモリ監視ループ (`memory/loop.ts`) は周期も採取も変えていない。
