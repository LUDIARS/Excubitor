# 拠点とサービスの受け持ち (`site-services`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#site-services`。Excubitor 自身の画面でだけ開ける

必須パーツ:

- `coverage-list`: だれも動かしていないサービスと、取り合っているサービスを見つけて直します。

## 読む

### `mesh.read`

拠点、拠点どうしのつながり、どの拠点がどのサービスを見るか。段は `read`。使うパーツ: `coverage-list`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/federation/mesh-routes.ts) にだけある。C++ 版へ足す作業が、別の枝で進んでいる。次の欄は、今は画面が組み立てるか決めているので、答えに足す: nodes の services (受け持つサービス。Excubitor 自身は除く) と can_ask (頼めるか)、links の id、coverage の has_issue (指摘があるか) と installs (まだ載っていない拠点と、入れられない訳。install-policy.ts) 想定する口: `GET /api/v1/federation/mesh`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `coverage[].code` | 文字 | 必ず |
| `coverage[].has_issue` | 真偽 | 必ず |
| `coverage[].installs` | 並び | 必ず |
| `coverage[].installs[].blocked` | 文字 (空あり) | 必ず |
| `coverage[].installs[].node` | 文字 | 必ず |
| `coverage[].installs[].peer_id` | 文字 (空あり) | 必ず |
| `coverage[].name` | 文字 | 必ず |
| `coverage[].nodes[].checked_at` | 時刻 (ミリ秒) (空あり) | 必ず |
| `coverage[].nodes[].covered` | 真偽 | 必ず |
| `coverage[].nodes[].health` | `up` `down` `unmonitored` `unknown` | 必ず |
| `coverage[].nodes[].kind` | `managed` `observed` | 必ず |
| `coverage[].nodes[].node` | 文字 | 必ず |
| `coverage[].nodes[].source` | `catalog` `override` | 必ず |
| `coverage[].project_code` | 文字 (空あり) | 必ず |
| `coverage[].repository` | 文字 (空あり) | 必ず |
| `coverage[].server_install_candidate` | 真偽 (空あり) | 必ず |

1 件も無い時: 「条件に合うサービスがありません。」、「どの拠点にもありません。」

断り:

- `snapshot_pending`: 最初の様子を集めている所です。少し待ってください。

## 行う

### `coverage.save`

この拠点がサービスを見るかを決める。段は `write`。使うパーツ: `coverage-list`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/federation/mesh-routes.ts) にだけある。 想定する口: `PUT /api/v1/federation/coverage/:code`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、128 文字まで | 必須 | `{code}` |
| `covered` | 真偽 (空あり) | 必須 | `null`、`true`、`false` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `not_found`: 見つかりません。消されたか、名前が変わっています。
- `invalid_body`: 入れた値の形が違います。

### `site.request`

拠点に、更新や再起動などを頼む。段は `human`。行う前に確かめる。使うパーツ: `coverage-list`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/federation/operations/local-routes.ts、peer-operation-routes.ts) にだけある。C++ 版は、ブラウザからのこの 2 つの口を 403 で断る (http_relay.cpp)。今は、自分の拠点とほかの拠点で口が分かれ、対象を入れ子の組で送る。画面からは 1 つの操作にする。bootstrap の時は repository が要る 想定する口: `POST /api/v1/operations と POST /api/v1/peers/:id/operations`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `peer_id` | 文字、128 文字まで | 任意 | `{peer_id}` |
| `target_kind` | `service` `excubitor` | 必須 | `service` |
| `code` | 文字、200 文字まで | 任意 | `{$up.code}` |
| `action` | `update` `restart` `deploy` `reflect` `start` `stop` `stash` `bootstrap` | 必須 | `bootstrap` |
| `repository` | 文字、200 文字まで | 任意 | `{$up.repository}` |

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
