---
title: 更新の状況の API
type: interface
service: excubitor
domain: update
status: draft
---

# 更新の状況の API

サービスの checkout が origin からどれだけ遅れているか、最近の commit と枝、反映がどこまで進んだかを読む API を定める。
更新を実行する API と毎日の自動更新は[一覧](README.md)から引く。git の起動を絞る理由は [main-thread-stall-budget](../feature/main-thread-stall-budget.md#SPEC-EX-UPDATE-SPAWN-BUDGET) に置く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f に、枝 `native/api-1`〜`native/api-12` の直しを足したもの (2026-12-25、コードを読んだだけで、動かしていない)

### 一つの checkout の状況

`update.status.list`、`update.status.refresh`、`service.update-status.read` は、同じ形の行を使う。

| 項目 | 型 | 内容 |
|---|---|---|
| `code` | 文字列 | サービス |
| `repoDir`、`branch` | 文字列か null | checkout の場所と今の枝 |
| `behind`、`ahead` | 整数 | `origin/<枝>` との差。比べられなければ 0 |
| `dirty` | 真偽 | commit していない変更があるか |
| `available` | 真偽 | `behind` が 0 より大きい |
| `fetched` | 真偽 | この行のために origin から取れたか |
| `note` | 文字列か null | 確かめられなかった理由。`no_repo`、`dir_missing`、`not_git`、`no_branch`、`no_upstream`、`fetch_failed`、`git_failed` (git が失敗したか、時間内に答えない)、`refreshing` (まだ一度も確かめていない) |

`note` が null でない行の `behind` は 0 でも「最新」を意味しない。先に `note` を見る。

## update.status.list

| 項目 | 内容 |
|---|---|
| 目的 | 全サービスの状況を、手元の控えから読む |
| 口 | `GET /api/v1/updates` (`fetch` を付けない) |
| 認証と認可 | 共通 |
| 副作用 | なし。控えが 5 分 (`EXCUBITOR_UPDATE_CACHE_MS`) より古ければ、origin から取らない確認を裏で始める |
| 使う相手 | `mcp` (`excubitor_check_updates` で `fetch` を付けない時) |

要求: 無し。
成功の `data`: `updates` (上の行の配列。catalog の全サービス)、`fetched` (控えが origin から取ったものか)、`refreshing` (裏で確かめている最中か)。控えの時刻は応答に無い。
固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 起動の直後で、最初の確認が終わっていない | 200。全行の `note` が `refreshing`、`refreshing` は `true` |
| 控えが 10 分前 | 前の控えを返す。`refreshing` は `true` |

## git を待つチェーンに共通のこと

`update.status.refresh`、`service.update-status.read`、`service.commits.read`、`service.branches.read` に共通する。

| 項目 | 内容 |
|---|---|
| 版 | 1。項目の追加は互換 |
| 認証と認可 | 共通 |
| `waitMs` | 1000 |
| `retainMs` | 3600000 |
| `cancel` | `cooperative`。checkout の中のファイルと枝を変えないので、いつ止めてもよい |
| 実行する所 | 自分 (git の子プロセス)。`origin-fetch` だけは origin とも通信する |

- git は 1 回 5 秒、`fetch` だけ 30 秒で打ち切る。Windows で git の lock が残っていて回復が入ると、これより延びる (最大 35 秒)。延びた分は、下の `timeoutMs` に入れていない。
- 目標の深さは 2 で、並列の兄弟の一つが失敗しても、残りは最後まで進める。
- 今のコードは、git が失敗しても、時間切れと区別せずに空の値で 200 を返す。目標では、単位の `failed` (`git-failed`、`git-timeout`。どちらも再試行可) にする。
- 一つのサービスを読む三つは、catalog に無い `code` を、受け付けずに 404 `not_found` (再試行不可。一覧で確かめる) で拒否する。
- 受付、読み直し、取消、期限は[チェーンの状態と操作](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作)に従う。固有の状態は無い。

## update.status.refresh

| 項目 | 内容 |
|---|---|
| 目的 | origin から取り直して、全サービスの遅れを確かめる |
| 口 | `GET /api/v1/updates?fetch=1`。チェーン (運び方は未確定) |
| 副作用 | あり。各 checkout の `refs/remotes/origin/<枝>` を進める。枝とファイルは変えない |
| 使う相手 | `browser` (Monitor)、`mcp` (`excubitor_check_updates`) |
| `timeoutMs` | 1800000 (30 分)。一つの checkout の上限 45 秒 × 80 か所 ÷ 並べる 2 件。80 か所は目標の値で、超えたら受け付けない |
| `durable` | `true`。途切れたら `failed` (`interrupted`) で終え、出し直す |
| 同時に進める数 | 全体で 1。動いている間の要求は、新しく始めずに `CHAIN_BUSY` |

要求: `fetch` は `1` だけが有効。ほかの値は `update.status.list` と同じ。

```text
update-refresh
└─ checkout-batch × 束の数 (上限 16、2 つずつ並列)   5 か所ずつ確かめる
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 上限 |
|---|---|---|---|---|---|
| `checkout-batch`。`key` は `b1`、`b2`… | - | 任意 | `updates:行[], failed:整数` (取れなかった数) | `git-failed`、`git-timeout` (再試行可)。`effect` は `partial` | 225 秒 (45 秒 × 5) |

- 単位の数は最大 17。同じフォルダを使う複数のサービスは一回だけ確かめ、行はサービスごとに返す。
- 一か所の失敗では束を失敗にせず、その行の `note` に理由を書く。
- 届いた束の行は確定なので、出た順に画面へ入れてよい。

成功の `data`: `updates`、`fetched` (`true`)、`checkedAt` (ミリ秒)。`pending` の間は入れない。
固有のエラーは無い。

| 入力・状況 | 期待結果 |
|---|---|
| サービスが一つで、すぐ取れる | `succeeded` の応答一つ |
| 40 か所を確かめる | 1 秒で `pending`。束が終わるたびに push、最後に `data` |
| origin に届かない checkout が一つ | 根は `succeeded`。その行だけ `fetch_failed` |
| ある束が本体の異常で終わる | その束だけ `failed`、根は `succeeded`。`data.updates` にその束の行は無い |

| 切り替え | 内容 |
|---|---|
| 今の口 | **待たずに今の控えを返し、裏で取り直しを始める。** 終わったことは、もう一度読んで `fetched` と `refreshing` で知る。origin へ行かない確認が動いている間に頼むと、それが終わってから続けて取りに行く |
| 今の相手 | `browser` は `refreshing` が `false` になるまで読み直す (3 分まで)。`mcp` は一回目の応答を結果として扱う |
| 変わること | 取り直した結果が、同じ要求の続きとして届く |
| 並べて動かす間 | 画面と MCP を替えるまで今の口を残す |

## service.update-status.read

| 項目 | 内容 |
|---|---|
| 目的 | 一つのサービスの遅れを、origin から取り直して確かめる |
| 口 | `GET /api/v1/services/:code/update`。チェーン (運び方は未確定) |
| 副作用 | あり。`refs/remotes/origin/<枝>` を進める |
| 使う相手 | 見つからない |
| `timeoutMs` | 46000。単位の上限の合計 45 秒に、まとめの 1 秒を足した |
| `durable` | `true` |
| 同時に進める数 | 目標は checkout ごとに 1、超えたら `CHAIN_BUSY` |

要求: `code` (path、必須)。

```text
update-status
├─ origin-fetch                       今の枝を調べ、origin から取る
└─ branch-compare  after origin-fetch  差と変更の有無を調べる
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 上限 |
|---|---|---|---|---|---|
| `origin-fetch` | - | 任意 | `branch:文字列, fetched:真偽` | `fetch-failed` (再試行可)。`effect` は `unknown` | 35 秒 |
| `branch-compare` | `origin-fetch` | 必須 | `behind:整数, ahead:整数, dirty:真偽` | `git-failed`、`git-timeout` | 10 秒 |

- 単位の数は 3。取れなくても、手元にある `origin/<枝>` と比べる。その時は `note` が `fetch_failed` になる。

成功の `data`: 上の行と同じ。`pending` の間は入れない。

| 入力・状況 | 期待結果 |
|---|---|
| 1 秒以内に取れる | `succeeded` の応答一つ |
| 取るのに 4 秒かかる | 1 秒で `pending`。4 秒の後に push が終端になる |
| origin に届かない | `origin-fetch` は `failed`、根は `succeeded`。`note` は `fetch_failed` |
| git のフォルダでない | 根は `succeeded`。`note` は `not_git` |

| 切り替え | 内容 |
|---|---|
| 今の口 | 終わるまで答えない。最長 45 秒 |
| 今の相手 | 見つからない |
| 変わること | 1 秒で応答が返る |
| 並べて動かす間 | 相手がいないので、新しい口ができたら、使われていないことを確かめて消す |

## service.commits.read

| 項目 | 内容 |
|---|---|
| 目的 | 画面が、サービスの最近の commit を表示する |
| 口 | `GET /api/v1/services/:code/commits?limit=`。チェーン (運び方は未確定) |
| 副作用 | なし |
| 使う相手 | `browser` (Monitor) |
| `timeoutMs` | 6000。git 1 回の 5 秒に、読み取りの 1 秒を足した |
| `durable` | `false` |
| 同時に進める数 | サービス全体の上限に従う |

要求: `code` (path、必須)、`limit` (query、任意)。1〜50 に丸める。省くか数でなければ 5。

```text
service-commits
└─ git-log          git log を 1 回読む
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 上限 |
|---|---|---|---|---|---|
| `git-log` | - | 必須 | なし (根の `data` に入れる) | `git-failed`、`git-timeout` | 5 秒 |

成功の `data`: `code`、`commits` の配列。要素は `hash` (短い形)、`subject`、`author`、`date` (ISO 8601)、`relative` (git の言葉)。どれも文字列。
読めなかったときだけ `note` が付き、`commits` は空になる。語は上の表と同じ。

| 入力・状況 | 期待結果 |
|---|---|
| ふつうの checkout | 規定時間内に `succeeded` の応答一つ |
| ディスクが遅く、2 秒かかる | 1 秒で `pending`、2 秒で push |
| git が 5 秒で終わらない | `git-log` は `failed` (`git-timeout`)、根は `failed`。今の口では 200 で `commits` が空、`note` は `git_failed` |
| 作業フォルダが無い | `succeeded` で `commits` は空、`note` は `dir_missing` |

| 切り替え | 内容 |
|---|---|
| 今の口 | git を待って 200 |
| 今の相手 | `browser` |
| 変わること | 読めなかったことが、`note` でなく単位の失敗で分かる |
| 並べて動かす間 | 画面を替えるまで今の口を残す |

## service.branches.read

| 項目 | 内容 |
|---|---|
| 目的 | サービスの今の枝と、手元と origin の枝の一覧を読む。origin からは取らない |
| 口 | `GET /api/v1/services/:code/branches`。チェーン (運び方は未確定) |
| 副作用 | なし |
| 使う相手 | `mcp` (`excubitor_branch_status`) |
| `timeoutMs` | 26000。git 5 回の 25 秒に、まとめの 1 秒を足した |
| `durable` | `false` |
| 同時に進める数 | サービス全体の上限に従う |

要求: `code` (path、必須)。

```text
service-branches
├─ branch-compare    今の枝、差、変更の有無   ┐ 並列
└─ branch-list       手元と origin の枝       ┘
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 上限 |
|---|---|---|---|---|---|
| `branch-compare` | - | 必須 | `current:文字列か無し, behind:整数, ahead:整数, dirty:真偽` | `git-failed`、`git-timeout` | 15 秒 |
| `branch-list` | - | 必須 | `count:整数` | `git-failed`、`git-timeout` | 10 秒 |

成功の `data`: `code`、`repoDir`、`current` (文字列か null)、`dirty`、`ahead`、`behind`、`branches` (`{name, current, remote}` の配列)、`note`。`note` の語は上の表と同じ。

| 入力・状況 | 期待結果 |
|---|---|
| ふつうの checkout | 規定時間内に `succeeded` の応答一つ |
| 1 秒を超える | `pending`。終わった方の結果が入っていて、残りは push で届く |
| `branch-list` だけが時間切れ | `branch-compare` の結果は残り、根は `failed`。今の口では 200 で `branches` が空、`note` は `git_failed` |
| 作業フォルダが無い | `succeeded`。`note` は `dir_missing`、`branches` は空 |

| 切り替え | 内容 |
|---|---|
| 今の口 | git を順に待って 200 |
| 今の相手 | `mcp` |
| 変わること | 読めなかったことが分かる |
| 並べて動かす間 | MCP の道具を替えるまで今の口を残す |

## deploy.status.read

| 項目 | 内容 |
|---|---|
| 目的 | サービスごとに、main の反映がどこまで進んだかを一目で読む |
| 口 | `GET /api/v1/deploy-status` |
| 認証と認可 | 共通 |
| 副作用 | なし。`update.status.list` と違い、裏の確認も始めない |
| 使う相手 | 見つからない ([Duet の要件 9](../plan/duet-ops-requirements.md) のために作られた) |

要求: 無し。
成功の `data`: `updates_checked_at` (更新の控えの時刻。ミリ秒か null)、`updates_fetched` (真偽)、`services` の配列。要素:

| 項目 | 型 | 内容 |
|---|---|---|
| `code`、`stage`、`reason`、`state` | 文字列 | `reason` は日本語の説明 |
| `branch`、`behind` | 文字列か null、整数か null | 確かめられていなければ null |
| `git_hash`、`disk_version`、`reported_version` | 文字列か null | |
| `last_update` | `{at, ok, failed_step}` か null | 最後に更新を実行した記録 |
| `last_start_at`、`health_checked_at` | ミリ秒か null | |
| `health_ok` | 真偽か null | |

`stage` は、上から順に当てはめて決める。

| `stage` | 条件 |
|---|---|
| `update_failed` | 前回の更新が失敗した |
| `behind` | origin より遅れている |
| `stopped` | `state` が `stopped` か `crashed` |
| `restart_pending` | 手元の版と、動いている版が違う |
| `unhealthy` | 最後の死活が失敗 |
| `unknown` | origin との差か、動いているかが分からない |
| `done` | 差が無く、死活も良い |

`behind` は控えの値なので、`updates_checked_at` が null か古い時、または `updates_fetched` が `false` の時は、origin の今の状態を示さない。
固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 起動の直後で、更新をまだ確かめていない | `updates_checked_at` は null、`behind` は null。動いているサービスの `stage` は `unknown` |
| 更新の途中のビルドで失敗した | `update_failed`。`last_update.failed_step` に段の名前 |
