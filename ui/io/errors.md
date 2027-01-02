# エラー (`errors`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

ログから見つけた、まだ片付いていないエラーです。

開く所: `#errors`、メニューにある

必須パーツ:

- `error-list`: どのサービスで何回起きたかを見て、サービスを開きます。

## 読む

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

## 移る先

`#service-unit`
