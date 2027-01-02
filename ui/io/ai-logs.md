# AI を呼んだ記録 (`ai-logs`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#ai-logs`

受け取る値 (`#ai-logs?名前=値`): `codes`

必須パーツ:

- `ai-log-lines`: サービスが AI に何を頼んだかを、新しい順に読みます。
- `service-pick`: 見たいサービスの記録だけにします。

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

### `log.llm`

サービスが AI を呼んだ記録。段は `read`。使うパーツ: `ai-log-lines`

今の口: `GET /api/v1/logs/llm`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `codes` | 文字、2000 文字まで | 任意 | `{$props.codes}` |
| `limit` | 整数 | 任意 | `500` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `logs[].level` | 文字 | 必ず |
| `logs[].msg` | 文字 | 必ず |
| `logs[].service` | 文字 | 必ず |
| `logs[].ts` | 時刻 (ミリ秒) | 必ず |

1 件も無い時: 「AI を呼んだ記録はまだありません。」

1 件ずつを見分ける番号が無い

## 移る先

`#ai-logs`、`#logs`
