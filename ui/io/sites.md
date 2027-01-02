# 拠点 (`sites`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

ほかの PC にある Excubitor と、つながっているかを見ます。この画面を開いても、拠点どうしの通信は増えません。

開く所: `#sites`

必須パーツ:

- `site-list`: どの拠点が届かないか、止まったサービスがあるかを見ます。
- `self-site`: つなぐ時に相手に渡す、この拠点の入口を見ます。

## 読む

### `mesh.read`

拠点、拠点どうしのつながり、どの拠点がどのサービスを見るか。段は `read`。使うパーツ: `site-links`、`site-list`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/federation/mesh-routes.ts) にだけある。C++ 版へ足す作業が、別の枝で進んでいる。次の欄は、今は画面が組み立てるか決めているので、答えに足す: nodes の services (受け持つサービス。Excubitor 自身は除く) と can_ask (頼めるか)、links の id、coverage の has_issue (指摘があるか) と installs (まだ載っていない拠点と、入れられない訳。install-policy.ts) 想定する口: `GET /api/v1/federation/mesh`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `links[].checked_at` | 時刻 (ミリ秒) (空あり) | 必ず |
| `links[].error` | 文字 (空あり) | 必ず |
| `links[].from` | 文字 | 必ず |
| `links[].id` | 文字 | 必ず |
| `links[].latency_ms` | 整数 (空あり) | 必ず |
| `links[].node` | 文字 | 必ず |
| `links[].stale` | 真偽 | 必ず |
| `links[].status` | `up` `down` `unauthorized` `unregistered` `pending` | 必ず |
| `nodes[].checked_at` | 時刻 (ミリ秒) (空あり) | 必ず |
| `nodes[].covered_down` | 整数 | 必ず |
| `nodes[].covered_total` | 整数 | 必ず |
| `nodes[].error` | 文字 (空あり) | 必ず |
| `nodes[].is_self` | 真偽 | 必ず |
| `nodes[].latency_ms` | 整数 (空あり) | 必ず |
| `nodes[].node` | 文字 | 必ず |
| `nodes[].scan_completed_at` | 時刻 (ミリ秒) (空あり) | 必ず |
| `nodes[].services_total` | 整数 | 必ず |
| `nodes[].stale` | 真偽 | 必ず |
| `nodes[].status` | `up` `down` `unauthorized` `unregistered` `pending` | 必ず |

1 件も無い時: 「拠点はまだありません。」、「ほかの拠点とは、まだつないでいません。」

断り:

- `snapshot_pending`: 最初の様子を集めている所です。少し待ってください。

### `mesh.self`

この拠点の名前と、拠点どうしの入口。段は `read`。使うパーツ: `self-site`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/federation/mesh-routes.ts) にだけある。C++ 版へ足す作業が、別の枝で進んでいる 想定する口: `GET /api/v1/federation/self`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `listener.enabled` | 真偽 | 必ず |
| `listener.error` | 文字 (空あり) | 必ず |
| `mesh_auth.enabled_at` | ISO 8601 の時刻 (空あり) | 必ず |
| `mesh_auth.reason` | 文字 (空あり) | 必ず |
| `mesh_auth.warning` | 文字 (空あり) | 必ず |
| `mesh_base_urls` | 文字の並び | 必ず |
| `node` | 文字 | 必ず |
| `token_command` | 文字 (空あり) | 無い時がある |

## 移る先

`#peers`、`#site`、`#site-services`
