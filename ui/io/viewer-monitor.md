# サービスの様子 (見るだけ) (`viewer-monitor`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#viewer-monitor`

必須パーツ:

- `viewer-monitor`: 外にいる時に、サービスが動いているかだけを確かめます。

## 読む

### `viewer.monitor`

外に見せてよい分だけの、サービスの状態。段は `read`。使うパーツ: `viewer-monitor`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/viewer/router.ts) にだけある。管理とは別の待つ場所で答える。C++ 版の dmz_view.hpp は、まだどこからも使われていない 想定する口: `GET /viewer/apps/excubitor/snapshot`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `projects[].components[].code` | 文字 | 必ず |
| `projects[].components[].disabled` | 真偽 | 無い時がある |
| `projects[].components[].git.branch` | 文字 (空あり) | 必ず |
| `projects[].components[].health_checked_at` | 時刻 (ミリ秒) (空あり) | 必ず |
| `projects[].components[].health_ok` | 真偽 (空あり) | 必ず |
| `projects[].components[].name` | 文字 | 必ず |
| `projects[].components[].package_version` | 文字 (空あり) | 必ず |
| `projects[].components[].state` | 文字 | 必ず |
| `projects[].project_code` | 文字 | 必ず |
| `projects[].project_name` | 文字 | 必ず |

1 件も無い時: 「サービスはありません。」、「部品はありません。」
