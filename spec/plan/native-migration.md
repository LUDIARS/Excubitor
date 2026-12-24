# Excubitor の C++ 移行 (native/)

検討と根拠は計画書「ExcubitorのNode版をC++へ移す移行計画」(https://claude.ai/artifact/HhZ7io63nawf486tCrZHd8、2026-12-13)。
この文書はリポ内の正本として、決まったことと各段の完了条件だけを置く。

## 決まったこと (2026-12-13)

1. 移す順番は excubitorctl → 共通部品 → 常駐の監督役 → 本体の前段 (API を群ごと)。
2. C++ のコードは Excubitor リポの `native/` に置く。
3. Lapilli にない部品 (YAML・名前付きパイプ・AES-GCM・DPAPI など) はまず Ex 側で作り、動いてから Lapilli `native/` へ移す。
4. ~~C++ にするのは中核だけ。MCP・remote-mcp・auto_fix・release・aws-compute・colab・各種インストーラーは Node の別プロセスとして残す。~~ → 2026-12-14 に変更: **Node.js は全部撤去する** (下の「Node の撤去 (2026-12-14)」)。

外部契約 (catalog・IPC v1・excubitorctl・HTTP 17332・子プロセスの環境変数・データファイル・暗号化ファイル・常駐の登録) は変えない。
Node 版は段7まで消さず、各段は Revisor のローカル PR に分ける。

## 段と完了条件

| 段 | 中身 | 完了条件 | 状態 |
|---|---|---|---|
| 0 土台と物差し | `native/` (CMake・C++23・Lapilli・OpenSSL・SQLite・yaml-cpp)、`ex-native`、CI (`.github/workflows/native.yml`)、ダンプ用スクリプト `scripts/native/dump.ts`、暗号化ファイルの見本 `native/tests/fixtures/crypto/` | 空の exe が Windows と Linux でビルドでき、ダンプ一式が PC で取れている | Windows は MELPOT PC で確認。Linux は CI で確認する。ダンプは 2026-12-13 に取得 (93 サービス、catalog 34 ファイル、環境変数 92 件 + 失敗 1 件、IPC と HTTP は全件) |
| 1 excubitorctl | `native/src/local_control/` と `excubitorctl` | 全コマンドで Node 版と出力が一致 (operation_id を除く) | `native/tests/parity/ctl-parity.mjs` の 61 件が一致。稼働中の監督役への `status` も一致 |
| 2 共通部品 | catalog・excubitor.config.yaml・SQLite の表・config.enc・vault.json・DPAPI・`exsa1` トークン・子の環境変数。`ex-native dump catalog` / `dump env <code>` | PC 上の全 catalog で正規化 JSON が一致、全サービスの環境変数の名前と値のハッシュが一致、今の config.enc と vault を読める | catalog・config.enc・Vault・子の環境変数は `native/tests/parity/common-parity.mjs` で PC の実データと一致 (2026-12-13: yaml 35 ファイル・catalog・環境変数 95 サービス、キーの順番まで)。SQLite の表は段3で使う分と一緒に別 PR。下の「段2で後に回したもの」 |
| 3 監督役 | `excubitor-supervisor.exe` (IPC サーバー、起動・引き取り・再起動方針・健康監視) | 黒箱テスト、監督役だけを落としても子は再起動ゼロで引き取る、PC で 24 時間常用 | PR を 4 つに分ける (下の「段3の分け方」)。3a は単体テストと `native/tests/parity/supervisor-ipc-parity.mjs` (Node の LocalControlServer と同じ入力 72 件で応答が一致)、Node 版と C++ 版の excubitorctl も C++ のサーバーと話せる |
| 4 本体の前段 | `excubitor-backend.exe` が 17332 を受け、移していないルートは内部ポートの Node 本体へ転送する | 全ルートが転送で今と同じに動き、監督役が exe を本体として管理する | 済み (4a/4b、2026-12-14 から PC で常用) |
| 5 本体の群 | API と常駐ループを群ごとに C++ へ移す | 群ごとに Node 版と応答が一致 (`native/tests/parity/backend-parity.mjs`)、単体テスト | 進行中 (5a-1〜5a-4 済み、下の表) |
| 6 Node に残す予定だったもの | MCP・remote-mcp・auto_fix・aws-compute・colab・DB と KVS の導入・pg-backup・release・CLI | 同上 | 未着手 |
| 7 Node の退役 | Node 本体の転送をやめ、`src/` の TS・`package.json` の実行時の依存・Node 前提の手順を消す | Node が無い PC で全機能が動く | 未着手 |

引き継ぎ資料 (2026-12-15 時点の状態・PC の構成・進め方・つまずいた所): [`native-migration-handoff.md`](native-migration-handoff.md)
Duet 運用の要件 (2026-12-19、窓口は段6b、監視は段5b): [`duet-ops-requirements.md`](duet-ops-requirements.md)

## 段3の分け方

| 小段 | 中身 |
|---|---|
| 3a | IPC サーバー (名前付きパイプ・Unix ソケット)、要求の検査 (zod と同じ文言)、操作の振り分け (operation_id の再送・同じ対象の直列化・stop / restart の prepare と commit)、`data/local-control-state.json`。サービスと本体の操作は差し込み口だけ |
| 3b | プロセスの見分け (pid と起動時刻)、待ち受けの一覧とプロセスの説明、生きているサービスの引き取り (reconcile: 記録の突合と宣言ポートでの引き取り、コンテナの転送・tailscale serve を除く)、引き取ったプロセスの台帳、service_instances の書き込み。`native/tests/parity/process-parity.mjs` で PC の実データと一致。引き取ったプロセスの回収 (reaper) は起動が要るので 3c へ |
| 3c-1 | 停止側: サービスの状態 (status)、停止 (引き取ったプロセスは作成時刻を確かめ直してからツリーごと止める)、kill-port、監査ログ。まだ移していない操作 (起動・再起動・claude-port-fix・docker-compose・Android) は「native ではまだ」と失敗を返す |
| 3c-2a | 起動の部品: 実行ファイルの解決 (PATHEXT・npm の shim を node.exe へ)、起動方法の決定とホットリロード禁止、宣言ポートの見張り、起動時の環境変数の確認、プロセスログ (ローテーション・起動記録)、shell 経由のビルド (`build_command`)。まだ起動はしない |
| 3c-2b | 起動の実行: 窓の無いコンソールでの起動 (ログは共有を許す追記、継承は 3 本だけ)、Job からの脱出 (WMI で短命の `ex-native breakaway-launch` を起動し、実 pid を結果ファイルで受ける)、POSIX の切り離した起動、起動後の作成時刻の照合。まだ ServiceExecutor からは呼ばない |
| 3c-2c | 起動側の管理: 起動の予約と世代、起動・再起動の流れ (ビルド・環境変数・版・Cernere の起動資格情報)、終了時の再起動方針 (backoff・上限のエラータスク)、ServiceExecutor の start / restart |
| 3c-2d | 引き取ったプロセスの回収 (reaper: 5 秒ごとに対象の列で見て、消えていれば `supervisor-adopted-recovery` として start し直す。回数は max_restart まで、生きていると確かめたときだけ戻す)。監督役の main への組み込み (注入する環境変数・catalog の再読込・Cernere への HTTP) は 3d で組み上げるときに行う |
| 3c-3 | docker-compose の制御 (起動・再起動は版を全コンテナへ入れる一時 override、パスは伏せる)・Android の制御 (adb で install・起動・停止・pidof)・claude-port-fix (`claude -p` を 120 秒) |
| 3d-1 | Excubitor 本体 (backend) の管理: 起動前に instance token を残し、spawn 直後に pid を残す。/health が pid と token を返すまで待つ (timeout は生きている間 1 回だけ延長)。監督役の再起動後は pid と token が一致するときだけ引き取る。健康監視 (自分で起動した本体は 3 回続けて失敗したら止めて起動し直す。引き取った本体は 1 秒ごと)。再起動の backoff、監督役が止まるときは本体を残す。/health はループバックの HTTP |
| 3d-2a | catalog の常駐: 読み込み・DB への同期 (services 表、論理削除)・再読込の直列化 (失敗したら前の catalog を残す)、起動時の reconcile・autostart (拠点の上書き → catalog)・起動セットの自動起動 (依存と Corpus を足し、preflight で準備のできていないものを外し、段ごとに 1.5 秒あける)。監督役が使う表は native でも作る (Node の文をそのまま写す) |
| 3d-2b | 監督役の組み上げ: 注入する環境変数と Cernere への HTTP、状態ファイル・監督役ログ・致命的な例外の扱い、`excubitor-supervisor.exe` (Task から起動する引数、`breakaway-launch` も同じ exe) |
| 3d-3a | 毎日の更新の部品: 設定と予定 (地域の時刻で 1 時間の窓、日付で 1 回)、実行の記録 (Node と同じ JSON)、リポジトリの列挙・準備・確認・ビルド、取引 (checkpoint・停止・ff-only・submodule・ビルド・起動と健康確認・rollback)、コマンド実行 (stderr を残さない) |
| 3d-3b | 毎日の更新の組み込み: スケジューラ (30 秒ごと、中断した実行の回復、失敗時は自動更新を止める)、サービスの稼働と健康の確認、失敗の通知 (エラータスク・Discord)、監督役への組み込み (更新中の操作の拒否・autostart と回収の見送り) |
| 3d-4 | PC での 24 時間常用: 動いている監督役を `excubitor-supervisor.exe` に差し替える (利用者の一言の後) — 2026-12-14 に差し替え済み (Task の action を `data/native-supervisor/excubitor-supervisor.exe --service-name=Excubitor` に、戻す定義は同じフォルダの `excubitor-task-node.xml`) |

## Node の撤去 (2026-12-14)

利用者の指示「NodeJS部分全部撤去できるようにして」で、決まったこと 4 を変えた。

- Excubitor の実行時に Node.js を使わない。本体・監督役・CLI・MCP・周辺の常駐も C++ にする。
- 画面 (`frontend/`、React) はブラウザで動くので TS のまま。Node はビルドの道具としてだけ使い、配る物にはビルド済みの静的ファイルを入れる。本体は静的ファイルを C++ で配る。
- `packages/test-db` は他のリポの Node のテストが読み込むライブラリで、Excubitor の実行時ではない。段7で別リポへ移すか残すかを決める。
- 管理するサービス自身 (他のリポ) が Node で動くのはそのまま。Excubitor が `node` を見つけて起動する処理は残る。
- Node 固有の依存の置き換え: Hono → Beast の HTTP (ストリーミングと SSE は Ex 側で作り、動いてから Lapilli へ)、better-sqlite3 / drizzle → SQLite C API、pino → 同じ形の行、zod → 同じ文言の検査、DuckDB (parquet) → DuckDB の C API、ssh2 → libssh2、postgres → libpq、MCP SDK → JSON-RPC を自前で、log-weaver → 同じ形の行。

## 段4以降の分け方

| 小段 | 中身 |
|---|---|
| 4a | `excubitor-backend.exe`: 17332 の HTTP サーバー (Beast、ストリーミングの応答)、ループバックとブラウザの守り (local browser guard・admin access・origin)、画面の静的ファイル、移していないルートを内部ポートの Node 本体へそのまま転送 (SSE と大きな応答も)。exe が Node 本体を子として起動・停止し、/health は exe のキャッシュで返す |
| 4b | 監督役が `excubitor-backend.exe` を本体として管理する (instance token・pid・/health の照合は今と同じ)。Node の `dist/server.js` を直接起動する道は 4b で切り替え、戻すのは設定 1 つ |
| 5a-1 | 表と掃除: backend が作る表すべてを exe が Node より先に作る (`db/excubitor_schema`、Node の文そのまま、`schema-parity.mjs` で一致、`BEGIN IMMEDIATE`)。liveness_history の保存期間の掃除を exe が受け持ち、Node へは `EXCUBITOR_NATIVE_OWNS=retention` で渡して Node 側は回さない |
| 5a-2 | catalog の監視と last-known-good: fragment ごとの控え (`FragmentCache`、読めない・壊れた・ルートが読めないときは前の内容と信頼を使う) を監督役と exe で使う。exe が見張り (大きさと更新時刻を 2 秒ごと、ファイルの増減を 15 秒ごと) 、変わったら内部ポートで Node 本体に読み直させる。Node は `catalog-watch` を受け持たれたら自分で見張らない |
| 5a-3 | safe mode・log safe mode の判定 (`backend/boot_mode`、引数 `--safe`・`--no-logs`・`--service` は Node へも渡す) と版の解決 (`backend/build_version`) を exe が持ち、/health を exe 自身の値だけで答える。Node の死活は `node_pid`・`node_ready`・`node_checked_at` に分ける。段7までは Node が答えないと 503 のまま (監督役が固まった Node ごと起動し直せるように)。拠点の情報 (`/api/v1/federation/self`) は listener と mesh_auth が 17335 のものなので 5g でまとめて移す |
| 5a-4 | exe が答える API の受け口 (`backend/api_router`: 道筋と引数、ブラウザの守り、要求の記録、例外は 500) と、その守り (`security/`: 許可する origin・host、Cloudflare Access の JWT)。最初のルートは `/api/v1/system` と `/api/v1/topology`。突き合わせは `native/tests/parity/backend-parity.mjs` (使い捨ての checkout で exe と Node の両方のポートへ同じ要求を送る) |
| 5b | 監視 (`native/src/monitor/`): プロセス一覧 (60 秒ごと)、死活確認 (HTTP・TCP・コマンド・プロセス・port、native の所有権の照合、停止と復旧の Discord 通知)、棚卸し (Docker Engine API、git の直読み、ディスク上の版)、ポートの占有、停止時間。ルートは `/api/v1/services`・`/services/:code`・`/liveness`・`/function-metrics`・`/ports`・`/processes/snapshot`。exe は catalog を読むたびに services 表も合わせる。Node には `EXCUBITOR_NATIVE_OWNS` の `monitor` で渡して自分では回させず、プロセス一覧と死活の結果を内部ポートの `/api/v1/internal/native/process-snapshot`・`/health` で渡す (Node に残る overview・拠点間 health・memory・netwatch が使う)。overview のキャッシュは起動セットと拠点の一覧を使うので 5g へ。Duet 運用の要件のうち 3〜6・8 を足した (下の「段5b で足したもの」) |
| 5c | 制御と更新の窓口。exe が監督役へ IPC で頼む: `/api/v1/local-control/status`・`/excubitor/control` (停止と再起動は準備だけして、応答が届いてから確定)・`/services/:code/control`・`/emergency`・`/android-status` (`backend/control_routes`、`local_control/service_adapter`)。ランチャー (`backend/launch_routes`・`project_view`): `/launch/plan`・`/profile`・`/preflight`・`/start`・`/stop`、`/services/:code/corpus-pref`・`autostart-pref`・`catalog-info`、`/projects`。preflight と環境変数の組み立ては監督役と同じ部品 (`supervisor/preflight`・`service_env`)。新しいリポの検出 (`/discovery`)。更新 (`native/src/update/`、`backend/update_routes`): `/updates`・`/services/:code/update`・`commits`・`branches`・`/daily-update`。起動時の全リポの git 確認を二重に回さないよう、`EXCUBITOR_NATIVE_OWNS` の `updates` で Node には載せない。zod の `flatten()` の形は `common/body_reader`。Duet 運用の要件 9 は `/api/v1/deploy-status` (下の「段5c で足したもの」)。ergo-watch と package-audit は CLI だけなので 6g |
| 5d | ログ (`native/src/log/`、`backend/log_routes`): サービスの JSONL (`day_file_tail`) とプロセスログ (`process_log_tail`、読んだ位置は今と同じ `.observer-offsets.json`) を 1 秒ごとに読み、リングバッファ・SSE・エラー検知 (`error_detector`) へ流す。過去のログの検索 (`log_query`) と、1 日 1 回の Parquet への圧縮と保存期間の掃除 (`parquet_compactor`)。ルートは `/services/:code/logs`・`/logs` (SSE)・`…/recent`・`/logs/llm`・`/logs/query`・`/error-tasks`・`/error-rules`。Node には `EXCUBITOR_NATIVE_OWNS` の `logs` で渡して回させない。自動修正 (`/error-tasks/:id/auto-fix`・`investigate`・`/auto-fix/runs` と Concordia への依頼) は 6c まで Node が、表を見て行う。DuckDB は C の共有ライブラリを要るときだけ読み込む (exe のフォルダ → `EXCUBITOR_DUCKDB_LIBRARY` → Node 本体が使う `node_modules/@duckdb/node-bindings-<os>-<arch>`)。段7で `node_modules` を消すときは、`duckdb.dll` を exe の隣に置く |
| 5e | メモリと CPU (`native/src/memory/`、`backend/memory_routes`): 動いているサービス (プロセスの木・docker stats・`memory.metrics_url`)、WSL、マシン全体を `memory_monitor.interval_sec` ごとに `memory_samples` へ書き、増え続けるメモリと高止まりの CPU をエラーに残す。この PC の資源のアラート (ディスク・メモリ・CPU) も判定し、拠点間 health を持つ Node へ内部ポートの `/api/v1/internal/native/resource-alerts` で渡す (5g まで)。Node には `EXCUBITOR_NATIVE_OWNS` の `memory` で渡して回させない |
| 5f | 秘密: master 鍵と secret-agent トークンの作成 (本体の起動時に Node より先、監督役の起動時にも)、config.enc の読み書き (`secrets/settings`)、Vault の書き込み (`vault/vault`)。ルートは `/api/v1/config*` (`backend/config_routes`)、`/api/v1/vault*` と `/api/v1/secrets/resolve` (`backend/vault_routes`)。Node 本体は同じファイルを読み、Vault へはテスト用クラスタなどが書き続けるので、exe は書く直前にファイルが変わっていないことを確かめ、変わっていれば読み直してやり直す。本社から値を受け取る拠点の `/secrets/resolve` は 5g まで Node が答える |
| 5g-1 | 拠点の情報 (`/api/v1/federation/self`)・概要 (`/api/v1/overview`)、拠点メッシュ (`native/src/federation/`): ピアの保存と鍵の付け替え、相互認証 (Cernere の workload と Ed25519 の証明、移行用の共有鍵は監視だけ)、巡回と通知、担保とメッシュの一覧、拠点間リスナー 17335 (TLS)。Vault の取得元ピア (本社から値を受け取る・控え・上書き) を監督役と本体の両方で使う。Node へは `EXCUBITOR_NATIVE_OWNS` の `federation` で渡す。依頼・git bundle・revisor-build・Colab は exe が相手を確かめてから Node へ回す |
| 5g-2 | 依頼の実行 (`native/src/operations/`: 受け付けの検査、1 件ずつの列、更新・デプロイ・反映・退避、自己再起動と監督役・ExView の後始末)、git bundle の受け渡し、導入とデータの移し替え (`native/src/bootstrap/`)、期限切れの依頼の再認可、revisor-build (`native/src/revisor_build/`)。ルートは `backend/operation_routes` (`/api/v1/operations*`・`/api/v1/peers/:id/operations*`・`/api/v1/revisor-builds/*` と、拠点から受ける `/api/v1/federation/operations*`・`/git/bundle`)。Colab だけは 6e まで exe が相手を確かめて Node へ回す |
| 5h | 守り (`backend/guards` がまとめて持つ): 通信監視 (tshark) と遮断 (`native/src/netwatch/`)、DNS フィルタ (`dnsfilter/`、UDP/TCP)、公開の入口の監視と切り離し (`intrusion/`、WebSocket も通す中継)、毎日の防御の見張り (`security_defense/`)、サービスの安全の報告 (`security_reports/`)、Cloudflare Tunnel と Access の仲介 (`cf_tunnel/`)。Node は `guards` を受け取ると、これらを始めずルートも作らない。突き合わせは `native/tests/parity/guards-parity.mjs` と、Node 版から取った正解 `native/tests/fixtures/intrusion.json` (`scripts/native/make-intrusion-fixtures.ts`) |
| 5i | 残りのルート: Corpus 向けの要約 (`backend/hub_routes`)、レビューの一覧 (`backend/review_routes`)、SSH の画面 (`native/src/terminal/`・`backend/terminal_routes`、libssh2。古い接続情報の Vault からの取り込みも)、画面の静的ファイル (`common/static_files`)、統合ビュー。統合ビューの中継は別のプログラム `excubitor-viewer` (`native/src/viewer/`)、公開してよいものの一覧 (`data/viewer-manifest.json`) は exe が 10 秒ごとに書き、Node は `viewer` を受け取ると書かない。中継の土台 (`common/reverse_proxy`) は 5h の公開の入口と共用。突き合わせは `native/tests/parity/pages-parity.mjs` (本物の SSH サーバー ssh2 と 2 つの使い捨ての導入先) と、Node 版から取った正解 `native/tests/fixtures/viewer.json` (`scripts/native/make-viewer-fixtures.ts`)。notify・ops・android・deploy・bootstrap は 5b〜5g で済んでいる |
| 6a | MCP (stdio と HTTP): `native/src/mcp/` (JSON-RPC・道具の一覧・引数の検査・`.mcp.json` の整合) と `backend/mcp_routes` (`/mcp`)。stdio は `ex-native mcp` (`npm run mcp` の代わり)。道具は今までどおり Excubitor 自身の API を呼ぶだけ。道具の一覧の元は `mcp/tool_list.cpp`。Node は `mcp` を受け取ると `/mcp` も `.mcp.json` も持たない。正解は MCP SDK の入った Node 版から取った `native/tests/fixtures/mcp.json` (`scripts/native/make-mcp-fixtures.ts`)、SDK の本物のクライアントで両方につなぐ突き合わせは `native/tests/parity/mcp-parity.mjs` |
| 6b | remote-mcp (OAuth の認可とリソースサーバー、Cloudflare Access JWT): 別のプログラム `excubitor-remote-mcp` (`native/src/remote_mcp/`、`tools/excubitor_remote_mcp_main.cpp`)。停止スイッチと全失効 (`npm run remote-mcp:ctl` の代わり) も同じプログラムの引数 (`status` / `disable` / `enable` / `revoke-all`)。DB (`data/remote-mcp.sqlite`) の形は Node 版と同じで、token もそのまま使える。正解は Node 版との 187 手順のやり取り `native/tests/fixtures/remote-mcp.json` (`scripts/native/make-remote-mcp-fixtures.ts`)、本物の MCP クライアントでの突き合わせは `native/tests/parity/remote-mcp-parity.mjs`。Duet の要件 1・2 はここで満たした |
| 6c | auto_fix (`native/src/auto_fix/`、`backend/auto_fix_routes`): エラータスクに Claude Code を 1 回だけ走らせる修正と調査 (`repair_runner`、起動は `Lapilli::one_shot`)、Anatomia のクラッシュを Concordia へ頼む 30 秒ごとの見回り (`concordia_dispatch`)。Node へは `auto-fix` を渡し、見回りを始めさせない |
| 6d | aws-compute (`native/src/aws_compute/`、`backend/aws_compute_routes`): SigV4 の署名、EC2・STS の XML と ECS の JSON (SDK は使わない)、ジョブの記録 (表と行の形は Node 版のまま)、1 秒ごとの見回りと 5 分ごとの置き去りの確認。Node へは `aws-compute` を渡し、窓口も見回りも始めさせない |
| 6e | Colab 拠点ランナー (`native/src/colab/`、`backend/colab_routes`): 公式の `colab` コマンドで 1 件ずつ動かし、必ず解放する (`runner`)。台帳の行の形は Node 版のまま。拠点間リスナーに来る依頼も exe が答えるので、exe が確かめた相手を Node へ渡す仕組み (`x-excubitor-native-caller`) はなくした。Node へは `colab` を渡し、窓口も見回りも始めさせない。突き合わせは `native/tests/parity/colab-parity.mjs` (2 拠点と偽の `colab`、root でない利用者で動かす) |
| 6f-1 | この PC の DB と KVS (`native/src/local_postgres/`・`garnet/`・`test_clusters/`、`backend/cluster_routes`) と、秘密を渡して起動するラッパー (`native/src/secret_launcher/`)。導入・設定・ロール・資格情報の窓口と、`ex-native local-postgres`・`garnet-app`・`test-clusters` のコマンド、catalog の項目が動かす `ex-native service <code>`。突き合わせは `native/tests/parity/clusters-parity.mjs` (本物の PostgreSQL で動かす) |
| 6f-2 | pg-local の控え (`native/src/pg_backup/`、`backend/cluster_routes`): 塊ごとの AES-256-GCM の形は Node 版と同じで、互いのものを戻せる。行数の確かめと DB の作成・改名は、固定版の PostgreSQL の libpq を実行時に読み込んで行う (リンクはしない)。1 時間ごとの片付けは exe が行い、Node へは `pg-backup` を渡す。夜の控えは `ex-native service pg-backup`、操作は `ex-native pg-backup`。突き合わせは `native/tests/parity/pg-backup-parity.mjs` |
| 6g-1 | 配布物の組み立て (`native/src/release/`、`backend/release_routes`、`ex-native release`) と、管理者のコマンド `ex-native agent-token`・`mesh-legacy-monitor` (`native/src/cli/admin_commands`)。`remote-mcp:ctl` は段6b で `excubitor-remote-mcp` に入れた。突き合わせは `native/tests/parity/release-parity.mjs` |
| 6g-2 | 定時の仕事の CLI: Ergo パッケージ更新の配送 (`ergo:watch` → `ex-native ergo-watch`、`native/src/update/ergo_watch/`) とパッケージの更新点検 (`packages:audit` → `ex-native package-audit`、`native/src/update/package_audit/`)。Discord の文の分け方は `native/src/notify/`。段6 の後、Node の窓口 176 本に 1 本ずつ問い合わせ、exe が Node に回すものが無いことを確かめた (公開の入口を使わない拠点では、入口の 6 本だけは 404 を Node が返す)。Node の子が続けているのは、監視とメモリの結果を受け取って捨てることと、exe を外したときの控えだけ |
| 7 | Node 本体の転送と起動をやめる、`src/` の TS と実行時の依存を消す、導入スクリプト・start-excubitor.bat・CLAUDE.md・README を exe 前提に書き直す |

## 段5b で足したもの (Node 版に無い)

`duet-ops-requirements.md` の要件から。

- 監視の印 (要件3): catalog のサービスに `watch: { always_on, importance }`。`always_on` を省くと `autostart` と同じ。`always_on: false` と書いたサービスは停止の通知を出さない。書かなければ今までどおり。
- サービスの応答の `ops` (要件4・7・8): `always_on`・`importance`・`down_since` (停止の始まり)・`last_exit` (終了コード)・`restart` (再起動の方針と上限)・`state_reason` (unknown の理由)。`last_log` (最後のログの時刻・重さ・先頭 200 文字、段5d)。
- 一斉ダウン (要件6): 直前まで動いていたサービスの半分以上、かつ 5 件以上が同じ周で失敗したら、見張り側の一時的な失敗を疑って 5 秒後に確かめ直してから記録する。それでも 5 件以上が同じ周から止まっていれば、通知は 1 件にまとめる。
- 死活の失敗の理由 (要件8): HTTP の失敗は `fetch failed:` の後ろに原因 (接続できない・名前が引けないなど) を書く。
- `/health` の `monitor_checked_at` (要件10): 死活確認が最後に 1 周終わった時刻。

## 段5c で足したもの (Node 版に無い)

- `GET /api/v1/deploy-status` (Duet の要件9): サービスごとに、反映がどこまで進んだかを `stage` と日本語の `reason` で返す。`behind` (origin より遅れている)・`update_failed` (前回の更新が途中で止まった)・`restart_pending` (手元は新しいが動いているのは前の版)・`stopped`・`unhealthy`・`done`・`unknown`。材料は手元にある記録だけ (更新確認の控え・`audit_log` の `service.update`・ディスクと応答の版・最後の死活) で、要求時に git や通信はしない。

## 段5d で変えたもの

- 起動してすぐの `/api/v1/logs/llm` は、空の一覧ではなく読んだ結果を返す。Redis の控えは使わない (読むのは exe だけ)。
- `PATCH /api/v1/error-tasks/:id` と `POST /api/v1/error-rules` は、本文の形が違えば 400 `invalid_body` (Node 版はそのまま書くか 500)。
- エラールールの正規表現は Boost.Regex の Perl 文法で読む。読めない式は Node 版と同じく記録して飛ばす。
- SSE の読み手が遅いときは、待たせる行を 10000 行までにして古い方から捨てる (Node 版は際限なくためる)。
- Anatomia の停止を Concordia へ頼むのは、Node 側の 30 秒ごとの見回りが拾う (行が入った瞬間ではない)。

## 段5e で変えたもの

- サービスの CPU 使用率は、プロセス一覧を読んだ時刻どうしの差で出す。Node 版は採取の時刻で割るので、同じ一覧を 2 回見た周に 0% と記録していた。同じ一覧なら「不明」にする。
- vmmem (WSL の仮想マシン) の使用量は `tasklist` を起動せず、監視が読んだプロセス一覧から取る。
- 複数のプロセッサグループを持つ Windows でも、全部の論理 CPU を数える。

## 段5f で変えたもの

- どの鍵でも開けない `config.enc` があるとき、新しく書く前に元のファイルを `config.enc.unreadable` として残す (Node 版は上書きする)。master 鍵が読めないだけのときは、Node 版と同じく書かずに断る。
- 1 つのサービスの runtime config の要素の書き換えは、読んでから書くまでを 1 つの操作にした (同時に来た別の保存を消さない)。
- 鍵ファイルは「無いときだけ作る」で書くので、監督役と本体が同時に起動しても鍵は 1 つになる。

## 段5g-1 で変えたもの

- 拠点情報の `platform.node_version` は、exe の隣で動いている Node の版 (`node --version`)。段7 で Node が無くなったら `none` などの決まった文字にする (古い拠点は文字列を必須にしている)。
- 他拠点への HTTPS は OS の証明書ストアを使う。Node だけに効く `NODE_EXTRA_CA_CERTS` は読まない (Linux は `SSL_CERT_FILE`、Windows は「信頼されたルート証明機関」)。
- 拠点間リスナーは、道ごとの本文の上限 (ふつう 64 KiB、再認可と Colab 4 KiB、revisor-build だけ約 87 MiB) を、本文を読み始める前に見る。同時に受ける接続は 64 まで。
- 外から来た `x-excubitor-native-*` ヘッダーは、17332 でも 17335 でも Node へ渡す前に落とす。拠点間リスナーに来たものは exe が全部自分で答える (段6e から)。
- 本社 Vault の控えを使った・捨てたという Discord の通知は、専用の 1 本の列から送る。起動はそれを待たない。
- 通知の「資源アラート」で、送れた後に重大度が下がったものは控えも下げる (Node 版と同じ)。古い拠点と新しい拠点は同じ health の形 (schema 2) のまま話せる。

## 段5g-2 で変えたもの

- 依頼の列は exe が持ち、17332 を開く前に前回の続き (中断・自己再起動の判定) を決める。止めるときに依頼が動いていれば 3 秒だけ待ち、残りは次の起動で「中断」と記録する (Node 版と同じ)。
- 他拠点からの revisor-build は、相手を確かめてから答える (Node 版は Mac 以外で、確かめる前に 503 を返した)。
- 導入の契約書 (`excubitor.bootstrap*.json`) が壊れているときの文は自前 (Node 版は zod の JSON)。受けるもの・断るものは同じ。
- 自己再起動の後の確認は、監督役が答える pid を exe 自身の pid と比べる (Node 版は Node 本体の pid)。
- Revisor の要求の正規化・入力の決まり・環境の突き合わせは Revisor の `src/cloud-build/` と同じものを C++ で持つ。結果の採否は Revisor の CLI (`cloud-build ingest`) に聞く。Revisor の決まりが変わったら、こちらも合わせる。
- 自己更新・自己デプロイがビルドするのは今までどおり Node 側 (`npm run build`)。exe そのものの入れ替えは段6g の配布で扱う。
- `scripts/*.mjs` (サービス側の導入スクリプト) と Revisor の CLI は、この PC の Node で動かす。Excubitor の外のプログラムなので段7 の後も残る。

## 段5h で変えたもの

- 公開の入口は 17332 が開いた後に裏で立ち上げる (Node 版は起動の途中で待った)。その間 `/api/v1/intrusion` は `{"state":"starting","coverage":"unverified"}` を返し、Cloudflare の仲介は守っている host の変更を断る。立ち上がらなければ、Node 版と同じく本体を終了コード 1 で終える。
- 入口が自分で返す答え (403・417・502・503 など) は、空の本文を `content-length: 0` で返し、いつも接続を閉じる (Node 版は空の chunked)。サービスから中継する答えは同じ。
- 遮断リストと DNS のルールのファイルが壊れているときの理由、設定の誤りの文は自前 (Node 版は zod の文)。受けるもの・断るものは同じ。
- Cloudflare の仲介は、本文の項目の型が違えば 400 (Node 版は途中で落ちて 502)。Cloudflare への呼び出しには時間切れがある。
- tshark を止めるときは、tshark が起動した子 (dumpcap) も一緒に終わらせる。
- SSH の記録の時刻は、ミリ秒未満を切り捨てる。
- 公開の入口と統合ビューのワーカーは、接続の途中で出た例外をログに残し、その接続だけを閉じて受け付けを続ける (ワーカーは標準エラー出力)。

## 段5i で変えたもの

- exe が起動する Node は、起動時の `npm install` と `npm audit` をしない (`EXCUBITOR_STARTUP_NPM_CHECK=0` を渡す)。Node だけで起動したときは今までどおり。
- 統合ビューのワーカーは exe 版 `excubitor-viewer` を用意した。catalog の `excubitor-viewer-dmz` の `command` は `node dist/viewer/worker.js` のまま。切り替えは PC での作業 (下の「切り替えのときに要ること」)。
- 統合ビューで、セミコロンの無いモジュールの `import` の書き換えが 2 重になる Node 版の誤りは直した。gzip・deflate で返すサービスのページは開いて書き換える。それ以外の圧縮 (br など) は書き換えずにそのまま渡す (Node 版は br も開いた)。
- SSH は libssh2 (main の 2026-12-21。最後の版 1.11.1 には 2025〜2026 年の修正が入っていないため)。サーバーの鍵を選ぶ順は Node 版 (ssh2) と同じにしたので、登録済みの指紋はそのまま使える。PuTTY 形式 (.ppk) の鍵は読めない。古い `ssh-rsa` (SHA-1) と DSA だけのサーバーにはつながらない。
- 画面の静的ファイルは `Cache-Control: no-cache` を付け、`Range` は見ずに全部を返す。

## 段6a で変えたもの

- 道具の呼び出し中に MCP のクライアントが切れたら、Excubitor 自身の API への要求も切る。操作の依頼 (起動・更新など) は API が受けた時点で最後まで進む。SSH のコマンドは接続が切れて終わる (Node 版は最後まで待った)。
- 1 つの要求に複数のメッセージが入っているとき (古い版の MCP の書き方) は、順番に 1 つずつ答える (Node 版は並べて実行した)。
- `initialize` の `capabilities` と `clientInfo` は必要な項目だけを確かめ、細かい中身 (アイコンなど) は見ない。

## 段6b で変えたもの

- Duet の要件 2 に合わせて、読むだけの道具を 2 つ足した。`ex_overview` は拠点ごとの数と、起動しておくはずなのに動いていないもの。`ex_recent_problems` は未対応のエラーのサービス・重さ・回数・時刻だけで、ログの中身や要約は返さない。
- `ex_stop_service` は出さない (要件 2)。止めるのは Excubitor の画面から。
- 設定で許していない道具は一覧に出さない。`allowed_services` と `spawn` を書かなければ、出るのは読むだけの道具だけ。
- 設定の誤りの文は自前 (Node は zod の文)。Basic 認証の base64 は規格どおりのものだけ受ける。

## 段6c で変えたもの

- 監督役が再起動の上限で作ったエラータスクは、本体の見回り (30 秒ごと) が拾って Concordia へ頼む。監督役からは直接頼まない (段3c-2c で後に回したもの)。依頼文の Source は `log` になる。
- `EXCUBITOR_CONCORDIA_CRASH_WORKFLOW=0` のとき、またはクラッシュでないタスクでは、Concordia に問い合わせもしない (Node 版は実行の一覧を聞いていた)。同じ文の note は続けて書かない。
- 調査中に作業フォルダが変わったときの注意書きが `stderr_tail` に残る (Node 版は後の更新で消していた)。調査の前からあった変更は注意にしない。
- push の前に見るファイルは、1 つずつ名前で挙げさせ、実行前の commit からの差も見る。
- git と gh は 1 回 10 分まで (Node 版は無制限)。Excubitor が終わるときは、走っている CLI も終わらせて `failed` と書く。
- `trigger.ts` (エラーのたびに自動で直す) は Node 版でも呼ばれていないので移さない。始めるのは画面と API からだけ。

## 段6d で変えたもの

- 動きと記録は Node 版と同じ (同じ手順で AWS への要求が署名まで一致する)。
- `PUT /targets/:id` の誤りの一覧 (`fields`) で、同じ配列に「値の誤り」と「重なり」の両方があるときは、重なりのほうは値を直してから出る。
- 実行時の契約検査 (log-weaver の observe) は付けない。同じ条件は ctest で確かめる。

## 段6e で変えたもの

- 動きと記録は Node 版と同じ (窓口の答えと `colab` の呼ばれ方が一致する)。
- Excubitor が終わるとき、解放を待つのは 5 秒まで (Node 版は終わるまで待つ)。残りは次に起動した本体が続ける。
- 台帳に受け付けてから仕事を始めるまでを 1 つの操作にし、その間に来た停止や見回りと混ざらないようにした。
- 4 KiB を超える本文を拠点間リスナーが断るときは、読む前に断るので文が違う (`Payload Too Large`)。
- 実行時の契約検査 (log-weaver の observe) は付けない。C-39〜C-43 は ctest で確かめる。

## 段6f で変えたもの

- 動きは Node 版と同じ (窓口の答え、DB に送る文、ロールの権限、サーバーの設定ファイル、Garnet に渡す引数と一覧が一致する)。
- 秘密を渡して起動したプログラムは、Windows ではラッパーが終わると一緒に終わる (ジョブに入れる)。Node 版は残ることがあり、次の起動で片付けていた。片付けも残してある。pg-local の本体は Windows サービスなので、今までどおりラッパーが終わっても動き続ける。
- ZIP の中身が足りないときの文は 3 つの導入で同じにした。
- 控えのファイルが最初から読めないとき (鍵が合わない、中身が空、ファイルが無い) は、すぐ理由を返して作りかけの DB を消す。Node 版は `pg_restore` が入力を待ったまま終わらず、そのあとの操作がすべて「実行中」で断られる。
- 実行時の契約検査 (log-weaver の observe) は付けない。ctest と突き合わせで確かめる。

## 段6g で変えたもの

- `releases/*.yaml` が読めない・形が違うときの説明の文は自前 (最初の 1 つを言う)。
- 壊れた移行ファイルでも `mesh-legacy-monitor enable` は書き直す (書き方は一時ファイルからの置き換え)。
- `package-audit` の `issues` は catalog の順に並ぶ (Node 版は npm が先に答えた順)。2 つのプロジェクトで `dependencyType` が違うときに残るのも、いつも先のプロジェクトの値。
- `package-audit` は `--deliver` を `--discord` と同じに受ける。`npm run packages:audit:daily` がこの語を渡すが、Node 版は知らない引数として断る (Windows の `scripts/run-package-audit.ps1` は `--discord` なので動いている)。
- npm は今も PC の Node で動かす。`node` は PATH から探す。
- 設定・`events.json`・npm の JSON が読めないときの説明の文は自前。

## 切り替えのときに要ること

- 定時の仕事: `scripts/run-ergo-watch.ps1` と `scripts/run-package-audit.ps1` が呼ぶ `node dist\update\…\cli.js` を `ex-native.exe ergo-watch`・`ex-native.exe package-audit` に変える (引数は同じ。作業フォルダも今のまま)。
- この PC の DB と KVS と控え: catalog の `pg-local`・`garnet-app`・`pg-test`・`garnet-test`・`pg-backup` を `runtime: native` と `ex-native service <code>` に変える。それまでは今の Node のラッパーが動く (Vault の値も設定ファイルも同じなので、どちらからでも起動できる)。
- Duet 向けの窓口: `excubitor-remote-mcp.exe` を置き、catalog の `excubitor-remote-mcp` を `runtime: native` とその実行ファイルに変える。`cwd` は今のまま。公開の手順は `spec/feature/remote-mcp-duet.md` §13 のまま (利用者が決める)。
- 統合ビュー: `excubitor-viewer.exe` を置き、catalog の `excubitor-viewer-dmz` を `runtime: native` とその実行ファイルに変える。`frontend/dist-dmz` と `data/viewer-manifest.json` を作業フォルダから読むので、`cwd` は今のまま。

## 段2で後に回したもの

- SQLite の表 (service_prefs など): 読む側を段3の監督役と一緒に入れる。
- catalog の監視 (file watch・polling) と last-known-good の控え: 常駐する段3で入れる。今は 1 回読むだけ。
- Vault の取得元ピア (拠点が本社から値を受け取る設定): 段5g-1 で入れた。

## 運用の決まり

- 動いている Excubitor の停止・差し替え (タスクの起動先の付け替えなど) は利用者の指示があるまで行わない。段1の `excubitorctl` も、呼び出し側 (start-excubitor.bat・手順書) の付け替えは別の判断とする。
- C++ に移した部分の Node 側を変えるときは、同じ PR で C++ 側か突き合わせの正解も直す。
- ダンプは機械ごとの情報なので `data/` (git 管理外) に置き、リポには入れない。
