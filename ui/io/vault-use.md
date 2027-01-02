# サービスに渡す環境変数 (`vault-use`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#vault-use`。Excubitor 自身の画面でだけ開ける

受け取る値 (`#vault-use?名前=値`): `project`

必須パーツ:

- `vault-use-list`: どのサービスに何を渡しているか、足りない値がないかを見ます。
- `vault-use-form`: サービスに渡す物を決めます。

## 読む

### `vault.read`

Vault にある名前、公開の範囲、使うサービス。段は `read`。使うパーツ: `vault-pick`、`vault-use-form`

今の口: `GET /api/v1/vault`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `entries` | 並び | 必ず |
| `entries[].name` | 文字 | 必ず |
| `projects` | 並び | 必ず |
| `projects[].entries` | 並び | 必ず |
| `projects[].entries[].name` | 文字 | 必ず |
| `projects[].id` | 文字 | 必ず |
| `projects[].name` | 文字 | 必ず |

1 件も無い時: 「このプロジェクトは見つかりません。」

### `vault.usage`

どのサービスに、どの環境変数を渡すか。段は `read`。使うパーツ: `vault-use-list`

**Excubitor (C++) に、まだ口が無い。** 今の口 (GET /api/v1/vault) は、サービスのコードを名前にした組で返す。画面は名前の決まらない組を並べられないので、並びの形で返す口が要る 想定する口: `GET /api/v1/vault/usage`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `project` | 文字、128 文字まで | 任意 | `{$props.project}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `bindings[].code` | 文字 | 必ず |
| `bindings[].missing` | 文字の並び | 必ず |
| `bindings[].names` | 文字の並び | 必ず |

1 件も無い時: 「渡している環境変数はありません。」

断り:

- `invalid_project`: この Vault は使えません。無いか、ほかの Vault にもうつないであります。

### `service.list`

この PC のサービスの一覧。段は `read`。使うパーツ: `vault-use-form`

今の口: `GET /api/v1/services`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `services` | 並び | 必ず |
| `services[].code` | 文字 | 必ず |
| `services[].name` | 文字 | 必ず |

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

### `vault.bindings.save`

サービスに渡す環境変数を決める。段は `human`。行う前に確かめる。使うパーツ: `vault-use-form`

今の口: `PUT /api/v1/vault/bindings/:code`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、128 文字まで | 必須 | 入力欄「サービス」 |
| `names` | 文字の並び | 必須 | 入力欄「環境変数」 |
| `project` | 文字、128 文字まで | 任意 | `{$props.project}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `invalid_body`: 入れた値の形が違います。
- `invalid_name`: 環境変数の名前に使えない字があります。
- `invalid_service`: サービスのコードの書き方が違います。
- `invalid_project`: この Vault は使えません。無いか、ほかの Vault にもうつないであります。

## 移る先

`#vault`、`#vault-use`
