---
title: ログの API
type: interface
service: excubitor
domain: logging
status: draft
---

# ログの API

サービスのログを、流し続ける、直近を読む、期間で探す、の三つの形で読む API を定める。
保存と圧縮の設計は [log-store](../plan/log-store.md) に置く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f に、枝 `native/api-1`〜`native/api-12` の直しを足したもの (2026-12-25、コードを読んだだけで、動かしていない)

| 出どころ | 使う API | 中身 |
|---|---|---|
| メモリの控え | `log.service.stream`、`log.all.stream`、`log.service.recent`、`log.all.recent` | 起動の後に届いた行だけ。サービスごとに 2000 行、全体で 20000 行 (catalog の `log_store`) |
| 日ごとのファイル | `log.llm.recent`、`log.history.query` | 当日と直近は JSONL、前日より前は Parquet |

- メモリの控えは本体の再起動で消える。後から確かめるときは `log.history.query` を使う。
- LogSafeMode で起動した本体はログを取り込まないので、控えの API は空を返し、流れにも行は来ない。
- `codes` は、カンマ区切りのサービスコード。前後の空白と重なりは捨てる。一つも無ければ全サービス。知らないコードはエラーにならず、行が無いだけになる。
- 直近を読む三つの `limit` は、範囲に丸めて切り上げる。数でなければ既定の値を使う。400 にはならない。
- 行の中身に秘密が入っていても伏せない。伏せるのは書く側の責任である。

## log.service.stream

| 項目 | 内容 |
|---|---|
| 目的 | 画面が、一つのサービスのログを届いた順に表示する |
| 口 | `GET /api/v1/services/:code/logs` |
| 答え方 | 購読 (SSE) |
| 認証と認可 | 共通。確かめるのは接続の時の一回だけ |
| 副作用 | なし |
| 使う相手 | `browser` (LogsDrawer) |

要求: `code` (path、必須)。
応答は `text/event-stream` で、`Cache-Control: no-cache`。相手が閉じるか、本体が終わるまで続く。

| `event` | `data` | いつ |
|---|---|---|
| `open` | `{"code": 文字列}` | 接続の直後に一回 |
| `log` | `{"code", "channel", "ts", "line"}`。`ts` は **ISO 8601 の文字列** | 行が届くたび |
| `ping` | `1` | 15 秒間、送るものが無かったとき |

- 接続する前の行は送らない。先に `log.service.recent` を読む。その間に届いた行は、欠けることも重なることもある。
- `id` は付かない。`Last-Event-ID` での続きからの再開はできない。
- 読み手が遅くて 10000 行たまったら、古い行から捨てる。捨てたことは知らせない。
- 行の `level` は付かない。`log.service.recent` にはある。
- 一つの購読が接続を一つ使い続け、共通の上限 256 に数える。

固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 無いサービス | 200。`open` と `ping` だけが届く |
| 本体の再起動 | 切れる。`EventSource` がつなぎ直し、切れている間の行は届かない |

## log.all.stream

| 項目 | 内容 |
|---|---|
| 目的 | 画面が、複数のサービスのログを一つの流れで表示する |
| 口 | `GET /api/v1/logs?codes=` |
| 答え方 | 購読 (SSE) |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `browser` (Logs) |

要求: `codes` (query、任意)。
`open` の `data` は `{"codes": 文字列の配列}` で、絞らなければ `{"codes": "all"}`。残りは `log.service.stream` と同じ。
固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| `codes=concordia, revisor,concordia` | `open` は `["concordia","revisor"]`。その二つの行だけが届く |

## log.service.recent

| 項目 | 内容 |
|---|---|
| 目的 | 一つのサービスの、メモリにある直近の行を読む |
| 口 | `GET /api/v1/services/:code/logs/recent?limit=` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `browser` (Monitor)、`mcp` (`excubitor_recent_logs` で `code` を渡した時) |

要求: `code` (path、必須)、`limit` (query、任意、1〜5000、既定 200)。
成功の `data`: `logs` の配列。**新しい順**。要素は `id` (本体の起動ごとに 1 から振る整数)、`code`、`channel`、`ts` (**ミリ秒の数**)、`level` (推定した文字列か null)、`line`。
固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| `limit=5000` | 控えにある分だけ。既定ではサービスごとに 2000 行 |
| 無いサービス | 200。`logs` は空 |

## log.all.recent

| 項目 | 内容 |
|---|---|
| 目的 | 複数のサービスの、メモリにある直近の行をまとめて読む |
| 口 | `GET /api/v1/logs/recent?codes=&limit=` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `browser` (Logs)、`mcp` (`excubitor_recent_logs`) |

要求: `codes` (任意)、`limit` (任意、1〜5000、既定 300)。
成功の `data`: `log.service.recent` と同じ形。全体の控え 20000 行の中から選ぶので、行の多いサービスがあると、静かなサービスの行は先に無くなる。
固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 静かなサービスだけを `codes` に指定した | 空がありうる。`log.service.recent` なら残っている |

## log.llm.recent

| 項目 | 内容 |
|---|---|
| 目的 | LLM の使用の記録 (`llm` channel) を、サービスをまたいで読む |
| 口 | `GET /api/v1/logs/llm?codes=&limit=` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `browser` (Logs の Vg)、`mcp` (`excubitor_llm_logs`) |

要求: `codes` (任意)、`limit` (任意、1〜5000、既定 500)。
成功の `data`: `logs` の配列。新しい順。要素は Vestigium の記録の形で、`ts` (ミリ秒)、`level`、`service`、`channel` (`llm`)、`msg`、あれば `pid` (数) と `ctx` (object か配列)。`code` と `line` は無い。

- 読むのは JSONL だけで、一つのファイルの末尾 256 KiB まで。前の日の Parquet になった分は出ない。
- 同じ条件の結果を 5 秒 (`EXCUBITOR_RECENT_LOG_CACHE_MS`) 使い回す。控えが無ければ、要求の中でファイルを読む。その間、ほかの条件の要求も待つ。
- 圧縮が止まって JSONL が何日分もたまると、読む量が増える。規定時間を超えるようになったら、チェーンへ変える。

固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| `llm` の記録が一つも無い | 200。`logs` は空 |

## log.history.query

| 項目 | 内容 |
|---|---|
| 目的 | 期間、重さ、文字列で、保存したログを探す |
| 口 | `GET /api/v1/logs/query`。チェーン (運び方は未確定) |
| 版 | 1。項目の追加は互換 |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `mcp` (`excubitor_query_logs`。待ちは 5 分) |
| `waitMs` | 1000 |
| `timeoutMs` | 300000。今の呼び出し元 `mcp` の待ち 5 分に合わせた |
| `retainMs` | 600000。結果が大きく、作り直せるので、既定の 1 時間より短くする |
| `durable` | `false`。副作用が無い |
| `cancel` | `cooperative` |
| 同時に進める数 | 2。超えたら今は 429 `too_many_log_queries`、目標は `CHAIN_BUSY` |

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `from`、`to` | 文字列 | 必須 | 数字だけならミリ秒、ほかは ISO 8601。日付だけなら UTC の 0 時、時差の無い時刻はこの PC の時刻。`from` ≤ `to`。期間の長さに上限は無い |
| `codes` | 文字列 | 任意 | 共通の書き方 |
| `level` | 文字列 | 任意 | `trace`、`debug`、`info`、`warn`、`error`、`fatal` のどれかと一致 |
| `contains` | 文字列 | 任意 | 1000 文字まで。英字の大小を区別しない部分一致 |
| `limit` | 整数 | 任意 | 1〜5000、既定 300。範囲の外は丸めず 400 |

```text
log-query
├─ jsonl-scan        当日と直近のファイルを読む    ┐ 並列
└─ parquet-scan      圧縮したファイルを DuckDB で読む ┘
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `jsonl-scan` | - | 必須 | `files:整数, matched:整数` | `log-read-failed` (再試行可) | 自分 | ふだんは未計測、上限 300 秒 |
| `parquet-scan` | - | 必須 | `files:整数, matched:整数`。ファイルが無ければ 0 で成功 | `duckdb-unavailable` (再試行不可)、`log-read-failed` (再試行可) | 自分 | 同上 |

- 深さは 2、単位の数は 3。対象が決まるのは受付の時なので、サービスやファイルごとの単位は作らない。
- 片方が失敗しても、もう片方は最後まで進める。根は失敗とし、`data` は入れない。欠けた結果を全部だと思わせないためである。
- 途中の結果は件数だけで、行は入れない。

成功の `data`: `logs` の配列。新しい順。要素は `code`、`ts` (ミリ秒)、`level` (文字列か null)、`channel` (文字列か null)、`line`。
`limit` に達したかどうかは、件数が `limit` と同じかどうかで見る。結果が一つのフレームに収まらない時の分け方は、運び方と一緒に決める。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_query` | 0 | 項目の表に合わない。`issues` に配列で理由 | 要求を直す |
| 400 | `invalid_time_range` | 0 | 時刻を読めない、`from` が `to` より後 | 期間を直す |
| 429 | `too_many_log_queries` | 1 | 二つがもう動いている | 終わるのを待つ |
| 500 | `log_query_failed` | 1 | ファイルか DuckDB の失敗。理由は応答に無く、本体の記録にある | 記録を見る |

固有の状態は無い。受付、読み直し、取消、期限は[チェーンの状態と操作](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作)に従う。

| 入力・状況 | 期待結果 |
|---|---|
| 当日の 1 サービスだけを探す | 規定時間内なら `succeeded` の応答一つ |
| 90 日分の全サービスを探す | 1 秒で `pending`。両方の単位が終わると push で `data` が届く |
| DuckDB の library が無く、期間に Parquet がある | `parquet-scan` は `failed` (`duckdb-unavailable`)、根は `failed` (`child-failed`) |
| 三つ目の要求 | 受け付けない (今は 429) |

| 切り替え | 内容 |
|---|---|
| 今の口 | 読み終わるまで答えない。期限も取消も無い |
| 今の相手 | `mcp` |
| 変わること | 1 秒で受付が分かる。呼び出し元が去った検索を止められる |
| 並べて動かす間 | MCP の道具を新しい口に替えるまで今の口を残す |
