# 起動に要る設定 (`service-fields`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#service-fields`

受け取る値 (`#service-fields?名前=値`): `code` (初めは concordia)

必須パーツ:

- `service-fields`: サービスが起動できない時に、足りない設定を見つけます。
- `fields-pick`: 見るサービスを選びます。

## 読む

### `service.list`

この PC のサービスの一覧。段は `read`。使うパーツ: `fields-pick`

今の口: `GET /api/v1/services`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `services` | 並び | 必ず |
| `services[].code` | 文字 | 必ず |
| `services[].name` | 文字 | 必ず |

### `service.settings`

サービスの起動に要る設定が、そろっているか。段は `read`。使うパーツ: `service-fields`

**Excubitor (C++) に、まだ口が無い。** C++ 版の口 (native/src/backend/settings_ui.hpp) は Linux にだけあり、本人用の短い認可 (鍵) を毎回送る形。画面の口でログインした本人を確かめて、鍵の欄なしで読めるようにする。値は返さない 想定する口: `POST /api/v1/settings (op は describe)`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `service` | 文字、96 文字まで | 必須 | `{$props.code}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `fields[].applied` | 真偽 (空あり) | 必ず |
| `fields[].bound` | 真偽 (空あり) | 必ず |
| `fields[].decryptable` | 真偽 (空あり) | 必ず |
| `fields[].effective` | 真偽 (空あり) | 必ず |
| `fields[].name` | 文字 | 必ず |
| `fields[].registered` | 真偽 (空あり) | 必ず |
| `fields[].required` | 真偽 | 必ず |
| `fields[].source` | `local` `project` `peer` `local-override` `runtime` `settings` `catalog` | 必ず |
| `fields[].type` | `label` `authority` `routing` `environment` `port` `loopback` `https` `ephemeral` `secret` | 必ず |
| `missing` | 文字の並び | 必ず |

1 件も無い時: 「当てはまる項目はありません。」

断り:

- `denied`: この設定を見る許しがありません。
- `unavailable`: 設定を受け持つプログラムに、つながりません。

## 移る先

`#service-fields`、`/ui/vault`
