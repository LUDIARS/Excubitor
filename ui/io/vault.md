# 環境変数 (`vault`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

サービスに渡す鍵や設定の置き場所です。同じ名前がある時は、プロジェクトの物を使います。

開く所: `#vault`。Excubitor 自身の画面でだけ開ける

受け取る値 (`#vault?名前=値`): `project`

必須パーツ:

- `vault-entries`: どの値があり、どのサービスが使うかを見て、共有か機密かを決めます。
- `vault-shared`: AI が読める値に、まずい物が入っていないかを確かめます。
- `vault-pick`: みんなの物か、プロジェクトの物かを選びます。

## 読む

### `vault.read`

Vault にある名前、公開の範囲、使うサービス。段は `read`。使うパーツ: `vault-entries`、`vault-pick`

今の口: `GET /api/v1/vault`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `entries[].name` | 文字 | 必ず |
| `entries[].updated_at` | 時刻 (ミリ秒) | 必ず |
| `entries[].used_by` | 文字の並び | 必ず |
| `entries[].visibility` | `secret` `shared` | 必ず |
| `keystore` | `dpapi` `file` | 必ず |
| `projects` | 並び | 必ず |
| `projects[].entries[].name` | 文字 | 必ず |
| `projects[].entries[].updated_at` | 時刻 (ミリ秒) | 必ず |
| `projects[].entries[].used_by` | 文字の並び | 必ず |
| `projects[].entries[].visibility` | `secret` `shared` | 必ず |
| `projects[].id` | 文字 | 必ず |
| `projects[].name` | 文字 | 必ず |

1 件も無い時: 「値はまだありません。」、「このプロジェクトは見つかりません。」

### `vault.shared.list`

共有の印が付いた値。段は `read`。使うパーツ: `vault-shared`

今の口: `GET /api/v1/vault/shared`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `project` | 文字、128 文字まで | 任意 | `{$props.project}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `entries[].name` | 文字 | 必ず |
| `entries[].updated_at` | 時刻 (ミリ秒) | 必ず |
| `entries[].value` | 文字 | 必ず |

1 件も無い時: 「共有している値はありません。」

断り:

- `invalid_project`: この Vault は使えません。無いか、ほかの Vault にもうつないであります。

機密の値は入らない

## 行う

### `vault.project.save`

プロジェクトの Vault を作るか、名前を変える。段は `write`。使うパーツ: `vault-pick`

今の口: `PUT /api/v1/vault/projects/:id`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、128 文字まで | 必須 | 入力欄「プロジェクトの ID」 |
| `name` | 文字、128 文字まで | 必須 | 入力欄「名前」 |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `invalid_body`: 入れた値の形が違います。

### `vault.visibility.save`

値を、AI に共有するか機密に戻す。段は `human`。行う前に確かめる。使うパーツ: `vault-entry-rows`

今の口: `PUT /api/v1/vault/entries/:name/visibility`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `name` | 文字、256 文字まで | 必須 | `{name}` |
| `visibility` | `secret` `shared` | 必須 | `shared`、`secret` |
| `project` | 文字、128 文字まで | 任意 | `{$props.project}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `local_origin_required`: この操作は、Excubitor の画面からだけできます。
- `invalid_body`: 入れた値の形が違います。
- `invalid_name`: 環境変数の名前に使えない字があります。
- `invalid_project`: この Vault は使えません。無いか、ほかの Vault にもうつないであります。
- `not_found`: 見つかりません。消されたか、名前が変わっています。

### `vault.entry.delete`

Vault の値を消す。段は `human`。行う前に確かめる。使うパーツ: `vault-entry-rows`

今の口: `DELETE /api/v1/vault/entries/:name`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `name` | 文字、256 文字まで | 必須 | `{name}` |
| `project` | 文字、128 文字まで | 任意 | `{$props.project}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `invalid_name`: 環境変数の名前に使えない字があります。
- `invalid_project`: この Vault は使えません。無いか、ほかの Vault にもうつないであります。
- `not_found`: 見つかりません。消されたか、名前が変わっています。

### `vault.shared.save`

共有の値を書き換える。段は `write`。行う前に確かめる。使うパーツ: `vault-shared`

今の口: `PUT /api/v1/vault/shared/:name`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `value` | 文字、65536 文字まで | 必須 | 入力欄「新しい値」 |
| `name` | 文字、256 文字まで | 必須 | `{name}` |
| `project` | 文字、128 文字まで | 任意 | `{$props.project}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `invalid_body`: 入れた値の形が違います。
- `invalid_name`: 環境変数の名前に使えない字があります。
- `invalid_value`: 値が長すぎます。
- `invalid_project`: この Vault は使えません。無いか、ほかの Vault にもうつないであります。
- `secret_entry_exists`: 同じ名前の機密の値があります。共有の値としては書けません。

## 移る先

`#vault`、`#vault-source`、`#vault-use`、`/#env`
