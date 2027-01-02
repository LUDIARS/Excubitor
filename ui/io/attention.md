# 気をつける物 (`attention`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

いま手を入れるべき物だけを集めた画面です。

開く所: `#attention`、メニューにある

必須パーツ:

- `dashboard-services`: 止まった、落ちた、誤りが出ているサービスを、急ぐ順に見ます。
- `error-list`: ログから見つけたエラーを読みます。
- `port-conflicts`: 起動できない訳になるポートの取り合いを見つけます。

## 読む

### `dashboard.read`

気をつけるサービスと、全体の数。段は `read`。使うパーツ: `dashboard-numbers`、`dashboard-services`

**Excubitor (C++) に、まだ口が無い。** 今は、画面 (frontend/src/pages/Dashboard.tsx) が 6 つの口の答えを足し合わせ、気をつける物か、確かめた結果が古いかを自分で決めている。画面に判断を持たせないために、1 つの答えにする。services は、気をつける物だけを、急ぐ順に返す 想定する口: `GET /api/v1/dashboard`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `services[].code` | 文字 | 必ず |
| `services[].cpu_pct` | 数 (空あり) | 必ず |
| `services[].memory_mib` | 整数 (空あり) | 必ず |
| `services[].metric_state` | `none` `idle` `ok` `errors` `failed` | 必ず |
| `services[].name` | 文字 | 必ず |
| `services[].open_errors` | 整数 | 必ず |
| `services[].port` | 整数 (空あり) | 必ず |
| `services[].project_code` | 文字 | 必ず |
| `services[].reasons` | 文字の並び | 必ず |
| `services[].state` | `running` `stopped` `stale` `unknown` `pending` `crashed` `exited` | 必ず |
| `summary.cpu_pct` | 数 (空あり) | 必ず |
| `summary.current_downtime_minutes` | 整数 | 必ず |
| `summary.down` | 整数 | 必ず |
| `summary.downtime_minutes` | 整数 | 必ず |
| `summary.memory_mib` | 整数 | 必ず |
| `summary.metric_error_services` | 整数 | 必ず |
| `summary.open_errors` | 整数 | 必ず |
| `summary.partial` | 整数 | 必ず |
| `summary.up` | 整数 | 必ず |

1 件も無い時: 「気をつけるサービスはありません。」

### `port.report`

ポートの割り当てと、使っているプロセス。段は `read`。使うパーツ: `port-conflicts`

今の口: `GET /api/v1/ports`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `declaredConflicts` | 並び | 必ず |
| `declaredConflicts[].codes` | 文字の並び | 必ず |
| `declaredConflicts[].port` | 整数 | 必ず |
| `services[].code` | 文字 | 必ず |
| `services[].conflict` | 真偽 | 必ず |
| `services[].name` | 文字 | 必ず |
| `services[].pids` | 整数の並び | 必ず |
| `services[].port` | 整数 | 必ず |
| `services[].processNames` | 文字の並び | 必ず |
| `services[].role` | 文字 | 必ず |

1 件も無い時: 「ポートの取り合いはありません。」

### `error.list`

ログから見つけたエラー。段は `read`。使うパーツ: `error-list`

今の口: `GET /api/v1/error-tasks`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `state` | `open` `ack` `resolved` `dismissed` `snoozed` | 任意 | `open` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `tasks[].id` | 文字 | 必ず |
| `tasks[].last_seen_at` | 時刻 (ミリ秒) | 必ず |
| `tasks[].occurrence_count` | 整数 | 必ず |
| `tasks[].service_code` | 文字 (空あり) | 必ず |
| `tasks[].service_name` | 文字 (空あり) | 必ず |
| `tasks[].severity` | 文字 | 必ず |
| `tasks[].summary` | 文字 | 必ず |

1 件も無い時: 「片付いていないエラーはありません。」

200 件まで

### `discovery.read`

まだ登録していないリポと、見つからないリポ。段は `read`。使うパーツ: `discovery-list`

今の口: `GET /api/v1/discovery`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `candidates[].name` | 文字 | 必ず |
| `candidates[].suggestedRuntime` | `docker-compose` `node` `unknown` | 必ず |
| `missing` | 並び | 必ず |
| `missing[].code` | 文字 | 必ず |

1 件も無い時: 「全部登録してあります。」

## 移る先

`#service-unit`
