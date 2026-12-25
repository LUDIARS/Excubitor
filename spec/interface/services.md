---
title: サービスの状態の API
type: interface
service: excubitor
domain: scanner
status: draft
---

# サービスの状態の API

catalog にあるサービスの状態、死活の履歴、関数の計測、port、プロセスを読む API を定める。
port の出どころの意味は [service-port-provenance](../feature/service-port-provenance.md)、監視の内容は [safe-operation-monitoring](../feature/safe-operation-monitoring.md) に置く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f に、枝 `native/api-1`〜`native/api-12` の直しを足したもの (2026-12-25、コードを読んだだけで、動かしていない)

値は、どれも監視が裏で集めた控えと DB から返す。要求が来ても、死活の確認やプロセスの走査は始めない。
周期は catalog の設定で決まり、既定は、死活の確認が 60 秒、プロセス一覧が 60 秒、git と版の読み取りが 300 秒である。

### 相手が当てにしている項目

次の項目は、意味や型を変えるときに、先に相手を直す。

| 項目 | API | 相手 | 使い方 |
|---|---|---|---|
| `services[]` の `code`、`name`、`state` | `service.list.read` | `concordia` | `code` が文字列でない行が一つでもあると、一覧の全体を失敗にする |
| `port` | `service.list.read`、`service.detail.read` | `concordia` | 整数で 1〜65535 なら接続先に使う |
| `catalog_snapshot.port` | 同上 | `concordia` | `port` が使えないときの代わり |
| `catalog_snapshot.cwd` | 同上 | `concordia` | サービスの作業フォルダ |
| `catalog_snapshot.provides.GENIUS_URL` | `service.detail.read` | `concordia` | Genius の接続先 |
| 404 | `service.detail.read` | `concordia`、`remote-mcp` | 「サービスが無い」と読む。ほかの失敗と分ける |
| `series` の最後の `ok` | `service.liveness.read` | `concordia` | 数の `1` なら生存、空なら「分からない」 |
| `health_ok`、`catalog_snapshot.tier`、`catalog_snapshot.disabled`、`health_detail`、`git_branch`、`git_hash`、`package_version`、`updated_at` | `service.list.read`、`service.detail.read` | `remote-mcp` | 外へ見せる形へ写す |
| `sampled_at`、`processes[]` の `pid`、`ppid`、`rss`、`name` | `process.snapshot.read` | `concordia` (TS 版) | メモリの集計とエージェントのプロセス探し |

## service.list.read

| 項目 | 内容 |
|---|---|
| 目的 | 画面、MCP、ほかのサービスが、有効なサービスの今の状態を一度に読む |
| 口 | `GET /api/v1/services` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `mcp` (`excubitor_list_services`)、`remote-mcp` (`ex_list_services`)、`concordia` |

要求: 無し。
成功の `data`: `services` の配列。catalog から外れたサービスは含まず、`code` の順に並ぶ。行の項目:

| 項目 | 型 | 内容 |
|---|---|---|
| `id`、`code`、`name` | 文字列 | |
| `catalog_snapshot` | object | catalog の定義そのもの。`env`、`cwd`、`provides` なども入る |
| `state` | 文字列 | コードに出る値は `running`、`stopped`、`crashed`、`pending`、`unknown` |
| `port`、`observed_port` | 整数か null | 宣言した port と、前に観測した port |
| `port_source` | 文字列 | `catalog`、`observation`、`none`、`invalid_catalog` |
| `port_mismatch` | 真偽 | 宣言と観測が両方正しい値で、違うとき `true` |
| `port_owner`、`port_holder_pids`、`port_owner_reason` | 文字列、整数の配列、文字列か null | 持ち主は `managed`、`unmanaged`、`free`、`unknown` |
| `health_ok`、`health_reason`、`health_detail`、`health_checked_at` | 真偽か null、文字列か null ×2、ミリ秒か null | 最後に記録した死活 |
| `health_trusted` | 真偽 | port の持ち主と死活が矛盾していないか |
| `docker_id`、`last_seen_at`、`updated_at` | 文字列か null、ミリ秒か null | |
| `git_branch`、`git_hash`、`git_dirty` | 文字列か null ×2、**0 か 1** か null | `git_dirty` は真偽でなく整数 |
| `package_version`、`disk_version`、`reported_version`、`version_reconcile` | 文字列か null ×3、文字列 | 照合は `match`、`mismatch`、`unknown` |
| `host` | `{hostname, name}` か null | |
| `downtime_24h` | object か null | 直近 24 時間。`service.liveness.read` の `downtime` と同じ形 |
| `ops` | object | `always_on`、`importance`、`down_since`、`last_exit {code, recorded_at}`、`restart {policy, max_restart}`、`state_reason`、`last_log {at, level, line}` |

固有のエラーは無い。catalog の控えが JSON として読めない行が一つでもあれば、共通の 500 になる。
読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| まだ一度も確かめていないサービス | `state` は `unknown`、`health_ok` は null、`ops.state_reason` に理由 |
| 宣言と違う port を前に観測した | `port` は宣言の値、`port_mismatch` は `true` |

## service.detail.read

| 項目 | 内容 |
|---|---|
| 目的 | 一つのサービスの状態と接続先を読む |
| 口 | `GET /api/v1/services/:code` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `mcp` (`excubitor_service_detail`)、`remote-mcp`、`concordia` |

要求: `code` (path、必須、文字列)。
成功の `data`: `service.list.read` の行と同じ項目に、`instance_id` (文字列か null) と `is_active` (真偽) を足したもの。包みは無い。
catalog から外れて無効になったサービスも、行が残っていれば `is_active: false` で返す (一覧には出ない)。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `not_found` | 0 | その `code` の行が無い | 一覧で確かめる |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| あるサービス | 200。`code` が要求と同じ |
| 無いサービス | 404 `not_found` |

## service.liveness.read

| 項目 | 内容 |
|---|---|
| 目的 | 一つのサービスの、決めた時間の死活の履歴と停止時間を読む |
| 口 | `GET /api/v1/services/:code/liveness?window_min=` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `browser` (Monitor)、`concordia` |

要求: `code` (path、必須)、`window_min` (query、任意、数)。1〜1440 に丸める。省くか数でなければ 120。
成功の `data`:

| 項目 | 型 | 内容 |
|---|---|---|
| `code`、`window_min` | 文字列、数 | 丸めた後の値 |
| `series` | `{t:ミリ秒, ok:0 か 1}` の配列 | 古い順。窓の新しい方から 2000 件 |
| `uptime_ratio` | 数か null | 停止時間から出した割合。出せなければ `sample_uptime_ratio` と同じ |
| `sample_uptime_ratio` | 数か null | 記録の数で出した割合 |
| `downtime` | object か null | `window_ms`、`downtime_ms`、`uptime_ratio`、`incidents`、`current_down_since`、`current_down_ms`、`last_probe_at`、`last_ok_at`、`last_down_at` |

- **確認のたびに記録するのではない。** 記録するのは、最初の一回、`ok` が変わったとき、前の記録から 300 秒 (`liveness_heartbeat_sec` の既定) が過ぎた後の確認だけである
  (docker のサービスは、300 秒ごとの読み取りと操作の直後にも記録する)。変化の無いサービスの記録は 300〜360 秒おきになる。`window_min` が 6 以下なら、動いていても `series` は空になりうる。
- 起動や停止の直後に、次の確認 (既定 60 秒) を待たずに読むと、最後の `ok` は操作の前の値である。
- 今の状態だけが要るなら、`service.detail.read` の `health_ok` と `health_checked_at` を使う。

固有のエラーは無い。知らない `code` は 200 で、`series` は空、`downtime` は null になる。
読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| `window_min=abc` | 120 分として答える |
| 無いサービス | 200。`series` は空 |

## service.function-metrics.read

| 項目 | 内容 |
|---|---|
| 目的 | 画面が、対象のサービスが自分で集めた関数の呼び出し回数と時間を見る |
| 口 | `GET /api/v1/services/:code/function-metrics`。チェーン (運び方は未確定) |
| 版 | 1。項目の追加は互換 |
| 認証と認可 | 共通。対象のサービスへは資格を付けない |
| 副作用 | なし |
| 使う相手 | `browser` (Function Metrics、Dashboard) |
| `waitMs` | 1000 |
| `timeoutMs` | 11000。対象への要求の上限 10 秒 (`EXCUBITOR_FUNCTION_METRICS_TIMEOUT_MS` の既定) に、読み取りの 1 秒を足した |
| `retainMs` | 3600000 |
| `durable` | `false`。副作用が無い |
| `cancel` | `cooperative` |
| 同時に進める数 | 目標はサービスごとに 1、超えたら `CHAIN_BUSY` |

要求: どれも query の文字列で任意。`limit`、`kind`、`domain`、`sort`、`service`。値は確かめず、そのまま対象へ渡す。`code` は path で必須。

```text
function-metrics
└─ metrics-fetch                対象のサービスへ 1 回聞く
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `metrics-fetch`。`key` は `code` | - | 必須 | なし (根の `data` に入れる) | `target-unreachable`、`target-failed` (どちらも再試行可)。副作用は残らない | 対象の `GET /v1/instrumentation/functions` | 上限 10 秒 |

- 深さは 2、単位の数は 2。並列の兄弟は無い。途中の結果は無い。
- 対象の port は、`backend_port`、`ports` の `backend`・`api`・`service`、`port`、`frontend_port`、`ports` の最初、の順に選ぶ。

成功の `data`: `code`、`source_url` (loopback の URL)、`snapshot` (対象の本文。JSON でなければ先頭 4000 文字の文字列)。`pending` の間は入れない。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `service_not_found` | 0 | catalog に無い | 一覧で確かめる |
| 400 | `function_metrics_unavailable` | 0 | port の宣言が無い | catalog を直す |
| 502 | `function_metrics_request_failed` | 1 | 対象に届かない、10 秒を超えた (目標では `target-unreachable`) | 対象の状態を見る |
| 502 | `function_metrics_upstream_failed` | 1 | 対象が 2xx 以外 (目標では `target-failed`) | `status`、`message`、`upstream` を見る |

固有の状態は無い。受付、読み直し、取消、期限は[チェーンの状態と操作](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作)に従う。

| 入力・状況 | 期待結果 |
|---|---|
| 対象が 0.2 秒で答える | `succeeded` の応答一つ |
| 対象が 3 秒かかる | 1 秒で `pending`。3 秒で push が終端になる |
| 対象が止まっている | `metrics-fetch` は `failed` (`target-unreachable`)、根は `failed` (`child-failed`) |

| 切り替え | 内容 |
|---|---|
| 今の口 | 対象の答えを待ってから答える。最長 10 秒 |
| 今の相手 | `browser` |
| 変わること | 1 秒で応答が返る。502 の代わりに、単位の失敗として届く |
| 並べて動かす間 | 画面を替えるまで今の口を残す |

## port.report.read

| 項目 | 内容 |
|---|---|
| 目的 | 宣言した port の重なりと、実際に待ち受けているプロセスを見る |
| 口 | `GET /api/v1/ports` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `browser` (Monitor、Dashboard)、`mcp` (`excubitor_ports`) |

要求: 無し。
成功の `data`:

| 項目 | 型 |
|---|---|
| `listeners` | `{port, pids:整数[], processNames:文字列[], bindings:{address, pid, processName?}[]}` の配列 |
| `declaredConflicts` | `{port, codes:文字列[]}` の配列。`codes` の要素は `<code>:<role>` |
| `services` | `{code, name, role, port, state, listening, pids, processNames, conflict}` の配列 |
| `hasConflict` | 真偽 |

OS の読み取りは裏で行い、控えの古さの目安は 5 秒 (`EXCUBITOR_PORT_REPORT_CACHE_MS`) である。読んだ時刻は応答に無い。
固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 起動の直後で、まだ読んでいない | 200。`listeners` は空。空であることから「使われていない」と判断しない |

## process.snapshot.read

| 項目 | 内容 |
|---|---|
| 目的 | 同じ PC のサービスが、全プロセスの走査を自分で起こさずに一覧を使う |
| 口 | `GET /api/v1/processes/snapshot` |
| 認証と認可 | 共通。`command_line` を伏せずに返すので、`Host` が同じ PC のものだけに答える |
| 副作用 | なし |
| 使う相手 | `concordia` (TS 版。待ちは 5 秒)。Concordia の C++ 版からの呼び出しは見つからない |

要求: 無し。
成功の `data`: `sampled_at` (ミリ秒) と `processes` の配列。要素は `pid`、`ppid`、`rss` (バイト)、`cpu_ms` (数か null)、`name` (無ければ空文字)、`started_at` (ミリ秒か null)、`command_line` (無ければ空文字)。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 403 | `local_only` | 0 | 公開の host への要求か、よその `Origin` | 同じ PC から読む |
| 503 | `process_snapshot_unavailable` | 1 | 一覧がまだ無い、または 150 秒より古い | 60 秒ほど待って読み直す |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 60 秒前の一覧がある | 200。`sampled_at` で古さが分かる |
| 走査が 150 秒止まっている | 503 |
