# C++ 移行の引き継ぎ (2026-12-24)

Excubitor の Node→C++ 移行 ([`native-migration.md`](native-migration.md)) を引き継ぐための資料。
計画書が正本で、ここには「どこまで済んだか・PC で何が動いているか・続け方・つまずいた所」だけを書く。

## 方針 (利用者の指示)

- 「NodeJS部分全部撤去できるようにして」: Excubitor の実行時に Node を使わない。画面 (`frontend/`) だけ TS のまま (Node はビルドの道具)。
- 「今後nativeで動かしたいからテストはnativeのみにしよう」: 新しいテストは C++ (`native/tests/`、ctest) に書く。TS のテストは足さない。
- 「移植完了まで確認は不要。続けて。」: 段ごとに利用者へ確認を取らずに進めてよい。
- 変更は Revisor のローカル PR で出す。動いている Excubitor の停止・差し替えは利用者の一言の後だけ (PC の native 化は 2026-12-14 に「nativeに切り替えていく / やって」で了承済み。以後の exe の入れ替えはその続き)。

## 済んだもの

| 段 | PR | 中身 |
|---|---|---|
| 0〜3 | 〜#297 | 土台、excubitorctl、共通部品、監督役 (`excubitor-supervisor.exe`) |
| 4a/4b | #302 | `excubitor-backend.exe` が 17332 を受けて Node 本体 (`dist/server.js`) へ中継、監督役が exe を本体として管理 |
| runtime native | #303 | catalog の `runtime: native` (Conflux の C++ 版など実行ファイルを直接起動、所有権の照合) |
| — | #308 | Node のマイグレーションを `tx.immediate()` |
| 5a-1 | #309 | 本体の表すべてを exe が作る (`db/excubitor_schema`、Node の文のまま、`schema-parity.mjs`)、liveness_history の掃除を exe が持つ |
| — | #313 | 監督役の catalog 同期を 1 トランザクションに、変わらない行は書かない (下の「つまずいた所」) |
| 5a-2 | #315 | `FragmentCache` (fragment ごとの last-known-good、監督役と exe)、exe の catalog 監視 → 内部ポートで Node に再読込 |

exe が受け持ったものは `EXCUBITOR_NATIVE_OWNS` (`native/src/backend/native_owned.hpp`) で Node に渡し、Node は `src/shared/native-owned.ts` の `nativeOwns()` を見て回さない。今は `retention,catalog-watch,monitor,updates,logs,memory,federation,guards,viewer,mcp,auto-fix,aws-compute,colab,pg-backup`。exe から Node への呼び出しは内部ポートの `/api/v1/internal/native/*` (起動ごとの `EXCUBITOR_NATIVE_TOKEN`、17332 からは 404)。

## 出したもの (main へは Revisor の審査待ち)

段ごとの枝を前の枝の上に重ねている。GitHub Actions の `native` は `native/**` への push で Windows と Linux の両方を動かす。

| 段 | 枝 | 中身 |
|---|---|---|
| 5a-3・5a-4 | `native/5a-3` | 起動モードと版の判定、/health を exe 自身の値で答える。exe が答える API の受け口とブラウザの守り、`/api/v1/system`・`/api/v1/topology`、`backend-parity.mjs`、Linux で `backend_relay` のテストが終わらない件と `service_start` の 2 件の修正 |
| 5b | `native/5b` | 監視のループとサービスを読むルート (`native/src/monitor/`、`backend/service_routes`)。Node は `monitor` を渡されたら自分では回さない |
| 5c | `native/5c` | 制御・ランチャー・検出・更新のルート (`backend/control_routes`・`launch_routes`・`discovery`・`update_routes`、`native/src/update/`)。監督役と本体で preflight と環境変数の組み立てを共用。`/api/v1/deploy-status` を足した |
| 5d | `native/5d` | ログ (`native/src/log/`、`backend/log_routes`)。DuckDB は共有ライブラリを実行時に読む。CI は `npm ci` の後に `native.log` をもう一度走らせて Parquet を確かめる |
| 5e | `native/5e` | メモリと CPU (`native/src/memory/`、`backend/memory_routes`)。資源のアラートは 5g まで Node へ渡す |
| 5f | `native/5f` | 秘密 (`native/src/secrets/settings`・`agent_token`、`native/src/vault/` の書き込み、`backend/config_routes`・`vault_routes`)。master 鍵とトークンは exe が Node より先に作る |
| 5g-1 | `native/5g` | 拠点 (`native/src/federation/`・`vault/vault_source`・`overview/`、`backend/federation_routes`)。リスナー 17335 と巡回は exe。(Colab は 6e で exe が答えるようになった。)2 拠点の突き合わせは `native/tests/parity/mesh-parity.mjs` |
| 5g-2 | `native/5g-2` | 依頼の実行 (`native/src/operations/`・`bootstrap/`・`revisor_build/`、`backend/operation_routes`)。Node は `federation` を渡されたら依頼の列も拠点のルートも作らない。同じ依頼を exe と Node に流して記録を比べるのは `native/tests/parity/operations-parity.mjs` |
| 5h | `native/5h` | 守り (`native/src/netwatch/`・`dnsfilter/`・`intrusion/`・`security_defense/`・`security_reports/`・`cf_tunnel/`、`backend/guards`・`netwatch_routes`・`dns_filter_routes`・`cf_tunnel_routes`・`intrusion_routes`)。Node は `guards` を渡されたら始めない。2 つの使い捨ての導入先を並べて比べるのは `native/tests/parity/guards-parity.mjs`。入口の答えの 1 バイトごとの正解は `scripts/native/make-intrusion-fixtures.ts` で Node 版から取る |
| 5i | `native/5i` | 残りのルート (`backend/hub_routes`・`review_routes`・`terminal_routes`、`native/src/terminal/`、`common/static_files`) と統合ビュー (`native/src/viewer/`、プログラム `excubitor-viewer`)。中継の土台は `common/reverse_proxy` に出し、公開の入口 (5h) と共用。本物の SSH サーバーと 2 つの導入先で比べるのは `native/tests/parity/pages-parity.mjs` (この PC に LAN のアドレスが要る。無ければ `ip addr add 10.99.0.1/32 dev lo`) |
| 6a | `native/6a` | MCP (`native/src/mcp/`、`backend/mcp_routes`、`ex-native mcp`)。道具を足す・変えるときは `mcp/tool_list.cpp` (一覧と引数の形) と `mcp/tools.cpp` (何を呼ぶか)。Node 版 (`src/mcp/`) も残っている間は両方直し、`npx tsx scripts/native/make-mcp-fixtures.ts` で正解を取り直す。突き合わせは `native/tests/parity/mcp-parity.mjs` |
| 6b | `native/6b` | Duet 向けの窓口 (`native/src/remote_mcp/`、プログラム `excubitor-remote-mcp`)。HTTP の受けは `backend/http_relay`、MCP のやり取りは `backend/mcp_routes` の `answer_mcp_post` を 6a と共用。道具は `mcp::ToolHost` を実装した `remote_mcp/tools.cpp`。Node 版 (`src/remote-mcp/`) を直すときは `npx tsx scripts/native/make-remote-mcp-fixtures.ts` で正解を取り直す。突き合わせは `native/tests/parity/remote-mcp-parity.mjs` |
| 6c | `native/6c` | 自動修正 (`native/src/auto_fix/`、`backend/auto_fix_routes`)。CLI の起動の規則 (モデルの役割、環境変数、npm の実体) は `Lapilli::one_shot`。git と偽の `claude`・`gh`・Concordia を付けた 2 つの導入先で比べるのは `native/tests/parity/auto-fix-parity.mjs` (POSIX だけ) |
| 6d | `native/6d` | AWS の計算ジョブ (`native/src/aws_compute/`、`backend/aws_compute_routes`)。Node 版 (`src/aws-compute/`) を直すときは `npx tsx scripts/native/make-aws-compute-fixtures.ts` で正解を取り直す (偽の AWS との 1 続きのやり取り。鍵の形の文字は置き換えてある) |
| 6e | `native/6e` | Colab 拠点ランナー (`native/src/colab/`、`backend/colab_routes`)。`colab` コマンドは root では動かず、その利用者の `~/.config/colab-cli/settings.json` で自動更新が切れていないと動かないので、突き合わせ `native/tests/parity/colab-parity.mjs` はそういう利用者を作って流す。2 拠点の土台は `native/tests/parity/support/mesh.mjs` (`mesh-parity.mjs` と共用) |
| 6f-1 | `native/6f` | この PC の DB と KVS (`native/src/local_postgres/`・`garnet/`・`test_clusters/`・`secret_launcher/`、`backend/cluster_routes`、`native/src/cli/cluster_commands`)。突き合わせ `native/tests/parity/clusters-parity.mjs` は Linux の PostgreSQL (16 でよい) を固定版の名前のスクリプトで包んで使う。postgres は root で動かないので、ふつうの利用者で流す |
| 6f-2 | `native/6f-2` | DB の控え (`native/src/pg_backup/`)。突き合わせ `native/tests/parity/pg-backup-parity.mjs` は 6f-1 と同じ土台 (`support/postgres.mjs`) に、CREATE DATABASE から古い版の知らない語を抜く中継を足したもの。3 分ほどかかる |
| 6g-1 | `native/6g` | 配布物の組み立てと管理者のコマンド (`native/src/release/`、`native/src/cli/admin_commands`)。突き合わせは `native/tests/parity/release-parity.mjs` |
| 6g-2 | `native/6g-2` | 定時の仕事の CLI (`native/src/update/ergo_watch/`・`package_audit/`、`native/src/notify/`、`native/src/cli/watch_commands`、ライブラリ `excubitor_native_watch`)。偽の `ergo_pkg`・npm・Concordia で比べるのは `native/tests/parity/watch-parity.mjs` (POSIX だけ) |

計画から変えた点: `/api/v1/federation/self` は listener (17335) と mesh_auth の中身が段5g のものなので、5a-3 では移さず 5g でまとめる。

## 次: 段7 (利用者の返事を待つ)

移植の段は 6g-2 で終わり。段7 (Node 本体をなくす) と PC での切り替えは、利用者が決めてから進める。切り替えで要ることは計画書の「切り替えのときに要ること」。ルートを 1 つ移すときの型:

1. `native/src/backend/` に `add_…_routes(router, …)` を書き、`excubitor_backend_main.cpp` で足す。足したルートは exe が答え、足していないものは Node へ中継される。
2. 書き込みや常駐ループを移すときは `native_owned.hpp` と `src/shared/native-owned.ts` に名前を足し、Node 側は `nativeOwns()` を見て回さない。
3. `native/tests/` に単体テスト、`backend-parity.mjs` の `cases` に突き合わせを足す。
4. `Health の絶対ルール` (CLAUDE.md) を守る: /health と一覧の要求時に DB の走査・外部通信・プロセス起動をしない。

## PC (MELPOT) で今動いているもの

- Task `Excubitor` の action: `D:\LUDIARS\Excubitor\data\native-supervisor\excubitor-supervisor.exe --service-name=Excubitor` (作業フォルダ `D:\LUDIARS\Excubitor`)。
- 監督役: 調査のため PDB 付きでビルドしたもの (`build-pdb`、ソースは main の efb01d6 と同じ、最適化も同じ)。次に入れ替えるときに `build-native` のものへ戻してよい。
- 本体: `excubitor-backend.exe` (段5a-2 入り)。Node 本体はその子 (`node dist/server.js --service`、内部ポート)。
- 同じフォルダの退避物: `excubitor-supervisor.prev.exe` (1 つ前の監督役)、`excubitor-backend.old*.exe` (前の本体、動いていなければ消してよい)、`excubitor-task-node.xml` (Node の監督役へ戻す Task 定義)。
- 戻し方: 本体だけ Node 直起動に戻すなら `excubitor-backend.exe` をフォルダから退ける (監督役は exe が無ければ `dist/server.js` を直接起動する。`EXCUBITOR_BACKEND_RUNTIME=node` でも同じ)。監督役ごと戻すなら Task を `excubitor-task-node.xml` で登録し直す。
- 以前からの起動失敗 (今回の移行とは無関係): pgweb・ludellus-stt (WMI ReturnValue=8)、mac-db-tunnel (MAC_TUNNEL_HOST 未設定)、quaestor (@ludiars/mail-inbox が無い)、7676 は Custos の node が持っている。

## 進め方

```bash
# worktree: D:\LUDIARS\.wt-Excubitor-native (main は Revisor のマージで D:\LUDIARS\Excubitor が進む)
git checkout -B native/<段> main
cmake -S native -B build-native -G "Visual Studio 17 2022" -A x64
cmake --build build-native --config Release --parallel 3
ctest --test-dir build-native -C Release
node node_modules/typescript/bin/tsc --noEmit -p .     # worktree の node_modules は本番チェックアウトへの junction
node scripts/native/sync-praesidium.mjs                 # 新しい .cpp を git add した「後」に流す (git ls-files を読む)
node D:/LUDIARS/Revisor/src/praesidium/cli.mjs --repo . --base main
node D:/LUDIARS/Revisor/src/cli.mjs pr submit --json-file <pr.json>   # {repository:"LUDIARS/Excubitor", head_ref, title, body}
node D:/LUDIARS/Revisor/src/cli.mjs pr show <番号>
```

- PR の本文は「## 実装内容」「## 受け入れ条件」で、最後に `🤖 Generated with [Claude Code](https://claude.com/claude-code)`。コミットの末尾は `Co-Authored-By:` 行。
- Revisor は作業ツリーにコミットしていない変更があると受け付けない。
- 新しいフォルダは `spec/domains/*.domain.json` に載っていないと Revisor が止める (`native/src/backend/` と `native/src/security/` は http-api に追加済み)。
- Boost を include する単位は `sync-praesidium.mjs` が `odeum-boost-1-87-0` を足す。
- テストの偽の Discord webhook は token を 10 文字未満にする (漏えい検査に引っかかる)。
- CMakeLists.txt は CRLF。書き換えは改行を保つ。

### PC への入れ方 (マージ後)

1. `D:\LUDIARS\Excubitor` (main) で `npm run build` (Node 本体の dist)。
2. **ブランチの切り替えや rebase の後は必ずビルドし直す**。worktree の HEAD が main と同じことを `git diff --stat HEAD <main の hash> -- native src` で確かめる。
3. `Stop-ScheduledTask Excubitor` → 監督役のプロセスが消えるまで待つ (15 秒では足りないことがある) → `excubitor-supervisor.exe`・`excubitorctl.exe`・`ex-native.exe` を上書き → `lorica_contracts.dll` を同じフォルダに置く (Celeritas を使う `excubitor-backend.exe` は、これが無いと起動の時点で止まる) → 動いている `excubitor-backend.exe` は名前を変えて退避してから新しいものを置く → `Start-ScheduledTask Excubitor`。監督役が止まっても本体とサービスは残る。
4. `excubitorctl.exe excubitor restart --json` で本体を新しい exe にする。`curl http://127.0.0.1:17332/health` で ok と node_pid を見る。

## つまずいた所

- **database is locked**: 監督役の回収 (reaper) が 5 秒ごとに catalog を読み直し、約 90 サービスを 1 件ずつコミットしていた。書き込みのロックが平均 6 秒・最大 17 秒握られ、本体の書き込みと起動時のマイグレーションが busy timeout (5 秒) を使い切り、健康確認の失敗で本体が止められた (2026-12-14 19:16)。#313 で直した。切り分けは「250ms ごとに `BEGIN IMMEDIATE` を timeout 0 で試す」計測と、監督役だけを止める比較でできた。
- 修正を別ブランチへ切り出したとき、元の作業ツリーから修正が消えた状態でビルドした exe を PC に入れてしまい、直っていないように見えた。入れる exe は main と同じソースからビルドしたものだけにする。
- cdb で監督役のスタックを採るときは `-pv` (止めない接続) で、コマンドは `-cf <ファイル>` に `~*k 40` と `qd` を書く。`-c` に `;` で並べると後ろがシンボルパスに読まれ、対象が止まったままになる。Release には PDB が無いので、要るなら `MSYS_NO_PATHCONV=1 cmake -S native -B build-pdb ... "-DCMAKE_CXX_FLAGS_RELEASE=/O2 /Ob2 /DNDEBUG /Zi" "-DCMAKE_EXE_LINKER_FLAGS_RELEASE=/DEBUG /OPT:REF /OPT:ICF"` (Git Bash は `/O2` をパスに書き換える)。

## 他から頼まれていること

- Conflux のセッションへ「runtime native が PC で使える」ことを伝える件は、セッション間の送信が `elevated_session_untrusted_device` で届かず、利用者経由にした。
