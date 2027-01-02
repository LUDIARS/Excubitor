# 配る物の中身 (`release`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#release`

受け取る値 (`#release?名前=値`): `name`

必須パーツ:

- `release-plan`: どこに何を置き、どの順にビルドするかを見ます。

## 読む

### `release.read`

まとめ 1 つの、置き場所とビルドの順。段は `read`。使うパーツ: `release-plan`

今の口: `GET /api/v1/releases/:name`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `name` | 文字、64 文字まで | 必須 | `{$props.name}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `manifest.description` | 文字 (空あり) | 必ず |
| `manifest.display_name` | 文字 | 必ず |
| `plan.buildOrder` | 文字の並び | 必ず |
| `plan.components[].bundleSubdir` | 文字 | 必ず |
| `plan.components[].code` | 文字 | 必ず |
| `plan.components[].git` | 組 | 無い時がある |
| `plan.components[].git.branch` | 文字 | 無い時がある |
| `plan.components[].git.commit` | 文字 | 無い時がある |
| `plan.components[].git.dirty` | 真偽 | 無い時がある |
| `plan.components[].role` | `primary` `cli` `optional` `lib` | 必ず |
| `plan.errors` | 文字の並び | 必ず |

断り:

- `forbidden`: この PC からだけ見られます。
- `not_found`: 見つかりません。消されたか、名前が変わっています。
- `manifest_unavailable`: まとめ方のファイルを読めません。中身が変わっているかもしれません。
- `metadata_unavailable`: リポの様子を読めませんでした。

C++ 版は git を読まないので、今は git が付かない。リポがそろっているかも確かめていない

## 移る先

`#releases`
