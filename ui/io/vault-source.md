# 環境変数の受け取り先 (`vault-source`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#vault-source`。Excubitor 自身の画面でだけ開ける

必須パーツ:

- `vault-source`: 本社の値を使うか、自分の値を使うかを決めます。
- `vault-overrides`: この拠点だけ違う値にする物を決めます。

## 読む

### `vault.read`

Vault にある名前、公開の範囲、使うサービス。段は `read`。使うパーツ: `vault-overrides`、`vault-overrides-gate`、`vault-source`

今の口: `GET /api/v1/vault`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `cached_services` | 並び | 必ず |
| `cached_services[].code` | 文字 | 必ず |
| `cached_services[].fetched_at` | 時刻 (ミリ秒) | 必ず |
| `entries` | 並び | 必ず |
| `entries[].name` | 文字 | 必ず |
| `source_peer_id` | 文字 (空あり) | 必ず |

### `peer.list`

つないでいる拠点。段は `read`。使うパーツ: `vault-source`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/federation/peer-routes.ts) にだけある。C++ 版へ足す作業が、別の枝で進んでいる 想定する口: `GET /api/v1/peers`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `peers` | 並び | 必ず |
| `peers[].id` | 文字 | 必ず |
| `peers[].name` | 文字 | 必ず |

1 件も無い時: 「受け取る先の拠点は、登録にありません。」

### `vault.usage`

どのサービスに、どの環境変数を渡すか。段は `read`。使うパーツ: `vault-overrides`

**Excubitor (C++) に、まだ口が無い。** 今の口 (GET /api/v1/vault) は、サービスのコードを名前にした組で返す。画面は名前の決まらない組を並べられないので、並びの形で返す口が要る 想定する口: `GET /api/v1/vault/usage`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `overrides[].code` | 文字 | 必ず |
| `overrides[].missing` | 文字の並び | 必ず |
| `overrides[].names` | 文字の並び | 必ず |

1 件も無い時: 「上書きはありません。」

断り:

- `invalid_project`: この Vault は使えません。無いか、ほかの Vault にもうつないであります。

### `service.list`

この PC のサービスの一覧。段は `read`。使うパーツ: `vault-overrides`

今の口: `GET /api/v1/services`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `services` | 並び | 必ず |
| `services[].code` | 文字 | 必ず |
| `services[].name` | 文字 | 必ず |

## 行う

### `vault.source.save`

環境変数を、どこから受け取るかを決める。段は `human`。行う前に確かめる。使うパーツ: `vault-source`

今の口: `PUT /api/v1/vault/source`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `peer_id` | 文字 (空あり) | 必須 | 入力欄「拠点」、`null` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `invalid_body`: 入れた値の形が違います。
- `unknown_peer`: この拠点は登録にありません。

### `vault.overrides.save`

本社の値より、この拠点の値を使う環境変数を決める。段は `human`。行う前に確かめる。使うパーツ: `vault-overrides`

今の口: `PUT /api/v1/vault/overrides/:code`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、128 文字まで | 必須 | 入力欄「サービス」 |
| `names` | 文字の並び | 必須 | 入力欄「環境変数」 |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `invalid_body`: 入れた値の形が違います。
- `invalid_name`: 環境変数の名前に使えない字があります。
- `invalid_service`: サービスのコードの書き方が違います。

## 移る先

`#vault`
