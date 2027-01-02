# ログ (`logs`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#logs`、メニューにある

受け取る値 (`#logs?名前=値`): `codes`

必須パーツ:

- `log-lines`: 何が起きたかを、新しい順に読みます。
- `service-pick`: 見たいサービスのログだけにします。

## 読む

### `service.list`

この PC のサービスの一覧。段は `read`。使うパーツ: `service-pick`

今の口: `GET /api/v1/services`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `services` | 並び | 必ず |
| `services[].code` | 文字 | 必ず |
| `services[].name` | 文字 | 必ず |

### `log.recent`

サービスの、さいきんのログ。段は `read`。使うパーツ: `log-lines`

今の口: `GET /api/v1/logs/recent`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `codes` | 文字、2000 文字まで | 任意 | `{$props.codes}` |
| `limit` | 整数 | 任意 | `{$props.size}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `logs[].channel` | 文字 | 必ず |
| `logs[].code` | 文字 | 必ず |
| `logs[].id` | 整数 | 必ず |
| `logs[].level` | 文字 (空あり) | 必ず |
| `logs[].line` | 文字 | 必ず |
| `logs[].ts` | 時刻 (ミリ秒) | 必ず |

1 件も無い時: 「ログはまだありません。」

codes は、コードをカンマで並べた文字。空なら全部。limit は 5000 まで

## 移る先

`#ai-logs`、`#logs`
