# つなぐ拠点の登録 (`peers`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#peers`。Excubitor 自身の画面でだけ開ける

必須パーツ:

- `peer-list`: つないでよい拠点だけが登録してあるかを見て、止めるか消します。

## 読む

### `peer.list`

つないでいる拠点。段は `read`。使うパーツ: `peer-list`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/federation/peer-routes.ts) にだけある。C++ 版へ足す作業が、別の枝で進んでいる 想定する口: `GET /api/v1/peers`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `peers[].base_url` | 文字 | 必ず |
| `peers[].cf_access_id` | 文字 (空あり) | 必ず |
| `peers[].enabled` | 真偽 | 必ず |
| `peers[].id` | 文字 | 必ず |
| `peers[].last_error` | 文字 (空あり) | 必ず |
| `peers[].last_ok_at` | 時刻 (ミリ秒) (空あり) | 必ず |
| `peers[].name` | 文字 | 必ず |

1 件も無い時: 「まだどの拠点も登録していません。」

## 行う

### `peer.test`

拠点に届くかを確かめる。段は `write`。使うパーツ: `peer-list`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/federation/peer-routes.ts) にだけある。C++ 版へ足す作業が、別の枝で進んでいる 想定する口: `POST /api/v1/peers/:id/test`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、128 文字まで | 必須 | `{id}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `error` | 文字 (空あり) | 必ず |
| `latency_ms` | 整数 (空あり) | 必ず |
| `link` | `up` `down` `unauthorized` `unregistered` `pending` | 必ず |
| `ok` | 真偽 | 必ず |

断り:

- `not_found`: 見つかりません。消されたか、名前が変わっています。

### `peer.enable`

拠点とのつながりを使うか、止める。段は `human`。行う前に確かめる。使うパーツ: `peer-list`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/federation/peer-routes.ts) にだけある。 想定する口: `PATCH /api/v1/peers/:id`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、128 文字まで | 必須 | `{id}` |
| `enabled` | 真偽 | 必須 | `false`、`true` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `not_found`: 見つかりません。消されたか、名前が変わっています。
- `invalid_body`: 入れた値の形が違います。

### `peer.delete`

拠点の登録を消す。段は `human`。行う前に確かめる。使うパーツ: `peer-list`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/federation/peer-routes.ts) にだけある。 想定する口: `DELETE /api/v1/peers/:id`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、128 文字まで | 必須 | `{id}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `not_found`: 見つかりません。消されたか、名前が変わっています。

## 移る先

`#sites`、`/#federation`
