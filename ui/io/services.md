# サービス (`services`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

つないでいる拠点の全部のサービスが、いま動いているかを見ます。

開く所: `#services`、メニューにある

必須パーツ:

- `overview-sites`: 止まっているサービスを見つけて、開きます。

## 読む

### `system.read`

Excubitor 自身の版と、動き方。段は `read`。使うパーツ: `system-state`

今の口: `GET /api/v1/system`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `build_version.version` | 文字 | 無い時がある |
| `runtime_version` | 文字 (空あり) | 必ず |
| `safe_mode` | 真偽 | 必ず |
| `service_mode` | 真偽 | 必ず |

### `overview.read`

拠点ごとのサービスの状態と版。段は `read`。使うパーツ: `overview-sites`

今の口: `GET /api/v1/overview`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `generated_at` | 時刻 (ミリ秒) | 必ず |
| `sites` | 並び | 必ず |
| `sites[].checked_at` | 時刻 (ミリ秒) (空あり) | 必ず |
| `sites[].connected` | 真偽 | 必ず |
| `sites[].id` | 文字 | 必ず |
| `sites[].local` | 真偽 | 必ず |
| `sites[].name` | 文字 | 必ず |
| `sites[].services` | 並び | 必ず |
| `sites[].services[].code` | 文字 | 必ず |
| `sites[].services[].components` | 並び | 必ず |
| `sites[].services[].name` | 文字 | 必ず |
| `sites[].services[].observed` | 真偽 | 必ず |
| `sites[].services[].startup` | 真偽 | 必ず |
| `sites[].services[].state` | `up` `partial` `down` | 必ず |
| `sites[].services[].versions` | 文字の並び | 必ず |
| `sites[].stale` | 真偽 | 必ず |

1 件も無い時: 「拠点はまだありません。」、「条件に合うサービスがありません。」

断り:

- `snapshot_pending`: 最初の様子を集めている所です。少し待ってください。

C++ 版は、死活の確かめ方かポートを持つサービスが 1 つでも catalog にあると、いつも snapshot_pending を返す (local_overview.cpp の configure)。本物の一覧が出るのは、今は Node 版だけ。この PC の拠点の id は local

## 移る先

`#service`
