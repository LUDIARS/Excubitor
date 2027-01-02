# サービスの部品 (`service`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#service`

受け取る値 (`#service?名前=値`): `site` (初めは local)、`code`

必須パーツ:

- `service-components`: どの部品が止まっているかを見て、その部品を開きます。

## 読む

### `overview.read`

拠点ごとのサービスの状態と版。段は `read`。使うパーツ: `service-components`

今の口: `GET /api/v1/overview`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `sites[].connected` | 真偽 | 必ず |
| `sites[].id` | 文字 | 必ず |
| `sites[].local` | 真偽 | 必ず |
| `sites[].name` | 文字 | 必ず |
| `sites[].services[].code` | 文字 | 必ず |
| `sites[].services[].components` | 並び | 必ず |
| `sites[].services[].components[].checked_at` | 時刻 (ミリ秒) (空あり) | 必ず |
| `sites[].services[].components[].code` | 文字 | 必ず |
| `sites[].services[].components[].disabled` | 真偽 | 必ず |
| `sites[].services[].components[].name` | 文字 | 必ず |
| `sites[].services[].components[].observed` | 真偽 | 必ず |
| `sites[].services[].components[].startup` | 真偽 (空あり) | 必ず |
| `sites[].services[].components[].state` | `up` `partial` `down` | 必ず |
| `sites[].services[].components[].version` | 文字 (空あり) | 必ず |
| `sites[].services[].name` | 文字 | 必ず |
| `sites[].services[].state` | `up` `partial` `down` | 必ず |
| `sites[].stale` | 真偽 | 必ず |

1 件も無い時: 「この拠点は見つかりません。」、「このサービスは見つかりません。」、「部品がありません。」

断り:

- `snapshot_pending`: 最初の様子を集めている所です。少し待ってください。

C++ 版は、死活の確かめ方かポートを持つサービスが 1 つでも catalog にあると、いつも snapshot_pending を返す (local_overview.cpp の configure)。本物の一覧が出るのは、今は Node 版だけ。この PC の拠点の id は local

## 移る先

`#service-unit`、`#services`、`#sites`
