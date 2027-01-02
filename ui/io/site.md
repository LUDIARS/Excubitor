# 拠点の中身 (`site`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#site`。Excubitor 自身の画面でだけ開ける

受け取る値 (`#site?名前=値`): `node`

必須パーツ:

- `site-info`: 拠点の版と、つながりの様子を見ます。
- `site-service-list`: その拠点のサービスに、起動や更新を頼みます。
- `site-self-actions`: その拠点の Excubitor を新しくします。
- `site-operations`: 頼んだ事が終わったかを見ます。

## 読む

### `mesh.read`

拠点、拠点どうしのつながり、どの拠点がどのサービスを見るか。段は `read`。使うパーツ: `site-info`、`site-operations`、`site-self-actions`、`site-service-list`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/federation/mesh-routes.ts) にだけある。C++ 版へ足す作業が、別の枝で進んでいる。次の欄は、今は画面が組み立てるか決めているので、答えに足す: nodes の services (受け持つサービス。Excubitor 自身は除く) と can_ask (頼めるか)、links の id、coverage の has_issue (指摘があるか) と installs (まだ載っていない拠点と、入れられない訳。install-policy.ts) 想定する口: `GET /api/v1/federation/mesh`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `nodes[].can_ask` | 真偽 | 必ず |
| `nodes[].error` | 文字 (空あり) | 必ず |
| `nodes[].host.cpu_pct` | 数 (空あり) | 無い時がある |
| `nodes[].host.totalMemBytes` | 数 | 無い時がある |
| `nodes[].host.used_mem_bytes` | 数 (空あり) | 無い時がある |
| `nodes[].is_self` | 真偽 | 必ず |
| `nodes[].node` | 文字 | 必ず |
| `nodes[].node_info` | 組 (空あり) | 必ず |
| `nodes[].node_info.excubitor.git_branch` | 文字 (空あり) | 無い時がある |
| `nodes[].node_info.excubitor.git_hash` | 文字 (空あり) | 無い時がある |
| `nodes[].node_info.excubitor.started_at` | 時刻 (ミリ秒) | 無い時がある |
| `nodes[].node_info.excubitor.version` | 文字 | 無い時がある |
| `nodes[].node_info.listener.error` | 文字 (空あり) | 無い時がある |
| `nodes[].node_info.listener.listening` | 文字の並び | 無い時がある |
| `nodes[].node_info.peers.enabled` | 整数 | 無い時がある |
| `nodes[].node_info.peers.registered` | 整数 | 無い時がある |
| `nodes[].node_info.platform.arch` | 文字 | 無い時がある |
| `nodes[].node_info.platform.hostname` | 文字 | 無い時がある |
| `nodes[].node_info.platform.node_version` | 文字 | 無い時がある |
| `nodes[].node_info.platform.os` | 文字 | 無い時がある |
| `nodes[].node_info.platform.release` | 文字 | 無い時がある |
| `nodes[].node_info.services.catalog_total` | 整数 | 無い時がある |
| `nodes[].node_info.services.covered` | 整数 | 無い時がある |
| `nodes[].node_info.services.managed` | 整数 | 無い時がある |
| `nodes[].node_info.update_source` | `origin` `mesh` (空あり) | 無い時がある |
| `nodes[].operations[].action` | 文字 | 必ず |
| `nodes[].operations[].created_at` | 時刻 (ミリ秒) | 必ず |
| `nodes[].operations[].error` | 文字 (空あり) | 必ず |
| `nodes[].operations[].id` | 文字 | 必ず |
| `nodes[].operations[].last_step` | 文字 (空あり) | 必ず |
| `nodes[].operations[].requested_by` | 文字 | 必ず |
| `nodes[].operations[].status` | `queued` `running` `restarting` `succeeded` `failed` | 必ず |
| `nodes[].operations[].target.code` | 文字 | 無い時がある |
| `nodes[].peer_id` | 文字 (空あり) | 必ず |
| `nodes[].services[].can_ask` | 真偽 | 必ず |
| `nodes[].services[].code` | 文字 | 必ず |
| `nodes[].services[].health` | `up` `down` `unmonitored` `unknown` | 必ず |
| `nodes[].services[].kind` | `managed` `observed` | 必ず |
| `nodes[].services[].name` | 文字 | 必ず |
| `nodes[].stale` | 真偽 | 必ず |
| `nodes[].status` | `up` `down` `unauthorized` `unregistered` `pending` | 必ず |

1 件も無い時: 「この拠点は見つかりません。」、「受け持つサービスはありません。」、「まだ何も頼んでいません。」

断り:

- `snapshot_pending`: 最初の様子を集めている所です。少し待ってください。

## 行う

### `site.request`

拠点に、更新や再起動などを頼む。段は `human`。行う前に確かめる。使うパーツ: `site-self-actions`、`site-service-actions`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/federation/operations/local-routes.ts、peer-operation-routes.ts) にだけある。C++ 版は、ブラウザからのこの 2 つの口を 403 で断る (http_relay.cpp)。今は、自分の拠点とほかの拠点で口が分かれ、対象を入れ子の組で送る。画面からは 1 つの操作にする。bootstrap の時は repository が要る 想定する口: `POST /api/v1/operations と POST /api/v1/peers/:id/operations`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `peer_id` | 文字、128 文字まで | 任意 | `{peer_id}`、`{$props.peer}` |
| `target_kind` | `service` `excubitor` | 必須 | `excubitor`、`service` |
| `action` | `update` `restart` `deploy` `reflect` `start` `stop` `stash` `bootstrap` | 必須 | `update`、`deploy`、`reflect`、`restart`、`stash`、`start`、`stop` |
| `code` | 文字、200 文字まで | 任意 | `{$props.code}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `operation.id` | 文字 | 必ず |

断り:

- `invalid_body`: 入れた値の形が違います。
- `action_not_allowed_for_target`: Excubitor 自身には、この事は頼めません。
- `service_not_found`: このサービスは登録にありません。
- `service_not_covered_by_this_node`: その拠点は、このサービスを受け持っていません。
- `use_excubitor_service_target`: Excubitor の更新は、拠点の画面の「Excubitor」から頼んでください。
- `invalid_update_source_config`: その拠点の、更新の受け取り方の設定が正しくありません。
- `dirty_worktree`: コミットしていない変更があるので、取り込めません。先によけておいてください。
- `git_status_unavailable`: リポの様子を確かめられませんでした。
- `detached_head`: どのブランチにいるか分からないので、取り込めません。
- `not_fast_forward`: 送っていない変更が手元にあるので、取り込めません。
- `mesh_source_unavailable`: 頼んだ拠点から新しい版を受け取れません。
- `repo_not_found`: その拠点にリポがありません。
- `request_identity_conflict`: 同じ番号で、違う事がもう頼まれています。
- `peer_not_found`: この拠点は登録にありません。

## 移る先

`#site-operation`、`#sites`
