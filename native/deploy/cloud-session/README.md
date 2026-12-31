# クラウドのセッションに置く 1 組

クラウドの Claude に、Concordia の台帳の仕事を 1 件だけさせるための物。どう動くかは [`spec/feature/session-runner.md`](../../../spec/feature/session-runner.md) の「セッションの Claude に仕事をさせる製品」。
**ここにあるのは、作る台本だけ。** 本物のクラウドではまだ 1 度も動かしていない。偽の Claude とは、Concordia の `native/tests/e2e/session_run_loop.mjs` の `routine_kit`・`cloud_kit` で通してある。

## 作る

Ubuntu 24.04 の x86_64 (クラウドのセッションと同じ) で。

```
cmake -S native -B build-native -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-native --target excubitor-session-runner excubitor-session-task
bash native/deploy/cloud-session/make-kit.sh --build build-native --out <新しいフォルダ> --target <台帳に登録する起動先の名前>
```

| できる物 | 使う所 |
|---|---|
| `cc-run/` | 結果を戻す**非公開**のリポジトリの、一番上に置いて commit する。実行ファイル 2 つ、始める台本 `run.sh`、手順 `steps.md`、`SHA256SUMS` |
| `prompt.md` | ルーティンに保存する文 |
| `register/workflow.json` | 台帳への登録 (`POST /v1/admin/session-runs/workflows`) の本文。1 日 5 件・同時に 1 件・1 時間まで。登録する人が変えてよい |

`cc-run/` を作り直すと実行ファイルの SHA-256 が変わる。登録も新しい版にしないと、台帳が許しを出さない。

## なぜ、組み立てた物を置くか

クラウドの中では組み立てない。公式の文書 (2026-12-31 に確認) では、準備のスクリプトはおよそ 5 分まで、セッションに付けていないリポジトリのソースの書庫は公開の物でも取れず、`sqlite.org` は既定の許しに無い。
置いておけば、準備のスクリプトも、外への通信の許しも要らない。環境のネットワークは `None` でよい見込み (GitHub への push は別の道を通る、と文書にある。本物では未確認)。

## セッションの中

`bash cc-run/run.sh <番号> <世代>` が、`SHA256SUMS`・足りないライブラリを確かめ、`/tmp/cc-run` を作り、ランナーを始める。**1 台で 1 件だけ。** `/tmp/cc-run` があれば始めない。
何も入れず、どこへも送らない。鍵もトークンも要らない。

| `input` の名前 | 中身 |
|---|---|
| `task` | 頼みの文。長くてよい |
| `item` | 何についてか。1 行。省ける |
| `previous` | 前の段の答えの場所 `<リポジトリ> <枝> <コミット>`。省ける。答えは始める前に、このリポジトリの clone から取り出しておく |

| 終了コード | 意味 |
|---|---|
| 0・1・3・4 | ランナーの物 (0 結果を渡した、1 人が見る、3 引き受けなかった、4 許しが出なかった) |
| 5 | 番号か世代の形が違う |
| 6 | 1 組が作った時と違う、ライブラリが足りない、clone の中でない、もう 1 件した |

CLI (`claude --cloud`) から始める時は、起動役の設定の `args` をこう書く。することは `steps.md` にある。

```json
["--cloud", "cc-run/steps.md に書かれたとおりに、試行の番号 {attemptId}、世代 {ledgerEpoch} の仕事を 1 件だけする。"]
```

**リポジトリに push できる人は、`cc-run/` も書き換えられる。** 実行ファイルを替えれば台帳の登録と合わなくなるが、`run.sh` と結果の枝は守れない。だから非公開にし、人が見る仕事だけに使う。
