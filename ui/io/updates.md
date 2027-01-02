# 更新 (`updates`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#updates`。Excubitor 自身の画面でだけ開ける

受け取る値 (`#updates?名前=値`): `code`

必須パーツ:

- `update-list`: 新しい版が来ているサービスを見つけて、当てます。

## 読む

### `update.list`

サービスの更新が来ているか。段は `read`。使うパーツ: `update-list`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/update/router.ts) にだけある。 想定する口: `GET /api/v1/updates`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `refreshing` | 真偽 | 必ず |
| `updates[].ahead` | 整数 | 必ず |
| `updates[].available` | 真偽 | 必ず |
| `updates[].behind` | 整数 | 必ず |
| `updates[].branch` | 文字 (空あり) | 必ず |
| `updates[].code` | 文字 | 必ず |
| `updates[].dirty` | 真偽 | 必ず |
| `updates[].note` | 文字 (空あり) | 必ず |

1 件も無い時: 「来ている更新はありません。」、「このサービスは見つかりません。」

## 行う

### `update.refresh`

更新が来ているかを、取りに行く。段は `write`。使うパーツ: `update-list`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/update/router.ts) にだけある。読むだけの口に見えるが、全部のリポで取りに行くので、書く操作として分ける 想定する口: `GET /api/v1/updates?fetch=1`

渡す物は無い。

答えの中身は使わない。行えたかどうかだけを見る。

### `service.update`

サービスを新しい版にして、動いていれば再起動する。段は `human`。行う前に確かめる。使うパーツ: `update-apply`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/update/router.ts) にだけある。途中で失敗した時は、error の無い 400 を返す 想定する口: `POST /api/v1/services/:code/update`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、128 文字まで | 必須 | `{$props.code}` |
| `install` | 真偽 | 任意 | `true` |
| `restart` | 真偽 | 任意 | `true` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `ok` | 真偽 | 必ず |
| `steps[].detail` | 文字 | 必ず |
| `steps[].ok` | 真偽 | 必ず |
| `steps[].step` | 文字 | 必ず |

断り:

- `use_excubitor_service_target`: Excubitor の更新は、拠点の画面の「Excubitor」から頼んでください。
- `not_found`: 見つかりません。消されたか、名前が変わっています。
- `invalid_body`: 入れた値の形が違います。

## 移る先

`#daily-update`
