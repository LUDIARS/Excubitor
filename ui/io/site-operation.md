# 頼んだ事の進み具合 (`site-operation`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#site-operation`

受け取る値 (`#site-operation?名前=値`): `id`、`peer`、`node`

必須パーツ:

- `site-operation-state`: どの手順まで進んだか、どこで失敗したかを見ます。

## 読む

### `site.operation`

頼んだ事が、どこまで進んだか。段は `read`。使うパーツ: `site-operation-state`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/federation/operations/local-routes.ts、peer-operation-routes.ts) にだけある。 想定する口: `GET /api/v1/operations/:id と GET /api/v1/peers/:id/operations/:opId`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、128 文字まで | 必須 | `{$props.id}` |
| `peer_id` | 文字、128 文字まで | 任意 | `{$props.peer}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `operation.action` | 文字 | 必ず |
| `operation.created_at` | 時刻 (ミリ秒) | 必ず |
| `operation.error` | 文字 (空あり) | 必ず |
| `operation.finished_at` | 時刻 (ミリ秒) (空あり) | 必ず |
| `operation.started_at` | 時刻 (ミリ秒) (空あり) | 必ず |
| `operation.status` | `queued` `running` `restarting` `succeeded` `failed` | 必ず |
| `operation.steps[].detail` | 文字 | 必ず |
| `operation.steps[].ok` | 真偽 | 必ず |
| `operation.steps[].step` | 文字 | 必ず |
| `operation.target.code` | 文字 | 無い時がある |
| `operation.target.kind` | `service` `excubitor` | 必ず |

1 件も無い時: 「手順はまだ始まっていません。」

断り:

- `not_found`: 見つかりません。消されたか、名前が変わっています。
- `peer_not_found`: この拠点は登録にありません。

## 移る先

`#site`
