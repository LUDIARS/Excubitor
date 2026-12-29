# Excubitor native (C++)

Excubitor の中核を C++ へ移すためのツリー。計画は [`spec/plan/native-migration.md`](../spec/plan/native-migration.md)。
Node 版は段6まで残し、各段は Node 版との突き合わせで「同じ答え」を確かめてから使う。

| 物 | 段 | 中身 |
|---|---|---|
| `excubitorctl` | 段1 | local-control CLI。引数・出力 (`--json` を含む)・終了コード 0/1/2・監督役不在時の OS への起動要求が Node 版と同じ |
| `ex-native` | 段0・段2 | `version` (OpenSSL・SQLite・yaml-cpp の動作確認)、`dump catalog` (catalog の正規化 JSON)、`dump env [code...]` (子の環境変数、値は sha256)、`debug yaml <file>` (js-yaml と同じ解釈の JSON)。出力は `scripts/native/dump.ts` と同じ形 |
| `excubitor_native_supervisor` | 段3a | 監督役の IPC サーバー (`server` / `listener_*`)、要求の検査 (`request`、zod と同じ文言)、振り分け (`dispatcher`)、`data/local-control-state.json` (`state_store`)。サービスと本体の操作は `Host` で差し込む。段3c-1 でサービスの状態・停止・kill-port (`service_executor`・`emergency`) |
| `excubitor_native_process` | 段3b | プロセスの見分け (`identity`: 作成時刻を OS から直接)、待ち受け (`listeners`)、プロセスの説明 (`describe`)、引き取りの規則 (`port_rules`: コンテナの転送・tailscale serve・宣言ポート)、台帳 (`registry`)、`service_instances` の書き込み (`instances`)、`reconcile`、SQLite の薄い包み (`db/sqlite`)。段3c-1 でツリーの終了 (`terminate`) と停止 (`stop`)。段3c-2a で起動の部品: 実行ファイルの解決 (`executable_resolver`)、起動方法 (`launch_plan`)、宣言ポートの見張り (`port_guard`)、起動時の環境変数 (`startup_env`)、プロセスログと起動記録 (`process_log`)、shell 実行 (`shell_run`: cmd.exe `/d /s /c`、Job Object で期限に木ごと止める) とビルド (`build`)。段3c-2b でサービスの起動 (`service_spawn`: 窓の無いコンソール・共有を許すログの追記)、Job からの脱出 (`breakaway`: WMI と `ex-native breakaway-launch`)、起動後の照合 (`identity` の `wait_for_identity`)。段3c-2c で起動側の管理 (`lifecycle`: 予約と世代・Job 脱出と子の起動・終了時の再起動方針)、Cernere の起動資格情報 (`launch_credential`)、台帳の予約・再起動タイマー (`registry`)。段3c-2d で引き取ったプロセスの回収 (`supervisor/adopted_reaper`)。段3c-3 で docker-compose の制御 (`supervisor/compose_control`: 版の override)、Android の制御 (`supervisor/android_control`: adb)、claude-port-fix (`supervisor/emergency`)。段3d-1 で Excubitor 本体の管理 (`supervisor/excubitor_backend`) と /health を読むループバックの HTTP (`supervisor/loopback_http`)。段3d-2a で catalog の常駐 (`supervisor/catalog_runtime`: 読み込み・DB 同期・再読込の直列化)、起動時の autostart と起動セット (`supervisor/launch`: 順序・依存・Corpus・preflight の準備判定)、Node 本体が作る表すべての作成 (`db/excubitor_schema`、段5a-1 で監督役の分から全部へ広げ、`BEGIN IMMEDIATE` で作る)。段3d-2b で監督役の組み上げ (`supervisor/local_control_supervisor`)、起動引数 (`supervisor/service_runner_args`)、監督役のログと致命的な例外 (`supervisor/supervisor_log`)、版の記録 (`supervisor/supervisor_version`) と `excubitor-supervisor.exe`。段3d-3a で毎日の更新の部品 (`daily/`: 設定と予定・実行の記録・リポジトリ・ビルド・取引・コマンド実行)。段3d-3b で毎日の更新のスケジューラ (`daily/daily_scheduler`: 30 秒ごと・中断した実行の回復・失敗の通知) とサービスの稼働と健康の確認 (`daily/daily_runtime`)、監督役への組み込み |
| `excubitor_native_monitor` | 段5b | 監視の本体 (`monitor/`): プロセス一覧 (`process_table`: Windows は `NtQuerySystemInformation`、ほかは `ps`、`process_snapshot`)、Docker Engine API (`docker_engine`: TCP・Unix ソケット・名前付きパイプ)、死活確認 (`health_probe`)、状態の書き込みと通知 (`health_state`)、棚卸し (`inventory`)、停止時間 (`downtime`)、ポートの占有 (`port_report`)、周期実行 (`periodic`)、それらの組み上げ (`monitor`)。ルートは `backend/service_routes` |
| `excubitor_native_backend` | 段4a | `excubitor-backend.exe` の部品: 17332 の HTTP の前段 (`http_relay`: C++ が答えない要求を内部ポートの Node 本体へそのまま転送、SSE も流す)、/health のキャッシュ (`health_cache`)、Node 本体の子プロセス (`node_child`: Job Object で exe と一緒に終わる)。段5a-1 で Node より先に表を作り (`db/excubitor_schema`)、liveness_history の保存期間の掃除 (`retention_loop`・`db/retention`) を受け持つ。exe が受け持つものは `EXCUBITOR_NATIVE_OWNS` (`native_owned`) で Node に伝え、Node はそれを回さない (`src/shared/native-owned.ts`)。段5a-2 で catalog のファイルの見張り (`catalog_watch`: 2 秒ごとに大きさと更新時刻、15 秒ごとにファイルの増減、500ms 落ち着いてから) を受け持ち、変わったら last-known-good 付きで読み (`catalog/fragments` の `FragmentCache`、監督役も使う) 内部ポートの `/api/v1/internal/native/catalog-reload` で Node に読み直させる (起動ごとの `EXCUBITOR_NATIVE_TOKEN`、17332 からは転送しない)。段5a-3 で起動モード (`boot_mode`) と版 (`build_version`)、/health は exe 自身の値で答える。段5a-4 で exe が答える API の受け口 (`api_router`)、catalog の今の内容 (`catalog_state`)、`/api/v1/system`・`/api/v1/topology` (`system_routes`)、ブラウザの守り (`security/browser_allowlist`・`security/cf_access_jwt`)。段5c で制御 (`control_routes`)、ランチャー (`launch_routes`・`project_view`)、新しいリポの検出 (`discovery`)、更新 (`update_routes`、`update/`: checkout の状態・手順・適用)。段5d でログ (`log/`: 2 つの tail・リングバッファ・エラールール・検索・Parquet への圧縮、`log_routes`)。DuckDB の共有ライブラリは要るときだけ読み込む (exe のフォルダ、`EXCUBITOR_DUCKDB_LIBRARY`、`node_modules` の順)。無ければ Parquet の日だけ検索と圧縮ができない。段5e でメモリと CPU (`memory/`: 判定・この PC の値・WSL・保存・1 周、`memory_routes`)。段5g-2 で依頼の実行 (`operations/`: 要求の形・受け付け・列・実行・退避・bundle・再認可・自己更新の後始末)、導入 (`bootstrap/`)、Revisor の別 OS のビルド (`revisor_build/`)、`operation_routes` |
| `excubitor_native_mesh` | 段5g | 他拠点とのつながり (`federation/`): ピアの保存、Cernere の workload の確認、署名と証明、署名付きの要求。拠点が本社から Vault の値を受け取る `vault/vault_source` (監督役と本体の両方が使う)。受け口・巡回・通知・リスナーは `excubitor_native_backend` |
| `excubitor_native_defense` | 段5h | この PC の守り: 通信監視と遮断 (`netwatch/`)、DNS フィルタ (`dnsfilter/`)、公開の入口 (`intrusion/`: 検知・切り離し・記録・中継)、毎日の防御の見張り (`security_defense/`)、安全の報告 (`security_reports/`)、Cloudflare の仲介 (`cf_tunnel/`)。組み上げとルートは `backend/guards` |
| `excubitor-viewer`・`excubitor_native_viewer` | 段5i | 統合ビューのワーカー (`dist/viewer/worker.js` の代わり)。`viewer/`: 見せるサービスの選び方、一覧の読み書き、ページ・スタイル・モジュールの書き換え、ヘッダーと cookie、中継。中継の土台は `excubitor_native_proxy` (`common/reverse_proxy`、公開の入口と共用) |
| `excubitor-session-runner`・`excubitor_native_session_run` | (C++ 版だけ) | Concordia の台帳の試行を 1 件だけ動かす。許しをもらい、この PC の設定にある製品を始め、報告し、子孫まで止めて数え、結果を返す (`session_run/`、[仕様](../spec/feature/session-runner.md)) |
| `excubitor_native_clusters` | 段6f | この PC の DB と KVS と控え: 起動ラッパー (`secret_launcher/`)、`local_postgres/`・`garnet/`・`test_clusters/`・`pg_backup/`、そのコマンド (`cli/cluster_commands`)。`ex-native` と本体が使う |
| `excubitor_native_watch` | 段6g | 定時の仕事: Ergo の更新の知らせ (`update/ergo_watch/`)、パッケージの点検 (`update/package_audit/`)、Discord の文の分け方 (`notify/`)、そのコマンド (`cli/watch_commands`)。config.enc に書く設定 (`secrets/settings`) もここ。`ex-native` と本体が使う |
| `excubitor_native_admin` | 段6g | 配布物の組み立て (`release/`) と管理者のコマンド (`cli/admin_commands`)。`ex-native` と本体が使う |
| `excubitor_native_mcp` | 段6a | MCP サーバー (`mcp/`): JSON-RPC、道具の一覧と引数の検査、`.mcp.json` の整合。`/mcp` は `backend/mcp_routes`、stdio は `ex-native mcp` |
| `excubitor-remote-mcp`・`excubitor_native_remote_mcp` | 段6b | Duet (claude.ai) 向けの MCP の窓口 (`dist/remote-mcp/main.js` と `ctl.js` の代わり)。`remote_mcp/`: 設定、OAuth の state (SQLite)、本人確認、許可リスト、道具 |
| `excubitor_native_terminal` | 段5i | SSH の画面 (`terminal/`): 接続先の控え、専用の Vault の資格情報、libssh2 で 1 回ずつのコマンド |
| `excubitor_native_core` | 段2 | catalog (js-yaml 4.3.2・zod 3.25 の再現)、config.enc・master 鍵・DPAPI、Vault、topology・版・子の環境変数の組み立て。段5f から鍵の作成と Vault の書き込みも (config.enc の書き込みは `excubitor_native_watch` の `secrets/settings`) |

## 依存

- C++23、CMake 3.24 以上 (MELPOT PC は 4.4)、VS2022 BuildTools または GCC / Clang
- OpenSSL 3 以上の開発版 (DEV-DT-123 は ShiningLight の 4.1.1。4 の非推奨警告は `OPENSSL_SUPPRESS_DEPRECATED` で抑える)
- Lapilli native: `lib/lapilli` サブモジュール (Node 側と同じ固定先) を `add_subdirectory` する。Lorica・nlohmann_json はそこから取得
- Lorica bf6e494: Lapilli が固定する版より新しい。Celeritas が契約 (`Lorica::contracts`) を使うため
- Portus 3265997、Celeritas 5d12535: サービス間の通信とチェーン。Windows では `lorica_contracts.dll` が exe と同じフォルダに出るので、一緒に配る
- SQLite 3.47.2 (amalgamation)・yaml-cpp 0.8.0: FetchContent で SHA-256 固定
- libssh2 (main の 42e3e67、2026-12-21): FetchContent で SHA-256 固定。最後の版 1.11.1 には 2025〜2026 年の修正が無い。次の版が出たら、その版へ替える

## ビルドとテスト

```sh
git submodule update --init lib/lapilli
npm run native:configure      # cmake -S native -B build-native
npm run native:build          # Release, parallel 3 (大きくすると MSVC が C1060 になることがある)
npm run native:test           # ctest
```

Git Bash から `CMAKE_CXX_FLAGS` を渡すときは `/DWIN32` がパス変換されるので `-D` 形式で書く。

## Node 版との突き合わせ

```sh
# excubitorctl: 偽の監督役 (使い捨ての endpoint) に対して全コマンドを両方で実行し、stdout / stderr / 終了コードを比べる
npm run native:ctl-parity -- --native build-native/Release/excubitorctl.exe

# 段2以降の「正解」: PC の実データから catalog・環境変数 (値は sha256)・IPC・HTTP を読むだけで取る
cd <動いている Excubitor のチェックアウト>
node <このリポ>/node_modules/tsx/dist/cli.mjs <このリポ>/scripts/native/dump.ts all --out <出力先>

# 段2: catalog・yaml・環境変数を Node 版と比べる (動いている Excubitor のチェックアウトで、PC の実データを読む)
cd <動いている Excubitor のチェックアウト>
node <このリポ>/native/tests/parity/common-parity.mjs --native <このリポ>/build-native/Release/ex-native.exe

# 段3a: C++ の IPC サーバーと Node の LocalControlServer に同じ生の入力を送り、応答を比べる
npm run native:supervisor-ipc-parity -- --native build-native/Release/excubitor-ipc-echo.exe

# 段3b: 待ち受け・作成時刻・名前とコマンドラインを Node 版と比べる (この PC の実プロセスを読むだけ)
npm run native:process-parity -- --native build-native/Release/ex-native.exe

# 段5a-1: C++ と Node が作る表 (sqlite_master の文・列・launch_profile) を比べる (一時ファイルだけを書く)
npm run native:schema-parity -- --native build-native/Release/ex-native.exe

# 段5: exe が自分で答えるルートを、同じ exe が起動した Node 本体の内部ポートの答えと比べる (一時フォルダの使い捨ての checkout。要 npm run build)
node native/tests/parity/backend-parity.mjs [--native <excubitor-backend>] [--keep] [--only <名前の一部>]

# 段5g: exe と Node 本体を 2 つの拠点として HTTPS で話させる (一時フォルダ、偽の Cernere。Linux・macOS だけ。要 npm run build と openssl)
node native/tests/parity/mesh-parity.mjs [--native <excubitor-backend>] [--keep]

# 段5g-2: 同じ依頼 (更新・デプロイ・退避・導入・データの移し替え・自己再起動) を exe と Node 本体に流し、残る記録と監督役への頼み方を比べる
# (一時フォルダの使い捨てのリポジトリと、答えるだけの監督役。要 npm run build)
node native/tests/parity/operations-parity.mjs [--native <excubitor-backend>] [--keep] [--only <名前の一部>]

# 段5h: 同じ要求・パケット・DNS の問い合わせ・外からの訪問を exe と Node 本体に流し、答えと残る記録を比べる (偽の tshark と DNS。Linux・macOS だけ。要 npm run build)
node native/tests/parity/guards-parity.mjs [--native <excubitor-backend>] [--keep] [--only <名前の一部>]

# 段5i: 画面・要約・レビュー・SSH・統合ビューを同じように比べる (偽のサービスと、ssh2 で作った SSH サーバー)
node native/tests/parity/pages-parity.mjs [--native <excubitor-backend>] [--viewer <excubitor-viewer>] [--keep] [--only <名前の一部>]

# 段6a: MCP SDK の本物のクライアントで exe と Node 本体につなぎ、HTTP と stdio の両方で道具の一覧と結果を比べる
node native/tests/parity/mcp-parity.mjs [--native <excubitor-backend>] [--keep] [--only <名前の一部>]

# 段6b: 同じ設定の Duet 向けの窓口 2 つを、偽の Excubitor と MCP SDK のクライアントで比べる (要 npm run build)
node native/tests/parity/remote-mcp-parity.mjs [--native <excubitor-remote-mcp>]

# 段6c: 偽の claude・gh・Concordia を付けた 2 つの導入先で、修正・調査・クラッシュの依頼と、AWS の窓口の答えを比べる (要 npm run build、Windows では動かない)
node native/tests/parity/auto-fix-parity.mjs [--native <excubitor-backend>] [--keep] [--only <名前の一部>]

# 段6e〜6g: 使い捨ての導入先 2 つで、Colab・DB と KVS・控え・配布物・定時の仕事を比べる。root でない利用者で流す (Linux。要 npm run build、DB は PostgreSQL 16 以上)
node native/tests/parity/colab-parity.mjs
node native/tests/parity/clusters-parity.mjs
node native/tests/parity/pg-backup-parity.mjs
node native/tests/parity/release-parity.mjs
node native/tests/parity/watch-parity.mjs

# 復号テスト用の暗号化ファイル (固定のテスト鍵) を作り直す
npm run native:crypto-fixtures
```

`dump.ts env` は Vault の鍵ファイルが揃っていないとき・拠点 (本社から値を受け取る設定) のときは何もしない
(鍵の新規作成やピアからの取得・控えの書き込みを起こさないため)。

## Node 版と違うところ (既知)

監督役が契約どおりの応答を返す限り、出力は Node 版と一致する。違うのは契約違反か極端な入力だけ。

- 監督役の応答が JSON として壊れているとき・スキーマに合わないときのエラー文言 (Node は V8 / zod の文、C++ は自前の文)。
- Windows のパイプ名を作るときのアカウント名の小文字化: Node は ICU、C++ は `LCMapStringEx(en-US)`。ASCII と一般的な文字は同じで、トルコ語の İ のような特殊な対応だけ違いうる。
- POSIX では、起動するサービスとシェルのコマンドに、標準の 3 本のほかの fd を渡さない (`process/inherited_fds.hpp`)。待ち受けのソケットも exec で閉じるので、監督役が強制終了されても、動き続けるサービスが口を塞がない。
- POSIX のソケットの置き場は末尾の `/` だけを整える (Node の `path.join` は `..` なども正規化する)。
- `ex-native dump env` は取得元ピアのある Vault を読まない (Node 版はピアから取り、控えを書く)。
- js-yaml の例外文と行・桁の表示は yaml-cpp のもの (壊れたファイルを issues に載せる点は同じ)。
- 監督役の名前付きパイプはリモートからの接続を拒む (`PIPE_REJECT_REMOTE_CLIENTS`。Node は付けない)。
- 大きすぎる行 (FRAME_TOO_LARGE) の後、C++ は接続を閉じる。Windows の Node は `socket.end()` がパイプでは EOF にならず開いたまま (応答の行は同じ)。
- 状態ファイルが壊れているときのエラー文 (Node は zod の文、C++ は自前の文)。どちらも監督役は起動しない。
- Windows の待ち受け・プロセス名・作成時刻・コマンドラインは `netstat` / `tasklist` / PowerShell を起動せず API (GetExtendedTcpTable・Toolhelp・GetProcessTimes・NtQueryInformationProcess) で読む。値は同じ (`process-parity.mjs`)。`netstat -p TCP` と同じく IPv4 だけ。
- POSIX の作成時刻は C++ のほうが細かい (Node は `ps -o lstart=` の秒、C++ は /proc・sysctl)。照合の許容は ±5 秒で同じ。
- Linux のプロセスの説明は /proc から読む。カーネルスレッドのコマンドラインは `ps args` の `[name]` ではなく名前だけ (待ち受けを持たないので引き取りには関わらない)。
- 段3c-3 で操作はすべて native で動く (起動・再起動は ProcessManager、docker-compose・Android・claude-port-fix も)。監督役の main への組み込み (注入する環境変数・catalog の再読込・Cernere への HTTP) は段3d。ProcessManager の無い組み立てでは、node などの start / restart が「not implemented in the native supervisor yet」を返す。
- Job からの脱出は Node と同じく WMI (Win32_Process.Create) で短命の launcher を起動する。Node は PowerShell の Invoke-CimMethod と、CreateProcessW を呼ぶ C# ヘルパーを挟むが、native は COM で WMI を呼び、launcher (`ex-native breakaway-launch`) が CreateProcessW を直接呼ぶ。launch spec の env 名 (`EXCUBITOR_BREAKAWAY_SPEC`)・形 (base64 JSON)・結果ファイル・エラー文言は同じ。
- `shell_run` は期限切れのとき、Windows では Job Object ごと止める (Node は `taskkill /T /F`)。POSIX では Node と同じく子に SIGTERM だけを送る。
- taskkill / kill の出力 (kill-port・停止の失敗の文) は UTF-8 として読み、壊れたバイトは置き換える。Node も UTF-8 として読むので、日本語の Windows の taskkill の文はどちらでも化ける。
- Windows で接続に失敗したときのエラー名は主な Win32 エラーだけを libuv と同じ名前にし、残りは `UNKNOWN`。
- 監督役は再起動の上限に達するとエラータスクを書くだけで、Concordia へ頼むのは本体の見回り (段6c)。別のコミットで起動したときの Concordia への通知は段5c で移した (`supervisor/deploy_notice`。C++ 版は表 `deploy_notices` に書いてから、届くまで送り直す) (再起動方針とエラータスクの記録は同じ)。
- 子へ渡す環境変数を重ねるとき、Windows では名前の大文字・小文字を区別しない (Node のオブジェクトは区別し、Windows の起動時に片方が残る)。
- Cernere の起動資格情報の HTTP は差し込み (`LaunchCredentialOptions::fetch`)。`excubitor_native_process` は Lapilli::net (Boost) をリンクしない。差し込みが無いと、通信できないときと同じ文で起動を断る。
- reaper は 1 回の見回りで対象ごとにスレッドを立てて並べて調べる (Node は Promise.all)。対象の列で明示の操作の後ろに並ぶ点、回数の数え方は同じ。
- docker の出力は Node と同じく各 64 KiB の末尾を残すが、stdout が 32 MiB を超えると木ごと止めて失敗にする (Node は末尾だけ残して続ける)。期限切れは SIGTERM・SIGKILL の段を踏まず Job / プロセスグループごと止める (文は `[timeout after 30000ms]`)。
- Android の設定の誤りの文は自前 (`Invalid android config: <項目>`。Node は zod の文)。adb の期限切れ・出力超過・起動失敗の文も自前。
- claude-port-fix の bash の候補から、Node のソースで文字化けしている OneDrive の候補を外した。期限切れの終了コードは -1 (Node は taskkill 後のコード)。
- Excubitor 本体は、管理するサービスと同じく Windows では WMI で Job の外に起動する (窓の無いコンソール、ログは追記)。Node は `detached: true` の spawn。止めるときは、自分で起動した本体には TerminateProcess (Node の `child.kill` と同じ)、引き取った本体には taskkill /T /F を使う。
- /health は Lapilli::net を使わず、ループバック専用の HTTP/1.1 GET で読む (Content-Length・chunked・接続の終わりまでの 3 通り)。失敗の文は fetch と同じく `fetch failed`、期限切れは `The operation was aborted due to timeout`。
- readiness timeout は本体を起動するたびに env → config store (`settings.backendReadinessTimeoutMs`) → 90 秒の順で決める。
- 監督役の起動時の preflight は準備ができているか (fail が無いか) だけを見る。ポートが使用中という warn は結果を変えないので、待ち受けの一覧は取らない (画面の `/launch/preflight` と `/launch/start` は取る)。
- `excubitor-supervisor.exe` は Node の `dist/service-runner.js` と同じ引数を受け、作業フォルダを Excubitor の checkout として動く。Job からの脱出の launcher (`breakaway-launch`) も同じ exe。本体 (backend) を動かす Node は PATH の `node` (Node 版は監督役自身の Node)。
- 監督役のログは pino と同じ形の行を `data/process-logs/excubitor-supervisor.log` と stdout に書く。Node では監督役の内部 (`excubitor.local-control`) のログは stdout だけだったが、native はファイルにも書く。
- 停止は Ctrl+C / Ctrl+Break / コンソールを閉じる (POSIX は SIGINT / SIGTERM)。Task の「終了」は TerminateProcess なので、Node 版と同じくサービスと本体は残る。
- Vault の取得元ピアを持つ拠点 (段5g) は、起動のたびに本社へ値を取りに行く。届かないときだけ最後の控えを使い (`vault_cache_fallback: false` のサービスは止める)、本社が断ったら控えを捨てて起動しない。監督役の起動と画面の preflight で同じ。
- 毎日の更新 (update/daily) は監督役の中で 30 秒ごとに予定を見る。起動時は中断した実行の回復を新しい日より先に行い、回復に失敗したら自動更新を止めてエラータスク (critical) と Discord に知らせる。更新中は操作を拒み、autostart と引き取ったプロセスの回収を見送る。Discord の webhook は env `EXCUBITOR_DISCORD_WEBHOOK_URL` → config store の順で読む。
- `excubitor-backend.exe` (段4a) は作業フォルダを Excubitor の checkout として 17332 (`EXCUBITOR_PORT`) で受け、Node 本体 (`dist/server.js`) を空いているループバックのポートで起動して (`EXCUBITOR_LISTEN_PORT`、`EXCUBITOR_PORT` は公開ポートのまま) 要求を転送する。/health は exe の pid と instance token で答える (`node_pid` が Node 本体)。段4b から監督役は、自分の exe と同じフォルダに `excubitor-backend.exe` があればそれを本体として `--service --node=<node>` で起動する。`EXCUBITOR_BACKEND_RUNTIME=node` で Node の `dist/server.js` の直接起動に戻る (`native` は exe が無ければ起動しない)。
- runtime `native` は、cwd からの相対パスか絶対パスの `exec` を `exec_args` で、shell を使わず直接起動する (`process/native_exec`)。スクリプト・ディレクトリ・見つからない実行ファイルは preflight で設定エラー。pid・生成時刻・実行ファイルのパス (`service_instances.extra.executable`) が全部一致したときだけ、再起動後も管理下に戻す。設計は `spec/plan/breakaway-launcher-process-ownership-fable-packet.md` の「実装: runtime native」。
- Cernere の起動資格情報は Lapilli::net (Boost.Beast・OpenSSL) の HTTPS で取る。Boost 1.87 のヘッダーは Lapilli が版と SHA-256 を固定して取ってくる。
- 監督役は自分の使う表 (services・service_instances・error_tasks・audit_log・launch_profile・service_prefs など) だけを作る。ログ・メモリ・拠点連携などの表は backend が開いたときに作る。
- /health (段5a-3) は exe 自身の pid・版・起動モード・起動時刻で答える。Node 本体の様子は `node_pid`・`node_ready`・`node_checked_at` に分けて返し、Node が答えない間は今までどおり 503 (`error: node_backend_not_ready`)。
- Cloudflare Access の JWT (段5a-4) の base64url は規格の文字だけを受ける (Node の `Buffer.from` は余分な文字を読み飛ばす)。
- 監視 (段5b): ポートの占有の Redis キャッシュは使わない (読むのは exe だけ)。プロセス一覧は Windows では PowerShell を起動せず OS から直接読む。HTTP の死活の失敗は原因まで書く。同じ周で多数が落ちたら 5 秒後に確かめ直し、通知は 1 件にまとめる。`window_min` が数でないときは 120 分にする (Node は空の答え)。応答に `ops` を足した。
- 制御と更新 (段5c): 更新の一覧と新しいリポの検出は Redis に置かない (読むのは exe だけ)。`catalog-info` の書き込みは `logs/excubitor-diagnostic.log` ではなくふつうのログに残す。毎日の更新のタイムゾーンは IANA の正式な綴りだけ (Node の Intl は大文字小文字の違いも受ける)。`/api/v1/deploy-status` を足した。
- ログ (段5d): `/api/v1/logs/llm` は Redis に控えず、最初の要求から読んだ結果を返す。`error-tasks`・`error-rules` の本文の形が違えば 400。遅い SSE の読み手には 10000 行までしかためない。
- 秘密 (段5f): 開けない `config.enc` は、書き直す前に `config.enc.unreadable` として残す。鍵とトークンの新しいファイルは一時ファイルを挟まず「無いときだけ作る」で書く。`vault.json` が壊れているときのエラー文は自前。
- 拠点 (段5g): 他拠点への HTTPS は OS の証明書ストアを使い、`NODE_EXTRA_CA_CERTS` は読まない。外から来た `x-excubitor-native-*` ヘッダーは落とす。拠点間リスナーの同時接続は 64 まで。
- 依頼 (段5g-2): 導入の契約書が壊れているときの文は自前。Mac でない拠点への revisor-build は、相手を確かめてから 503 を返す。違いの一覧は計画書の「段5g-2 で変えたもの」。
- 守り (段5h): 公開の入口は 17332 が開いた後に裏で立ち上がり、その間の状態は `starting`。入口が自分で返す答えは `content-length: 0` で接続を閉じる。違いの一覧は計画書の「段5h で変えたもの」。
- 残りの画面 (段5i): SSH は PuTTY 形式の鍵を読まず、SHA-1 の `ssh-rsa` だけのサーバーにはつながらない。起動時の `npm install` はしない。違いの一覧は計画書の「段5i で変えたもの」。
- MCP (段6a): クライアントが切れたら道具の要求も切る。違いの一覧は計画書の「段6a で変えたもの」。
- AWS の計算ジョブ (段6d): 違いの一覧は計画書の「段6d で変えたもの」。
- Colab 拠点ランナー (段6e): 違いの一覧は計画書の「段6e で変えたもの」。
- この PC の DB と KVS (段6f): 違いの一覧は計画書の「段6f で変えたもの」。
- 自動修正 (段6c): 違いの一覧は計画書の「段6c で変えたもの」。
- Duet 向けの窓口 (段6b): 読むだけの道具を 2 つ足し、停止の道具を出さない。違いの一覧は計画書の「段6b で変えたもの」。
- メモリ (段5e): サービスの CPU はプロセス一覧を読んだ時刻の差で出し、同じ一覧を 2 回見た周は不明にする (Node は 0%)。vmmem は `tasklist` ではなくプロセス一覧から取る。
