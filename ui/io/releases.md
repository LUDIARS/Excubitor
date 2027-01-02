# 配る物 (`releases`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#releases`

必須パーツ:

- `release-list`: どのサービスを 1 つにまとめて配るかを見ます。

## 読む

### `release.list`

配れる形にまとめる物の一覧。段は `read`。使うパーツ: `release-list`

今の口: `GET /api/v1/releases`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `releases[].components` | 並び | 必ず |
| `releases[].description` | 文字 (空あり) | 必ず |
| `releases[].display_name` | 文字 | 必ず |
| `releases[].error` | 文字 (空あり) | 必ず |
| `releases[].name` | 文字 | 必ず |
| `releases[].primary` | 文字 | 必ず |

1 件も無い時: 「まとめる物はありません。」

断り:

- `forbidden`: この PC からだけ見られます。
- `manifest_unavailable`: まとめ方のファイルを読めません。中身が変わっているかもしれません。

## 移る先

`#release`
