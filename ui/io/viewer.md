# ほかのサービスを見る (`viewer`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#viewer`

必須パーツ:

- `viewer-list`: 見たいサービスを選んで、画面を開きます。

## 読む

### `viewer.services`

外から見てよいサービスの画面。段は `read`。使うパーツ: `viewer-list`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/viewer/router.ts) にだけある。管理とは別の待つ場所で答える。C++ 版の dmz_view.hpp は、まだどこからも使われていない 想定する口: `GET /api/v1/viewer/services`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `services[].code` | 文字 | 必ず |
| `services[].excludedReason` | 文字 (空あり) | 必ず |
| `services[].name` | 文字 | 必ず |
| `services[].status` | `up` `down` `unknown` | 必ず |

1 件も無い時: 「見てよいサービスはありません。」

## 移る先

`#viewer-app`
