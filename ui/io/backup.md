# データベースの控え (`backup`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#backup`

受け取る値 (`#backup?名前=値`): `target` (初めは drill)

必須パーツ:

- `backup-check`: いざという時に戻せる控えがあるかを、先に確かめます。
- `backup-pick`: どのデータベースの控えを見るかを選びます。

## 読む

### `backup.inspect`

データベースの控えが、戻せる形でそろっているか。段は `read`。使うパーツ: `backup-check`

**Excubitor (C++) に、まだ口が無い。** C++ 版は、HTML の画面 (/ui/pg-backup、web_ui.hpp) が中の検査を直に呼んでいて、データで返す口が無い。今の画面も、隔離した試験の環境でだけ出る 想定する口: `GET /api/v1/pg-backup/inspect`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `target` | `drill` `concordia` `revisor` `expiry` | 必須 | `{$props.target}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `databases` | 文字の並び | 無い時がある |
| `days` | 整数 | 無い時がある |
| `expired` | 文字の並び | 無い時がある |
| `kind` | `files` `expiry` | 必ず |
| `ok` | 真偽 | 必ず |
| `stamp` | 文字 | 無い時がある |
| `total` | 整数 | 無い時がある |

断り:

- `inventory_unavailable`: 控えの置き場所を読めません。

## 移る先

`#backup`
