# 関数ごとの計測 (`function-metrics`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#function-metrics`

受け取る値 (`#function-metrics?名前=値`): `code` (初めは concordia)

必須パーツ:

- `function-metrics`: 遅い関数と、失敗の多い関数を見つけます。
- `metrics-pick`: 見るサービスを選びます。

## 読む

### `service.list`

この PC のサービスの一覧。段は `read`。使うパーツ: `metrics-pick`

今の口: `GET /api/v1/services`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `services` | 並び | 必ず |
| `services[].code` | 文字 | 必ず |
| `services[].name` | 文字 | 必ず |

### `service.function-metrics`

サービスの関数ごとの計測。段は `read`。使うパーツ: `function-metrics`

今の口: `GET /api/v1/services/:code/function-metrics`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、128 文字まで | 必須 | `{$props.code}` |
| `limit` | 整数 | 任意 | `30` |
| `kind` | 文字、40 文字まで | 任意 | `{$state.kind}` |
| `sort` | `totalMs` `calls` `avgMs` `maxMs` `lastAt` | 任意 | `{$state.sort}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `snapshot.generatedAt` | 時刻 (ミリ秒) | 必ず |
| `snapshot.rows[].avgMs` | 数 | 必ず |
| `snapshot.rows[].calls` | 整数 | 必ず |
| `snapshot.rows[].domain` | 文字 | 必ず |
| `snapshot.rows[].errors` | 整数 | 必ず |
| `snapshot.rows[].key` | 文字 | 必ず |
| `snapshot.rows[].kind` | 文字 | 必ず |
| `snapshot.rows[].lastAt` | 時刻 (ミリ秒) (空あり) | 必ず |
| `snapshot.rows[].lastStatus` | 文字 (空あり) | 必ず |
| `snapshot.rows[].maxMs` | 数 (空あり) | 必ず |
| `snapshot.rows[].target` | 文字 | 必ず |
| `snapshot.rows[].totalMs` | 数 | 必ず |
| `snapshot.totals.avgMs` | 数 | 必ず |
| `snapshot.totals.calls` | 整数 | 必ず |
| `snapshot.totals.errors` | 整数 | 必ず |
| `snapshot.totals.ok` | 整数 | 必ず |
| `snapshot.totals.totalMs` | 数 | 必ず |

1 件も無い時: 「計測はまだ届いていません。」

断り:

- `service_not_found`: このサービスは登録にありません。
- `function_metrics_unavailable`: このサービスには、計測を読む口がありません。
- `function_metrics_request_failed`: サービスに計測を聞けませんでした。止まっているかもしれません。
- `function_metrics_upstream_failed`: サービスが計測を返しませんでした。計測に対応していないかもしれません。

snapshot は、相手のサービスの答えをそのまま渡した物。形は今の画面 (frontend/src/lib/api.ts) の読み方による

## 移る先

`#function-metrics`
