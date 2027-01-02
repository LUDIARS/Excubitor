# セッションの実行のランナー {#SPEC-EX-SESSION-RUNNER}

Concordia の[1 回だけ動かす台帳](https://github.com/LUDIARS/Concordia/blob/main/spec/feature/session-runs.md)から許しをもらい、
この PC の製品を 1 つ動かし、片付けて、結果を返す実行ファイル。C++ 版 (`native/`) だけにある。
1 件の試行で 1 プロセス。常駐も、控えも、自動の再起動も持たない。

台帳の約束 (許しは 1 回、実行権は 1 つ、見えなくなったら `unknown`) は台帳の側が守る。ここが守るのは次のこと。

| ID | 守ること |
|---|---|
| EX-SR-01 | 許しが返るまで、製品を始めない。返らなければ何もせずに終わる |
| EX-SR-02 | 動かしてよい物は、この PC の設定 (`runner.json`) に書いた物だけ。渡された注文からは、実行ファイルも引数の形も足せない |
| EX-SR-03 | 名乗る SHA-256 は、その場で測った値。設定には書けない。許しの後に実行ファイルが変わっていれば始めない |
| EX-SR-04 | 入力の値は、決めた場所に 1 つの文字列として入れる。改行のある値は、ファイルでだけ渡す。シェルを通さない。引数の頭に来る値は `-` で始められない |
| EX-SR-05 | 製品の環境変数は、動くのに要る決まった名前と、設定に書いた物だけ。ランナーの環境は渡さない |
| EX-SR-06 | 終わったら、製品が残した子孫まで止め、数えて返す。数えられなければ「残り 0」と言わない |
| EX-SR-07 | ランナーが落ちたら、製品も終わる |
| EX-SR-08 | 鍵・入力の値・本文を、ログにも標準出力にも書かない |

## 使い方

```
excubitor-session-runner --config <runner.json>      # 注文は標準入力の 1 行
```

```json
{ "schemaVersion": 1, "attemptId": "e1-….…", "ledgerEpoch": "e1-…", "service": "ergo-studio", "operation": "capture", "profile": "cpu", "target": "head-office" }
```

標準出力に 1 行だけ返す。

| 行 | 意味 |
|---|---|
| `{"state":"accepted"}` | 注文を引き受けた。この後で台帳に許しを求める。呼んだ側は待たなくてよい |
| `{"state":"refused","reason":"…"}` | 何もしていない。終了コード 3。`config_unusable`・`order_unusable`・`product_not_listed`・`product_unreadable`・`files_folder_unusable`・`system_unsupported` |

終了コード: 0 結果を台帳かワーカー用 Cc が受け取った / 1 人が見る / 2 使い方が違う / 3 引き受けなかった / 4 許しが出なかった。

## 設定 (`runner.json`)

```json
{ "workerEndpoint": "\\\\.\\pipe\\concordia-worker",
  "logDir": "C:/ProgramData/LUDIARS/session-runs",
  "products": [ { "service": "ergo-studio", "operation": "capture", "profile": "cpu",
                  "executable": "C:/Tools/ergo-studio/ergo-studio.exe", "args": ["--capture", "--date", "{input.date}"],
                  "cwd": "C:/Tools/ergo-studio", "env": {}, "passEnv": [], "describe": { "vulkan": "cpu" } } ] }
```

| 欄 | 決まり |
|---|---|
| `workerEndpoint` | 同じ PC のワーカー用 Cc (`concordia-worker`) の口。Unix ソケットの絶対パスか `\\.\pipe\名前`。形は Concordia の `spec/feature/execution-worker.md` 第 2 章 |
| `ccUrl` | ワーカーの居ない所で使う。同じ PC の Cc (`http://`) か、`https://`。道は書かない。`workerEndpoint`・`ccUrl`・`runBranch` のどれか 1 つだけ |
| `runBranch` | クラウドのセッションの中で使う。`{"repository": "<渡された clone の絶対パス>", "remote": "origin", "reportSec": 60}`。頼みと答えを GitHub の枝で運ぶ (下の「枝で運ぶ道」) |
| `executable`・`cwd` | 絶対パス。`.cmd` と `.bat` は断る |
| `args` | `{input.名前}` を入力の値に替える。`{input.名前?}` は、来なければ空にする。ほかは、来た入力は全部使い、書いた名前は全部来ていなければ始めない |
| `env`・`passEnv` | 足す値と、ランナーの環境から渡す名前 |
| `describe` | この場所にできること。登録の `requires` と一字一句同じでなければ、台帳が許しを出さない |
| `health` | `service` の仕事だけ。`{"url": "http://127.0.0.1:…", "everySec": 15}` |
| `filesDir` | 製品が作るファイルの置き場 (絶対パス)。試行ごとの新しいフォルダを作り、`args` の `{filesDir}` に入れる。片方だけでは断る。製品が `answer.md` を残せば、その文を結果に添える (人が Cc の画面で読むため)。65,536 バイトまでで、長ければ字の切れ目で先頭だけにする。CR は落とし、改行とタブのほかの制御文字は `U+FFFD` に替える。UTF-8 でなければ、わけだけを添える |
| `inputDir` | 長い文の入力の置き場 (絶対パス)。`args` の `{inputFile.名前}` は、その入力の値を書いたファイルのパスに替わる。1 つの引数の全部として書く。試行ごとの新しいフォルダに置き、終わったら消す。片方だけでは断る |
| `harnessClose` | `{"nexus": "<nexus の絶対パス>", "store": "<Nexus の保存のフォルダ>"}`。ワークフローの工程の仕事だけ、終わりに `nexus harness close --store …` を呼ぶ (下の「判定の記録を閉じる」) |
| `logDir` | 製品の出力の置き場所。無ければ捨てる |

知らない欄は断る。秘密は書かない。交換用の資格は、同じ PC のワーカー用 Cc か、クラウドの通信の出口が付ける。

## 動き

1. `claim`。返事を失えば同じ乱数で聞き直す (15 分まで)。制限時間は、最初に届いたかもしれない `claim` から数える
2. 許しの中身が注文と同じか、実行ファイルが変わっていないかを確かめ、製品を始める
   ワークフローの工程の仕事なら、`CONCORDIA_WORKFLOW_RUN_ID`・`CONCORDIA_WORKFLOW_NODE_ID`・`CONCORDIA_WORKFLOW_ATTEMPT` を製品の環境に足す (製品の中の開発ツールの判定の記録に付ける番号)。台帳が答えた値で、入力からは変えられない
3. 15 秒ごとに報告する。答えが無くても仕事は続ける
4. 次のどれかで終わる

| 終わり方 | 結果 |
|---|---|
| `one-shot` が終了コード 0 で終わった | `succeeded` |
| `one-shot` がほかのコード、または信号で終わった | `failed` (`exit_code`・`killed_by_signal`) |
| `one-shot` が制限時間を過ぎた | `failed` (`time_limit`) |
| `service` が制限時間まで動いた | `succeeded`。合否は台帳が最後の health で決める |
| `service` が先に終わった | `failed` (`service_exited`) |
| 取消が来た | `cancelled` |
| 報告を断られた | `failed` (`report_refused`) |
| PC がランナーを止めようとしている | `failed` (`runner_stopped`) |

5. 終わるように頼み、片付けの時間の半分まで待ち、残りは強制して止め、数える
6. `finish`。受け取られるまで同じ中身で送り直す (6 時間まで。PC が止めようとしているときは 60 秒まで)。ワーカー用 Cc が `kept` (預かった) と答えれば終わる。後はワーカーが届ける

## 判定の記録を閉じる

製品の中の開発ツールの判定は、Nexus がその PC で控えて管制へ送る。工程が終わっても、それだけでは「全部そろった」か分からない。だから `harnessClose` のある製品では、ランナーが終わりを知らせる。

- 呼ぶのは、台帳の答えに工程の番号がある時だけ。製品と同じ環境と、同じ 3 つの番号を渡す
- 順番は、製品の片付け → 閉じる → 結果。**何か残っている (`leftover`) か、数えられない (`unknown`) 時は閉じない。** 残った物の判定が、閉じた後に捨てられるため
- 製品を始められなかった時も閉じる。「判定は 0 件」になる
- 10 秒で打ち切る。閉じられなくても、仕事の結果は変えない。その工程は、管制で「収集不明」になる

## 枝で運ぶ道 (`runBranch`)

形の正本は Concordia の `spec/feature/run-branch.md` (契約 `cc-run-branch/1`)。上の動きは変わらない。

- 頼みを `claude/run-<番号の SHA-256>` に書き、本社の Nexus が書いた答えを `…-cc` で読む。鍵はここへ来ず、乱数は書かない
- 渡された clone の作業中のファイル・枝・索引には触らない。強制の push はしない。先に始めた同じ試行のランナーが居れば、書けないので何も始めない
- 報告は書くだけで待たない。取消は、前の報告への答えで知る
- 結果は枝に置けたら、1 分まで答えを待って終わる。置けない間は、上と同じに送り直す
- `filesDir` の中身は `…-files` に置く。100 件・50 MB まで。リンクや変わった名前があれば 1 つも送らず、理由だけを結果に添える

## セッションの Claude に仕事をさせる製品 (`excubitor-session-task`)

登録したプログラムではなく、クラウドのセッションの Claude 自身に考えさせる時の製品。ランナーから見ればほかの製品と同じで、契約は変わらない。モデルは呼ばず、何も起動しない。フォルダを介して渡すだけ。

```json
{ "service": "claude-cloud", "operation": "answer", "profile": "cpu", "executable": "/opt/cc-run/excubitor-session-task",
  "args": ["--dir", "/tmp/cc-task", "--out", "{filesDir}", "--task-file", "{inputFile.task}",
            "--item", "{input.item?}", "--previous", "{input.previous?}", "--repository", "/home/user/runs"], "cwd": "/tmp", "filesDir": "/tmp/cc-files", "inputDir": "/tmp/cc-input", "describe": { "claude": "session" } }
```

| 順番 | する人 | すること |
|---|---|---|
| 1 | 製品 | `--dir` を新しく作り、頼みを `task.md` に置く |
| 2 | セッションの Claude | `task.md` を待って読み、仕事をして、答えを `answer/answer.md` に書く。ほかのファイルも `answer/` に置ける |
| 3 | セッションの Claude | 最後に `done` を作る。中身は、できたら `ok`、できなければ `failed` |
| 4 | 製品 | `answer/` の中身を `{filesDir}` へ写して終わる。後はランナーが枝 `…-files` に置く |

| 終了コード | 意味 |
|---|---|
| 0 | 答えがある |
| 1 | フォルダが使用中か、読み書きできない |
| 2 | 使い方が違う |
| 3 | `ok` なのに、渡せる `answer.md` が無い (空、リンク、変わった名前、100 件・50 MB を超えた) |
| 4 | Claude が `failed` と言った。書いた物は渡す |

- `--item` (何についてか) と `--previous` (前の段の答えの場所。`<リポジトリ> <枝> <コミット>` の 1 行) は省ける。あれば `context.md` に書き、前の答えはセッションの clone (`--repository`) で枝から取り出して `previous/answer.md` に置く。そのコミットがその枝の物でないか、読めなければ、頼みを見せずに終わる (1)。
- **許しが出るまで、頼みは `task.md` に出ない。** 許しが出なければランナーが終わるので、セッションはそれを見て終わる。
- **1 つのセッションは 1 件だけ。** フォルダに何かあれば始めない。前の仕事の答えを、次の仕事の答えにしない。
- 制限時間はランナーが見る。時間が来た時に書きかけの答えは渡さない。
- 答えの正しさは見ない。頼みと答えは枝に残るので、非公開のリポジトリだけで使う。
- 頼みは長い文でよい。改行もそのまま渡る。長さは管制が決める (Concordia の `spec/feature/session-runs.md` の `textKeys`、16,384 バイトまで)。

## 子孫の数え方

| OS | やり方 | 分からないこと |
|---|---|---|
| Linux | 孤児の親をランナーにして、`/proc` をたどる。別のセッションに移った物も見つかる | ランナーが強制して落とされたとき、製品は止まるが、その子は残ることがある。台帳では `unknown` になる |
| Windows | 全部を 1 つの Job に入れる。ランナーが落ちても全部止まる。窓の無い製品には「終わって」と頼めないので、すぐ強制する | Job の外で作らせたプロセス (WMI など) |
| ほか | 数えられないので引き受けない (`system_unsupported`) | |

## 確かめた範囲

`native/tests/session_run_test.cpp`: 台帳・時計・製品が偽物の筋書きと、本物のプロセス (終了コード、強制の停止、Linux では残された子孫)、ワーカーの口への本物の接続。
`native/tests/session_task_test.cpp`: Claude のふりをする試験が、フォルダに答えを置く。本物の Claude では確かめていない。
まだ確かめていない: 本物の製品、本社PC、クラウドの中。
