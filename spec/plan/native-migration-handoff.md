# C++ 移行の引き継ぎ (2026-12-15)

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

exe が受け持ったものは `EXCUBITOR_NATIVE_OWNS` (`native/src/backend/native_owned.hpp`) で Node に渡し、Node は `src/shared/native-owned.ts` の `nativeOwns()` を見て回さない。今は `retention,catalog-watch`。exe から Node への呼び出しは内部ポートの `/api/v1/internal/native/*` (起動ごとの `EXCUBITOR_NATIVE_TOKEN`、17332 からは 404)。

## 次: 段5a-3

計画書の表の 5a-3: safe mode・log safe mode の判定と `/health` を exe だけで答える、拠点の情報。

- safe mode / log safe mode の判定: `src/safe-mode.ts` (`detectSafeMode` / `detectLogSafeMode`、env と引数)。
- `/health` の Node 側: `src/index.ts` の `app.get('/health', ...)`。返すのは ok・service・version (`selfReportedVersion()`、`src/process/service-version.ts`)・pid・instance_token・safe_mode・log_safe_mode・started_at。今は exe の `backend/health_cache` が Node の答えをキャッシュして pid・token・node_pid を差し替えている。exe だけで答えるなら、版の解決 (`native/src/process/service_version.cpp` が既にある) と safe mode の判定を C++ に持ち、Node の死活は別の項目 (node_pid・node_ready) に分ける。`Health の絶対ルール` (CLAUDE.md) を守る: 要求時に DB・外部・プロセス起動をしない。
- 拠点の情報: `/api/v1/federation/self` (`src/federation/mesh-routes.ts` の `buildSelfRoutes`) の node 名 (`localNodeName()`、`EXCUBITOR_NODE_NAME` か hostname)・token_command・listener・mesh_auth。listener は 5g (17335) で移すので、5a-3 では node 名と token_command までにして、残りは Node へ中継のままでよい。
- 終わったら `native_owned.hpp` と `native-owned.ts` に名前を足し、計画書の表に印を付ける。

その後は計画書の順 (5b 監視 → 5c 制御と更新の窓口 → … → 6a〜6g → 7)。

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
- 新しいフォルダは `spec/domains/*.domain.json` に載っていないと Revisor が止める (`native/src/backend/` は http-api に追加済み)。
- Boost を include する単位は `sync-praesidium.mjs` が `odeum-boost-1-87-0` を足す。
- テストの偽の Discord webhook は token を 10 文字未満にする (漏えい検査に引っかかる)。
- CMakeLists.txt は CRLF。書き換えは改行を保つ。

### PC への入れ方 (マージ後)

1. `D:\LUDIARS\Excubitor` (main) で `npm run build` (Node 本体の dist)。
2. **ブランチの切り替えや rebase の後は必ずビルドし直す**。worktree の HEAD が main と同じことを `git diff --stat HEAD <main の hash> -- native src` で確かめる。
3. `Stop-ScheduledTask Excubitor` → 監督役のプロセスが消えるまで待つ (15 秒では足りないことがある) → `excubitor-supervisor.exe`・`excubitorctl.exe`・`ex-native.exe` を上書き → 動いている `excubitor-backend.exe` は名前を変えて退避してから新しいものを置く → `Start-ScheduledTask Excubitor`。監督役が止まっても本体とサービスは残る。
4. `excubitorctl.exe excubitor restart --json` で本体を新しい exe にする。`curl http://127.0.0.1:17332/health` で ok と node_pid を見る。

## つまずいた所

- **database is locked**: 監督役の回収 (reaper) が 5 秒ごとに catalog を読み直し、約 90 サービスを 1 件ずつコミットしていた。書き込みのロックが平均 6 秒・最大 17 秒握られ、本体の書き込みと起動時のマイグレーションが busy timeout (5 秒) を使い切り、健康確認の失敗で本体が止められた (2026-12-14 19:16)。#313 で直した。切り分けは「250ms ごとに `BEGIN IMMEDIATE` を timeout 0 で試す」計測と、監督役だけを止める比較でできた。
- 修正を別ブランチへ切り出したとき、元の作業ツリーから修正が消えた状態でビルドした exe を PC に入れてしまい、直っていないように見えた。入れる exe は main と同じソースからビルドしたものだけにする。
- cdb で監督役のスタックを採るときは `-pv` (止めない接続) で、コマンドは `-cf <ファイル>` に `~*k 40` と `qd` を書く。`-c` に `;` で並べると後ろがシンボルパスに読まれ、対象が止まったままになる。Release には PDB が無いので、要るなら `MSYS_NO_PATHCONV=1 cmake -S native -B build-pdb ... "-DCMAKE_CXX_FLAGS_RELEASE=/O2 /Ob2 /DNDEBUG /Zi" "-DCMAKE_EXE_LINKER_FLAGS_RELEASE=/DEBUG /OPT:REF /OPT:ICF"` (Git Bash は `/O2` をパスに書き換える)。

## 他から頼まれていること

- Conflux のセッションへ「runtime native が PC で使える」ことを伝える件は、セッション間の送信が `elevated_session_untrusted_device` で届かず、利用者経由にした。
