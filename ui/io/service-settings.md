# サービスの公開と設定 (`service-settings`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#service-settings`。Excubitor 自身の画面でだけ開ける

受け取る値 (`#service-settings?名前=値`): `code`

必須パーツ:

- `catalog-info-form`: サービスを開く番地を決めます。
- `runtime-config-state`: 起動の時に渡す設定が登録してあるかを確かめます。

## 読む

### `service.read`

サービス 1 つの状態と、catalog の定義。段は `read`。使うパーツ: `catalog-info-form`、`corpus-pref`

今の口: `GET /api/v1/services/:code`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、128 文字まで | 必須 | `{$props.code}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `catalog_snapshot.frontend_url` | 文字 (空あり) | 無い時がある |
| `catalog_snapshot.project_code` | 文字 (空あり) | 無い時がある |
| `catalog_snapshot.subdomain` | 文字 (空あり) | 無い時がある |
| `code` | 文字 | 必ず |
| `name` | 文字 | 必ず |

断り:

- `not_found`: 見つかりません。消されたか、名前が変わっています。

git_dirty は真偽ではなく 0 か 1 で返る

### `project.list`

プロジェクトごとのサービスの状態。段は `read`。使うパーツ: `corpus-pref`

今の口: `GET /api/v1/projects`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `projects[].components[].code` | 文字 | 必ず |
| `projects[].components[].name` | 文字 (空あり) | 必ず |
| `projects[].components[].uses_corpus` | 真偽 | 必ず |
| `projects[].project_code` | 文字 | 必ず |

1 件も無い時: 「このサービスは見つかりません。」

project_name には、いつも project_code と同じ値が入る

### `config.runtime.read`

サービスの暗号化した設定に、どの項目があるか。段は `read`。使うパーツ: `runtime-config-state`

今の口: `GET /api/v1/config/services/:code/runtime-config`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、128 文字まで | 必須 | `{$props.code}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `runtime_config.configured` | 真偽 | 必ず |
| `runtime_config.keys` | 文字の並び | 必ず |

断り:

- `invalid_service_code`: サービスのコードの書き方が違います。
- `runtime_config_status_failed`: 設定のファイルを読めませんでした。

## 行う

### `service.catalog-info.save`

サービスのサブドメインと公開 URL を、catalog に書く。段は `human`。行う前に確かめる。使うパーツ: `catalog-info-form`

今の口: `PUT /api/v1/services/:code/catalog-info`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `project_code` | 文字、80 文字まで | 任意 | 入力欄「まとめるプロジェクトのコード」 |
| `subdomain` | 文字、120 文字まで | 任意 | 入力欄「サブドメイン」 |
| `frontend_url` | 文字、300 文字まで | 任意 | 入力欄「公開 URL」 |
| `code` | 文字、128 文字まで | 必須 | `{$props.code}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `message` | 文字 | 無い時がある |
| `warning` | 文字 | 無い時がある |

断り:

- `not_found`: 見つかりません。消されたか、名前が変わっています。
- `invalid_body`: 入れた値の形が違います。
- `catalog_info_update_failed`: サービスの定義に書けませんでした。サブドメインか URL の書き方を確かめてください。

空の文字を送ると、その項目を消す

### `service.corpus-pref.save`

サービスが Corpus を使うかを決める。段は `write`。使うパーツ: `corpus-pref`

今の口: `PUT /api/v1/services/:code/corpus-pref`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、128 文字まで | 必須 | `{code}` |
| `uses_corpus` | 真偽 (空あり) | 必須 | `true`、`false` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `not_found`: 見つかりません。消されたか、名前が変わっています。
- `invalid_body`: 入れた値の形が違います。

### `config.runtime.clear`

サービスの暗号化した設定を消す。段は `human`。行う前に確かめる。使うパーツ: `runtime-config-state`

今の口: `PUT /api/v1/config/services/:code/runtime-config`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、128 文字まで | 必須 | `{$props.code}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `invalid_body`: 入れた値の形が違います。
- `invalid_runtime_config`: 設定の形が違います。
- `runtime_config_save_failed`: 設定のファイルに書けませんでした。

口には config に null を入れて送る。設定の中身を送る使い方は、秘密が入るので、この画面では持たない

## 移る先

`#domains`、`#service-fields`、`#service-unit`、`/#config`、`/#overview/local/{$props.code}`
