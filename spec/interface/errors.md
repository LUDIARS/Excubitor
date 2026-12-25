---
title: エラーと自動修正の API
type: interface
service: excubitor
domain: auto-fix
status: draft
---

# エラーと自動修正の API

ログから見つけたエラー (エラータスク) を読み、仕分け、見つける規則を足し、Claude Code に直させるか調べさせる API を定める。
検知は logging、修正の実行は auto-fix の領域に属する ([領域の分け方](../feature/domain-taxonomy.excubitor.md))。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f に、枝 `native/api-1`〜`native/api-12` の直しを足したもの (2026-12-25、コードを読んだだけで、動かしていない)

時刻は、応答ではどれもミリ秒の整数である。

## error.task.list

| 項目 | 内容 |
|---|---|
| 目的 | 画面、MCP が、見つかったエラーを読む |
| 口 | `GET /api/v1/error-tasks?state=` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `browser` (Errors は 5 秒おき、Dashboard は 10 秒おき)、`mcp` (`excubitor_error_tasks`)、`remote-mcp` (`ex_recent_problems`) |

要求: `state` (query、任意)。`open`、`ack`、`resolved`、`dismissed`、`snoozed`。省くか空なら全部。ほかの値は、エラーにならず空になる。
成功の `data`: `tasks` の配列。最後に見た時刻の新しい順に **200 件まで**。要素の主な項目:

| 項目 | 型 | 内容 |
|---|---|---|
| `id`、`severity`、`summary`、`state` | 文字列 | `summary` は規則の名前と、行の先頭 160 文字 |
| `rule_id`、`service_instance_id`、`service_code`、`service_name`、`log_excerpt`、`note`、`triaged_by` | 文字列か null | `rule_id` が null のものは、資源の監視が作ったもの |
| `occurrence_count` | 整数 | 同じ規則とサービスで、`open`、`ack`、`snoozed` の間に起きた数 |
| `first_seen_at`、`last_seen_at`、`created_at`、`updated_at` | 整数 | |
| `snooze_until`、`triaged_at` | 整数か null | |
| `auto_fix_state`、`auto_fix_run_id` | 文字列か null | 下の「自動修正の状態」 |
| `auto_fix_attempts`、`issue_dispatch_attempts`、`issue_dispatch_next_at` | 整数、整数、整数か null | |

固有のエラーは無い。残りがあるかどうかは応答から分からない。開いている数の全体は [`hub.summary.read`](monitoring.md#hubsummaryread) の `open_errors` で読む。
読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| `state=open` で 250 件ある | 新しい 200 件 |
| `state=unknown` | 200。`tasks` は空 |

## error.task.triage

| 項目 | 内容 |
|---|---|
| 目的 | 人が、エラーを確認済み、解決、無視、後回しにする |
| 口 | `PATCH /api/v1/error-tasks/:id` |
| 認証と認可 | 共通 |
| 副作用 | あり。その行の `state`、`note`、`snooze_until` と、`triaged_by` (操作者)、`triaged_at`、`updated_at` を書く |
| 使う相手 | 見つからない (画面に関数はあるが、どの頁からも呼んでいない) |

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `id` | 文字列 (path) | 必須 | |
| `state` | 文字列か null | 任意 | `open`、`ack`、`resolved`、`dismissed`、`snoozed` |
| `note` | 文字列か null | 任意 | 長さの上限は本文の上限だけ |
| `snooze_until` | 文字列か null | 任意 | ISO 8601 か、数字だけのミリ秒 |

省いた項目と null の項目は、今の値のまま残る。`note` は空文字で空にできる。`snooze_until` を消す方法は無い。
成功の `data`: `{"ok": true}`。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_body` | 0 | 項目の表に合わない。`detail` に `formErrors` と `fieldErrors` | 要求を直す |
| 404 | `not_found` | 0 | `id` の行が無い | 一覧を読み直す |

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| どれでも | `state` を付けた要求 | 行を書く。前の状態は見ない | 渡した `state` | 200 | 可。同じ要求は同じ結果で、時刻だけ進む |
| 行が無い | 形の合う要求 | 無し | 変更なし | 404 `not_found` | 一覧を読み直す |
| `snoozed` で `snooze_until` がある | その時刻が過ぎる | 1 分ごとに見て、`open` に戻す | `open` | - | - |
| `open`、`ack`、`snoozed` | 同じエラーがまた起きる | `occurrence_count` を増やす。`state` は変えない | 変更なし | - | - |
| `resolved`、`dismissed` | 同じエラーがまた起きる | 新しい行を作る | 新しい行が `open` | - | - |

`snooze_until` を付けずに `snoozed` にすると、前の時刻は消え、自分では `open` に戻らない。

| 入力・状況 | 期待結果 |
|---|---|
| `{"state":"snoozed","snooze_until":"2026-12-31T00:00:00Z"}` | 200。時刻を過ぎると、1 分以内に `open` に戻る |
| `{"state":"closed"}` | 400 `invalid_body` |

## error.rule.list

| 項目 | 内容 |
|---|---|
| 目的 | ログからエラーを見つける規則を読む |
| 口 | `GET /api/v1/error-rules` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない |

要求: 無し。
成功の `data`: `rules` の配列。名前の順。要素は `id`、`name`、`pattern`、`pattern_type` (`regex`、`keyword`)、`severity`、`service_codes` (**JSON の配列を文字列にしたもの** か null)、`is_active` (0 か 1)、`created_at`、`updated_at`。
固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 一度も足していない | 起動の時に入れる既定の規則だけが返る |

## error.rule.create

| 項目 | 内容 |
|---|---|
| 目的 | エラーを見つける規則を足す |
| 口 | `POST /api/v1/error-rules` |
| 認証と認可 | 共通 |
| 副作用 | あり。規則を一行足す。検知は 30 秒以内に読み直して使い始める |
| 使う相手 | 見つからない |

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `name`、`pattern` | 文字列 | 必須 | 1 文字以上 |
| `pattern_type` | 文字列 | 任意 | `regex` (既定。Perl の文法、大小を区別しない)、`keyword` (大小を区別しない部分一致) |
| `severity` | 文字列 | 任意 | 既定 `error`。値は確かめない。既定の規則は `warn`、`error`、`fatal` を使う |
| `service_codes` | 文字列の配列 | 任意 | 省くと全サービス。あるかどうかは確かめない |

成功の `data`: `{"ok": true, "id": 文字列}`。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_body` | 0 | 項目の表に合わない。`detail` に理由 | 要求を直す |

同じ名前や中身でも、送るたびに別の規則が増える。応答を受け取れなかったら、`error.rule.list` で確かめてから出し直す。変える API と消す API は無い。

| 入力・状況 | 期待結果 |
|---|---|
| `pattern` が正規表現として読めない | 400 `invalid_body`。保存しない |
| `name` が無い | 400 `invalid_body` |

## auto-fix.run.list

| 項目 | 内容 |
|---|---|
| 目的 | 自動修正と調査の、進み具合と結果を読む |
| 口 | `GET /api/v1/auto-fix/runs?error_task_id=` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない (画面に関数はあるが、どの頁からも呼んでいない) |

要求: `error_task_id` (query、任意)。省くか空なら全部。
成功の `data`: `runs` の配列。作った時刻の新しい順に 50 件まで。要素の項目:

| 項目 | 型 | 内容 |
|---|---|---|
| `id`、`error_task_id`、`service_code`、`agent` | 文字列 | `agent` は `claude-code` |
| `action_type` | 文字列 | `fix`、`investigate` |
| `state` | 文字列 | `running`、`fixed`、`verifying`、`succeeded`、`failed` |
| `triggered_by`、`prompt`、`branch`、`commit_hash`、`pr_url`、`error_message` | 文字列か null | |
| `verify_result` | 文字列か null | `ok`、`health_failed`、`still_crashing`、`not_attempted` |
| `exit_code`、`started_at`、`finished_at`、`created_at` | 整数か null | |
| `stdout_tail`、`stderr_tail` | 文字列か null | 末尾 4000 文字。調査の `stdout_tail` だけ 8000 文字 |

固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 修正の途中で本体が落ちた | 次の起動で `state` を `failed` にする。`error_message` は `interrupted: …` で始まる |

## 自動修正の二つに共通のこと

| 項目 | 内容 |
|---|---|
| 版 | 1。項目の追加は互換、単位の `name` と `result` の意味の変更は互換でない |
| 認証と認可 | 共通。加えて、対象のサービスの catalog に `auto_fix.enabled: true` が要る |
| `waitMs` | 1000 |
| `retainMs` | 3600000。その後は `auto-fix.run.list` で読む |
| `durable` | `true`。再起動で途切れた単位は `failed` (`interrupted`) で終える |
| 同時に進める数 | サービスごとに、修正が一つ、調査が一つ。修正と調査は同時に進みうる。超えたら `CHAIN_BUSY` |

要求は `id` (path、必須) だけで、本文は `{}`。操作者は `x-excubitor-actor`、無ければ `manual`。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `not_found` | 0 | エラータスクが無い | 一覧を読み直す |
| 400 | `no_service` | 0 | どのサービスのものか分からない | 直接調べる |
| 400 | `service_not_in_catalog` | 0 | サービスが catalog から外れた | catalog を直す |
| 400 | `auto_fix_disabled` | 0 | catalog で許していない | catalog で許す |
| 409 | `checkout_dirty` | 0 | 自動修正だけ。対象の checkout に、commit していない変更がある。何も変えない | 変更を commit か stash してから出す |
| 409 | `already_running` | 1 | 同じサービスで、同じ種類のものが動いている。チェーンでは `CHAIN_BUSY` | 終わるのを待つ |
| 500 | `auto_fix_failed`、`investigate_failed` | 0 | 作業フォルダが決まらない | `message` を読む |

根の失敗は `child-failed` とする。`data` は `pending` の間は入れない。`failed` でも `runId` だけは入れ、後から `auto-fix.run.list` で追えるようにする。
受付、読み直し、取消、期限は[チェーンの状態と操作](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作)に従う。

## error.task.auto-fix

| 項目 | 内容 |
|---|---|
| 目的 | エラーの原因を Claude Code に直させ、枝を出し、サービスを起動し直して確かめる |
| 口 | `POST /api/v1/error-tasks/:id/auto-fix`。チェーン (運び方は未確定) |
| 副作用 | あり。対象の checkout に枝を作って切り替え、commit、push、PR、サービスの再起動、エラータスクと実行の記録 |
| 使う相手 | 見つからない (画面に関数はあるが、どの頁からも呼んでいない) |
| `timeoutMs` | 10800000 (3 時間)。下の表の上限の合計。今のコードの上限は git と gh が 1 回 10 分、CLI が 10 分、確かめが 90 秒 |
| `cancel` | `none`。commit や push の途中で止めると、どこまで済んだかを確かめる手間が増えるため |

```text
auto-fix
├─ branch-prepare                        今の commit を控え、枝を切る
├─ repair          after branch-prepare  Claude Code が直す
├─ commit          after repair          出してはいけないファイルを調べ、commit する
├─ publish         after commit          push と PR
└─ verify          after publish         再起動し、死活を確かめる
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 上限 |
|---|---|---|---|---|---|---|
| `branch-prepare` | - | 必須 | `runId:Id, branch:文字列, head:文字列` | `checkout-dirty` (再試行可)、`git-failed` (再試行可) | 自分 (git 3 回) | 30 分 |
| `repair` | `branch-prepare` | 必須 | `exitCode:整数, summary:文字列` (出力の末尾) | `cli-unavailable` (再試行不可)、`cli-failed`、`cli-timeout` (再試行可)。`effect` は `partial` (枝と変更が残る) | 自分 (Claude Code の CLI) | 10 分 |
| `commit` | `repair` | 必須 | `commit:文字列, files:整数` | `unsafe-files` (再試行不可。人に回す)、`git-failed`。`effect` は `partial` | 自分 (git 最大 8 回) | 80 分 |
| `publish` | `commit` | 任意 | `prUrl:文字列か無し` | `push-failed`、`pr-failed` (再試行可)。`effect` は `unknown` | GitHub (git push、`gh`) | 20 分 |
| `verify` | `publish` | 必須 | `result:文字列` (`verify_result` と同じ語) | `restart-failed`、`health-failed`。`effect` は `partial` | 自分 (監督役へのローカル IPC と、対象の死活) | 40 分 |

- 深さは 2、単位の数は 6。並列の兄弟は無い。
- `verify` の 40 分は、再起動に含まれるビルドの上限 30 分と、確かめの 90 秒に、停止と起動の分を足した。停止と起動の上限は未確認。
- `publish` は任意なので、push に失敗しても手元の修正で確かめを続ける。結果は `trace` の失敗した行で分かる。
- 死活の口が catalog に無いサービスは確かめられない。今は `verify_result` を `not_attempted` とし、失敗に数える。目標でも同じにする。
- `repair` の `summary` は途中の説明で、確定した結果ではない。表示にだけ使う。

成功の `data`: `runId`、`branch`、`commit`、`prUrl` (あれば)。

自動修正の状態は、エラータスクの `auto_fix_state` に書く。Anatomia の停止を Concordia へ頼む仕組みも、同じ項目に別の語 (`concordia_` で始まる) を書く。

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| どれでも | 受け付ける | 実行の行を作る | `running` | `pending` | 同じ識別なら今の封筒 |
| `running` | `verify` が `ok` | エラータスクの `state` を `resolved` にする | `succeeded` | `succeeded` | 不要 |
| `running` | `commit` が `unsafe-files` | push しない | `awaiting_human` | `failed` | 人が枝を見て決める |
| `running` | ほかの失敗 | 枝と変更は残る | `failed` | `failed` | checkout の枝を確かめてから、新しい `chain` で出す |

| 入力・状況 | 期待結果 |
|---|---|
| catalog で許していない | 受け付けずに 400 `auto_fix_disabled` |
| CLI が無くて規定時間内に失敗する | `repair` は `failed` (`cli-unavailable`)、残りは `skipped`、根は `failed` |
| 直って、PR も出た | 1 秒で `pending`。単位が終わるたびに push が届き、最後に `data` |
| push に失敗したが、再起動後に死活が戻る | `publish` は `failed`、根は `succeeded`。`prUrl` は無い |
| CLI が 10 分で終わらない | `repair` は `failed` (`cli-timeout`)、後ろは `skipped`。checkout には枝が残る |
| 出してはいけないファイルを触った | `commit` は `failed` (`unsafe-files`)、push しない |

| 切り替え | 内容 |
|---|---|
| 今の口 | 全部終わるまで答えない。**修正に失敗しても 200 `{"ok":true,"runId","state":"failed"}`。** 途中は `auto-fix.run.list` でだけ分かる |
| 今の相手 | 見つからない |
| 変わること | 1 秒で `runId` が分かる。失敗は `chainState` で分かる。同じ要求の出し直しで二度は走らない。変更の残った checkout では始めない (`checkout-dirty`) |
| 並べて動かす間 | 相手がいないので、新しい口ができたら、使われていないことを確かめて消す |

## error.task.investigate

| 項目 | 内容 |
|---|---|
| 目的 | エラーの原因を Claude Code に調べさせる。直さない |
| 口 | `POST /api/v1/error-tasks/:id/investigate`。チェーン (運び方は未確定) |
| 副作用 | あり。実行の記録だけ。エラータスクの状態は変えない |
| 使う相手 | 見つからない (画面に関数はあるが、どの頁からも呼んでいない) |
| `timeoutMs` | 3000000 (50 分)。下の表の上限の合計 |
| `cancel` | `cooperative`。対象を変えないので、途中で止めてよい |

```text
investigate
├─ checkout-read                      前の状態を控える
├─ analysis       after checkout-read  Claude Code が調べる
└─ contract-check after analysis       対象を変えていないかを確かめる
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 上限 |
|---|---|---|---|---|---|---|
| `checkout-read` | - | 任意 | `head:文字列` | `git-failed` (再試行可)。副作用は無い | 自分 (git 2 回) | 20 分 |
| `analysis` | `checkout-read` | 必須 | `exitCode:整数, report:文字列` (末尾 8000 文字) | `cli-unavailable` (再試行不可)、`cli-failed`、`cli-timeout` (再試行可)。`effect` は `unknown` | 自分 (Claude Code の CLI) | 10 分 |
| `contract-check` | `analysis` | 任意 | `changed:真偽, movedHead:真偽` | `git-failed` (再試行可) | 自分 (git 2 回) | 20 分 |

- 深さは 2、単位の数は 4。並列の兄弟は無い。
- 対象を変えないことは、CLI への指示で頼んでいるだけで、権限では止めていない。変えていたら `changed` で知らせ、元には戻さない。
- `report` は案である。直す前に人が確かめる。

成功の `data`: `runId`、`report`、`changed`。

| 入力・状況 | 期待結果 |
|---|---|
| CLI が無くて規定時間内に失敗する | `analysis` は `failed` (`cli-unavailable`)、根は `failed` |
| 3 分で調べ終わる | 1 秒で `pending`。終わると push で `report` が届く |
| CLI が作業フォルダを書き換えた | 根は `succeeded`、`changed` は `true`。変更は残る |
| CLI が 0 以外で終わる | `analysis` は `failed` (`cli-failed`)、`contract-check` は `skipped` |

| 切り替え | 内容 |
|---|---|
| 今の口 | 調べ終わるまで答えない。失敗しても 200 で `state` が `failed` |
| 今の相手 | 見つからない |
| 変わること | 1 秒で `runId` が分かり、結果が応答で届く。止められる。失敗した時は変更の確かめを飛ばす (今は確かめる) |
| 並べて動かす間 | `error.task.auto-fix` と同じ |
