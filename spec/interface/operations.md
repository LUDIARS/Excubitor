---
title: 更新と拠点への依頼の API
type: interface
service: excubitor
domain: federation
status: draft
---

# 更新と拠点への依頼の API

コードの更新、配備、退避、新しいサービスの用意を、自分かほかの拠点へ頼む口を定める。
流れと画面は [unified-excubitor-update](../feature/unified-excubitor-update.md)、[service-bootstrap](../feature/service-bootstrap.md)、
[federation-mesh](../feature/federation-mesh.md)、[revisor-os-build](../feature/revisor-os-build.md) にある。
起動と停止だけなら [service-control.md](service-control.md)、更新があるかを読むだけなら [update-status.md](update-status.md) を使う。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f (2026-12-25、コードを読んだだけで、動かしていない)

| 分け方 | 口 |
|---|---|
| 自分の拠点の仕事 | `operation.*`、`service.update`、`daily-update.*` |
| ほかの拠点へ頼む (自分の本体が中継する) | `operation.peer.*` |
| ほかの拠点から頼まれる | `operation.remote.*`、`revisor-build.remote.*`。認証は [federation.md](federation.md) の「他拠点向けの口」 |
| Revisor の OS 別ビルド | `revisor-build.*` |

## operation.request

### 基本

| 項目 | 内容 |
|---|---|
| 目的 | 人か AI が、更新、配備、退避、用意を頼む |
| 口 | `POST /api/v1/operations`。チェーン。`ctx` が無ければ[今の形](#切り替え)で答える |
| 版 | 1。`action` を足すのは互換 |
| 認証と認可 | 共通 |
| 副作用 | あり。checkout、生成物、プロセス、DB の記録 (`federation_operations`) |
| 使う相手 | `browser`、`mcp` |
| `waitMs` | 1000 |
| `timeoutMs` | [操作ごと](#操作ごとの単位)。いちばん長いのは `deploy` の 5400000 |
| `retainMs` | 3600000。`federation_operations` の行はその後も残り、`operation.read` で読める |
| `durable` | `true` |
| `cancel` | `none` |
| 同時に進める数 | 拠点で 4。同じサービスか checkout は 1、ビルドは 2。Excubitor 自身への操作は、ほかと一緒に動かさない。超えれば `operation_busy` |

### 要求

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `target` | object | 必須 | `{ "kind": "service", "code": 文字列 }` か `{ "kind": "excubitor" }` |
| `action` | 文字列 | 必須 | 次の表。`excubitor` には `update`、`restart`、`deploy`、`reflect`、`stash` だけ |
| `bootstrap` | object | `bootstrap` で必須、`update` と `deploy` で任意 | `repository` (許した名前だけ)、`start:真偽` (既定は真) |
| `data` | object | `data-export` と `data-import` で必須 | `artifact:名前`、`sha256` (`data-import` では必須) |
| `federation_site` | object | `concordia-federation-site` で必須 | `hq_url` (`ws` か `wss`、500 文字まで)、`site_id`、`token` (500 文字まで。保存しない) |

取り込み元 (`origin` か `mesh`) は要求では選べない。拠点の設定 `EXCUBITOR_UPDATE_SOURCE` で決まる。`mesh` は、頼んだ拠点から取る。

### チェーンの形

`deploy` の木。ほかの操作は、[表](#操作ごとの単位)の単位だけを同じ順でつなぐ。

```text
operation
├─ check
├─ fetch           after check         origin から。mesh なら頼んだ拠点の federation.git-bundle.read
├─ merge           after fetch
├─ submodules      after merge
├─ install         after submodules
├─ build           after install
└─ restart         after build         下に service.restart (build: never) の単位が付く
```

### 操作ごとの単位

ほかの拠点からの依頼 ([operation.remote.request](#operationremoterequest)) では、どの操作も、最初に `authorize` が付く。根の名前は `operation-` に操作を続けたもの
(`start`、`stop`、`restart` は `operation-control`、`data-*` は `operation-data`、`concordia-federation-site` は `operation-concordia-site`)。

| `action` | 単位 (上から順に `after`) | `timeoutMs` | 根拠 |
|---|---|---|---|
| `update` | `check`、`fetch`、`merge`、`submodules` | 1500000 | 15 秒 + 60 秒 + 600 秒 + 300 秒 + 360 秒 |
| `deploy` | `update` の単位、`install`、`build`、`restart` | 5400000 | `update` + 300 秒 + 1800 秒 + `service.restart` のビルド抜き 500 秒。Excubitor 自身は、`restart` が下の 3 つになる |
| `reflect` | `check`、`build`、`restart` | 3000000 | 動いている版がディスクと同じなら、`build` と `restart` は何もせずに成功する |
| `start`、`stop`、`restart` | `control` | 2460000 | 下に [service-control.md](service-control.md) の単位が付く |
| `stash` | `stash` | 480000 | git 60 秒 × 7 回まで |
| `bootstrap` | `clone`、`check`、`setup`、`start` | 4200000 | 600 秒 + 60 秒 + 900 秒 + `service.start` 2400 秒 |
| `data-export`、`data-import` | `check`、`transfer` | 1080000 | `transfer` 900 秒 |
| `concordia-federation-site` | `apply` | 36000 | Concordia への要求 15 秒 |

| 単位 | 必須 | 結果 | 失敗の理由 | 実行する所 | 上限 |
|---|---|---|---|---|---|
| `authorize` | 必須 | なし (認可の中身は返さない) | `unauthorized` (再試行不可)、`authority-unavailable` (再試行可)。`none` | 頼んだ拠点と Cernere | 15 秒 |
| `check` | 必須 | `branch, gitHash` のうち分かったもの | `repo-not-found`、`dirty-worktree`、`detached-head`、ほかは `precondition-failed`。`none` | `excubitor` | 60 秒 |
| `fetch` | 必須 | なし | `fetch-failed` (再試行可)、`mesh-source-unavailable`、`bundle-refused`。`none` | `git`、頼んだ拠点 | `origin` 60 秒、`mesh` 600 秒 |
| `merge` | 必須 | `gitHash` | `not-fast-forward` (`none`) | `git` | 300 秒 |
| `submodules` | 必須 | なし | `submodules-failed` (再試行可、`partial`) | `git` | 360 秒 |
| `clone` | 必須 | `gitHash` | `clone-failed` (`partial`。残った folder は消さない) | `git`、頼んだ拠点 | 600 秒 |
| `install` | 必須 | `outputTail:4000 文字まで` | `install-failed` (`partial`) | 子プロセス | 300 秒 |
| `build` | 必須 | `outputTail:4000 文字まで` | `build-failed` (`partial`。時間切れも同じ) | 子プロセス | 1800 秒 |
| `setup`、`transfer` | 必須 | `setup` はなし (サービスの出力は返さない)。`transfer` は `artifact, sha256` | `script-failed` (`unknown`。時間切れも同じ) | サービスのスクリプト | 900 秒 |
| `stash` | 必須 | `commit:ハッシュか null` | `stash-unconfirmed` (`unknown`)、`left-over` (`committed`。退避の後も変更が残った) | `git` | 420 秒 |
| `apply` | 必須 | なし | `not-applied` (`unknown`) | `concordia` の拠点の設定 | 15 秒 |
| `restart-backend` | 必須 | なし | `restart-refused` (再試行可、`none`)、`version-mismatch` (`committed`。戻った本体の版が期待と違う) | 監督役 | 1200 秒 |
| `restart-supervisor` | 必須 | なし | `supervisor-not-ready` (`unknown`) | OS のサービスの管理 | 120 秒 |
| `refresh-viewer` | 必須 | なし | `viewer-not-refreshed` (`unknown`) | 監督役 | 120 秒 |
| `restart`、`start`、`control` | 必須 | [根の data](service-control.md#応答とエラー) | [単位の表](service-control.md#単位) | 自分 | 操作に従う |

- 深さは 3、単位は 17 まで。並列の兄弟は無い。失敗したら、後の単位は `skipped` になる。することが無かった単位は、何もせずに `succeeded` になる
  (止まっているサービスの `restart` など)。
- Excubitor 自身の `deploy`、`reflect`、`restart` では、`restart` の代わりに `restart-backend`、`restart-supervisor`、`refresh-viewer` を順に付ける。
  本体が途中で入れ替わるので、`restart-backend` の前に `pending` で答える。新しい本体は、記録から同じ木を続ける。つなぎ直して同じ `chain` と `call` で読めば、
  続きと終わりが読める。監督役の再起動で本体がもう一度入れ替わっても同じ。期限を過ぎて戻ったときだけ、木は `interrupted` で終わる。
- 本体が別の理由で途中で止まったら、動いていた単位を `failed` (`interrupted`、`unknown`) で終える。続きは走らせない。
- 途中の結果は表示にだけ使う。サービスの出力は `outputTail` だけに入り、`error` には入れない。

### 応答とエラー

`data` は `id, target, action, source, gitHash:文字列か null`。`pending` の間も同じ形で、`gitHash` は分かるまで `null`。`id` は `operation.read` の鍵にも使う。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_body` | 0 | 要求の表に合わない | 直す |
| 400 | `action_not_allowed_for_target` | 0 | Excubitor 自身に使えない `action` | 直す |
| 400 | `use_revisor_build_exchange` | 0 | `revisor-build` を直に頼んだ | `revisor-build.dispatch` |
| 404 | `service_not_found` | 0 | catalog に無い、無効 | catalog を直すか `bootstrap` |
| 409 | `service_not_covered_by_this_node` | 0 | この拠点の担当でない | 担当の拠点へ頼む |
| 409 | `use_excubitor_service_target` | 0 | `excubitor` か `excubitor-viewer-dmz` を `service` で指した | `target` を `excubitor` にする |
| 409 | `repo_not_found`、`dirty_worktree`、`detached_head`、`not_fast_forward` | 0 | checkout の状態 | 人が直す。変更は `stash` で退避できる |
| 409 | `git_status_unavailable` | 1 | git が答えない | 待って出し直す |
| 409 | `mesh_source_unavailable` | 0 | 取り込み元が `mesh` なのに、頼んだ拠点が無い | ほかの拠点から頼む |
| 409 | `operation_busy`、`daily_update_active` (新) | 1 | 上限、または毎日の更新の途中 | 終わりを待つ |
| 500 | `invalid_update_source_config` | 0 | 拠点の設定の誤り | 設定を直す |

根の失敗は `child-failed`、`interrupted`、始める前に列に入れられなかったときの `failed`。

### 状態と受け入れケース

受付、読み直し、期限は[ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作)に従う。固有の行だけを書く。

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| 変更のある checkout | `update`、`deploy` | 無し | 変わらない | 409 `dirty_worktree` | `stash` か、人が commit |
| 前の版が動いている | `deploy` の `build` が失敗 | 生成物が残る。再起動しない | 前の版のまま。checkout は新しい | `failed` | 直した commit で `deploy` |
| 退避の途中 | `stash` の結果が確かめられない | stash の commit は残す | 不明 | `failed` (`stash-unconfirmed`) | 人が見る。自動で出し直さない |

| 入力・状況 | 期待結果 |
|---|---|
| 最新のサービスに `update` | どの単位も `succeeded`。`gitHash` は前と同じ |
| `deploy` に 12 分かかる | 1 秒で `pending`。単位が終わるごとに push、最後に `succeeded` |
| `install` が失敗 | `build` と `restart` は `skipped`、根は `failed`。前の版が動き続ける |
| Excubitor 自身の `deploy` | 途中で接続が切れる。つなぎ直して読むと、続きと終わりが読める |
| 応答を受け取れず、同じ識別で出し直す | 仕事は一つ |
| 同じ checkout の別のサービスが更新中 | 409 `operation_busy`。違う checkout なら並んで進む |

### 切り替え

| 項目 | 内容 |
|---|---|
| 今の口 | 202 と `operation` の要約 (`id, requested_by, target, action, status, source, error, last_step, created_at, started_at, finished_at`)。後は `operation.read` を繰り返し読む |
| 今の状態の語 | `queued`、`running`、`restarting`、`succeeded`、`failed`。`queued` は `accepted`、`restarting` は `running` になる |
| 今の相手 | 画面、MCP の `request_operation` |
| 違うこと | 今の口は、場所が空くまで列に並んで待つ。チェーンは、並ばせずに `operation_busy` か `daily_update_active` で断る。どちらの仕事も同じ列と枠を使う |
| 並べて動かす間 | 画面、MCP、古い版の拠点が移るまで、今の口と `steps` を同じ記録から作って返す |

## operation.list

| 項目 | 内容 |
|---|---|
| 目的 | 画面が、この拠点の最近の操作を見せる |
| 口 | `GET /api/v1/operations` |
| 副作用 | なし |
| 使う相手 | `browser`、`mcp` |

要求は無し。成功は `operations:要約[]`。新しい順に 50 件で、続きを読む方法は無い。固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 60 件ある | 新しい 50 件 |

## operation.read

| 項目 | 内容 |
|---|---|
| 目的 | 画面と MCP が、一つの操作の段と結果を読む |
| 口 | `GET /api/v1/operations/:id` |
| 副作用 | なし |
| 使う相手 | `browser`、`mcp` |

要求は path の `id`。成功は `operation` に、要約と `steps:{ step, ok, detail }[]`。読取だけで、状態は変わらない。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `not_found` | 0 | 記録が無い | 一覧から選ぶ |

| 入力・状況 | 期待結果 |
|---|---|
| 実行中 | `status: running` と、済んだ段だけの `steps` |

## operation.peer.request

| 項目 | 内容 |
|---|---|
| 目的 | 人が、自分の拠点の画面から、ほかの拠点へ操作を頼む |
| 口 | `POST /api/v1/peers/:id/operations`。本文に `ctx` があればチェーン |
| 版 | 1 |
| 認証と認可 | 共通。相手には、本社の Cernere が出した、この操作だけの許可を付ける |
| 副作用 | あり。相手の拠点の仕事と、頼んだことの記録 (後で相手が許可を取り直すため) |
| 使う相手 | `browser`、`mcp` |
| `waitMs` | 1000 |
| `timeoutMs` | 5460000。いちばん長い[操作](#操作ごとの単位)に 60000 を足した。相手には操作ごとの値で頼む |
| `retainMs` / `durable` / `cancel` | 3600000 / `true` / `none` |
| 同時に進める数 | 相手ごとに 4 |

要求は [operation.request](#要求) と同じ。`update` と `deploy` で、こちらの catalog に repo があれば、相手にサービスが無いときのための `bootstrap` を足す。

```text
peer-operation
├─ approve         Cernere から、この操作だけの許可をもらう
└─ remote          after approve      相手の operation.remote.request。下に相手の単位が付く
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `approve` | - | 必須 | なし (資格は返さない) | `authority-unavailable` (再試行可)、`refused` (再試行不可)。`none` | `cernere` | 上限 15 秒 |
| `remote` | `approve` | 必須 | 相手の `data` | 相手のまま。`unreachable` (`unknown`)、`refused` (相手が受け付けない) | 相手の `excubitor` | 相手の `timeoutMs` に従う |

深さは 5 まで (相手の木が 3)、単位は 20 まで。並列は無い。`unreachable` では出し直さず、相手の画面か `operation.peer.read` で確かめる。
`data` は [operation.request](#応答とエラー) と同じで、相手が受け付けなかったときは、相手の理由の語を `refusal` に足す。

相手への道は二つある。

| 道 | 使うとき | `remote` の下 |
|---|---|---|
| [`site.operation.request`](service-link.md#siteoperationrequest) | [拠点の設定](../feature/security-mesh-cr-auth.md#拠点どうしの接続)に `link` がある | 相手の木。相手が 30 秒受け付けなければ `unreachable` |
| [`operation.remote.request`](#operationremoterequest) の HTTPS | `link` が無い | 3 秒ごとに読んだ相手の段。名前は段の `_` を `-` に替えたもの。20 分続けて読めなければ `unreachable` |

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `peer_not_found` | 0 | 登録していない拠点 | 拠点を登録する |
| 400 | `invalid_body` | 0 | 要求の誤り | 直す |
| 409 | `operation_busy` | 1 | 同じ相手への依頼が 4 つ進んでいる | 終わりを待つ |

| 入力・状況 | 期待結果 |
|---|---|
| 相手の `stash` がすぐ終わる | 1 秒以内に `succeeded` |
| 相手の `deploy` に 10 分 | 1 秒で `pending`、相手の単位が届くたびに push |
| 相手の `build` が失敗 | `remote` が `failed`、根は `child-failed` |
| 相手が応答の前に切れる | `remote` は `failed` (`unreachable`、`unknown`)。自動で送り直さない |

切り替え:

| 項目 | 内容 |
|---|---|
| 今の口 | 相手の受付を 15 秒待ち、相手の status と本文をそのまま返す。届かなければ 502 `{ error, peer_status, peer_body }` |
| 今の相手 | 画面、MCP の `request_operation` |
| 変わること | 終わりまで一つの木で見える |
| 並べて動かす間 | 両方の拠点が新しい版になるまで、相手が古ければ、受付の後を問い合わせで読んで木へ写す |

## operation.peer.read

| 項目 | 内容 |
|---|---|
| 目的 | 画面が、ほかの拠点に頼んだ操作の状態を読む |
| 口 | `GET /api/v1/peers/:id/operations/:opId`。チェーン (未実装) |
| 版 / 副作用 | 1 / なし |
| 使う相手 | `browser`、`mcp` |
| `waitMs` / `timeoutMs` | 1000 / 7000。相手への要求の上限 5 秒に、戻りの 2 秒 |
| `retainMs` / `durable` / `cancel` | 60000 / `false` / `none` |
| 同時に進める数 | 相手ごとに 4 |

要求は path の `id` (拠点) と `opId`。木は根 `peer-operation-read` の下に単位 `ask-peer` が一つ (相手の `operation.remote.read`、上限 5 秒、失敗は
`unreachable` か `refused`、再試行可)。`data` は `operation` で、[operation.read](#operationread) と同じ。拒否は 404 `peer_not_found`。

| 入力・状況 | 期待結果 |
|---|---|
| 相手がすぐ答える | 1 秒以内に `succeeded` |
| 相手が 3 秒かかる | 1 秒で `pending`、続きで `succeeded` |
| 相手が止まっている | `ask-peer` が `failed` |

切り替え: 今は相手の答えを 5 秒待ち、502 か相手の status で返す。`operation.peer.request` のチェーンへ移れば、この口は要らなくなる。

## operation.remote.request

| 項目 | 内容 |
|---|---|
| 目的 | ほかの拠点が、この拠点の操作を頼む |
| 口 | `POST /api/v1/federation/operations` (17335 と 17332)。チェーンは [`site.operation.request`](service-link.md#siteoperationrequest) |
| 認証と認可 | [他拠点向けの口](federation.md)。許可が、この `action` と対象に限って出ていること。受付と実行の直前の 2 回確かめる |
| 使う相手 | `excubitor` (ほかの拠点) |
| 同時に進める数 | [operation.request](#基本) と同じ枠 |

要求、木、期限、エラー、受け入れケースは [operation.request](#operationrequest) と同じで、`authorize` が必ず入る。ほかに次を返す。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 403 | `operation_grant_required` | 0 | 許可がこの操作を含まない | 本社で許可を足す |

`authorize` は [operation.remote.reauthorize](#operationremotereauthorize) で許可を取り直す。受付の時の許可は 24 時間までで、過ぎれば `unauthorized`。

## operation.remote.read

| 項目 | 内容 |
|---|---|
| 目的 | 頼んだ拠点が、頼んだ操作の状態を読む |
| 口 | `GET /api/v1/federation/operations/:id` (17335 と 17332) |
| 認証と認可 | [他拠点向けの口](federation.md)。監視の許可があり、その操作を頼んだ拠点であること |
| 副作用 | なし |
| 使う相手 | `excubitor` (ほかの拠点) |

要求は path の `id`。成功は `operation` ([operation.read](#operationread) と同じ)。読取だけで、状態は変わらない。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 403 | `forbidden` | 0 | 監視の許可が無い | 本社で許可を足す |
| 404 | `not_found` | 0 | 記録が無い、または別の拠点が頼んだもの | `id` を確かめる |

| 入力・状況 | 期待結果 |
|---|---|
| 別の拠点が頼んだ操作 | 404。あることを示さない |

## operation.remote.reauthorize

| 項目 | 内容 |
|---|---|
| 目的 | 頼まれた拠点が、実行の直前に、頼んだ拠点から新しい許可をもらう |
| 口 | `POST /api/v1/federation/operations/reauthorize` (17335)。`link` のある拠点の間では [`site.grant.renew`](service-link.md#sitegrantrenew) |
| 版 | 1 |
| 認証と認可 | `cr-v1` だけ。監視の許可。頼んだ記録が残っていること |
| 副作用 | あり。頼んだ記録を使う。Cernere が短い許可を出す |
| 使う相手 | `excubitor` (ほかの拠点) |
| 時間 | 単発。Cernere に頼む 5 秒が上限で、頼まれた側は 15 秒待つ |
| 同時に進める数 | 相手ごとに 4 |

要求は `operation_id` (100 文字まで)、`action` (100 文字まで)、`resource` (400 文字まで)、`request_digest` (SHA-256)。全部必須。
成功は `headers` (この操作だけに使える資格)。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_body` | 0 | 要求の誤り | 直す |
| 403 | `forbidden` | 0 | `cr-v1` でない、監視の許可が無い | 設定を直す |
| 404 | `approval_not_found` | 0 | 頼んだ記録が無い、使い済み | 頼み直す |
| 503 | `reauthorization_unavailable` | 1 | Cernere に届かない | 待って頼み直す |

| 入力・状況 | 期待結果 |
|---|---|
| 頼んだ通りの操作 | 200 |
| Cernere が止まっている | 503。操作は始まらない |

切り替え: `link` のある拠点の間では使わない。全部の拠点に `link` が付くまで残す。

## service.update

| 項目 | 内容 |
|---|---|
| 目的 | 人か AI が、一つのサービスを `main` の最新へ更新して動かし直す |
| 口 | `POST /api/v1/services/:code/update`。チェーン。`ctx` が無ければ[今の形](#serviceupdate)で答える |
| 版 | 1 |
| 認証と認可 | 共通 |
| 副作用 | あり。checkout の枝の切り替え、生成物、プロセス |
| 使う相手 | `browser`、`mcp` |
| `waitMs` / `timeoutMs` | 1000 / 5400000。[operation.request](#操作ごとの単位) の `deploy` と同じ |
| `retainMs` / `durable` / `cancel` | 3600000 / `true` / `none` |
| 同時に進める数 | `operation.request` と同じ枠 |

要求: `install:真偽` (既定は真)、`restart:真偽` (既定は真)。
根は `service-update`。単位は `operation.request` の `deploy` と同じで、`install` と `restart` は、要求が偽なら作らない。取り込み元はいつも `origin`。
checkout が `main` でなければ `main` へ移してから進める。仕事は `operation.request` と同じ列で行い、`federation_operations` に `service-update` として残る。
この名前を `operation.request` の `action` に書くことはできない。

拒否は 404 `not_found`、400 `invalid_body`、409 `use_excubitor_service_target`、409 `operation_busy`、409 `daily_update_active`。

| 入力・状況 | 期待結果 |
|---|---|
| 最新で、`restart: false` | 1 秒以内に `succeeded` |
| ビルドに 5 分 | 1 秒で `pending`、単位ごとに push |
| 未 commit の変更がある | `check` が `failed` (`dirty-worktree`)。何も変えない |

切り替え:

| 項目 | 内容 |
|---|---|
| 今の口 | 終わるまで答えない。`{ code, ok, steps: { step, ok, detail }[] }`。**どの失敗も 400**。毎日の更新の途中と、同じ checkout をほかの操作が使っている間も、`busy` の段を入れた 400 |
| 今の相手 | 画面、MCP (300 秒で諦める) |
| 変わること | `restart` に `build: never` を渡し、ビルドを一度にする |
| 並べて動かす間 | 画面と MCP が移るまで残す |

## daily-update.read

| 項目 | 内容 |
|---|---|
| 目的 | 画面が、毎日の更新の設定と結果を見せる |
| 口 | `GET /api/v1/daily-update` |
| 副作用 | なし |
| 使う相手 | `browser` |

要求は無し。成功は `settings:{ enabled:真偽, time:"HH:MM", timezone:文字列 }, runs:{ id, day, startedAt, finishedAt, status, events, recoveryPending:真偽 }[]` (新しい 30 件)。
固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 途中で止まった更新がある | その行の `recoveryPending` が真 |

## daily-update.save

| 項目 | 内容 |
|---|---|
| 目的 | 人が、毎日の更新の有無と時刻を決める |
| 口 | `PUT /api/v1/daily-update` |
| 副作用 | あり。設定の一行 |
| 使う相手 | `browser` |

要求: `enabled:真偽`、`time:"HH:MM"`、`timezone:IANA の名前`。全部必須で、ほかの項目は受けない。成功は `daily-update.read` と同じ。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_settings` | 0 | 形か値の誤り | 直す |
| 409 | `recovery_requires_attention` | 0 | 戻しきれていない更新がある | 先に `daily-update.recover` |

| 入力・状況 | 期待結果 |
|---|---|
| 知らない時間帯の名前 | 400。前の設定のまま |

## daily-update.recover

| 項目 | 内容 |
|---|---|
| 目的 | 人が、途中で止まった毎日の更新を、前の版へ戻す |
| 口 | `POST /api/v1/daily-update/runs/:id/recover`。チェーン (未実装) |
| 版 | 1 |
| 認証と認可 | 共通 |
| 副作用 | あり。checkout を前の commit に戻し、ビルドし、サービスを動かし直す |
| 使う相手 | `browser` |
| `waitMs` / `timeoutMs` | 1000 / 7200000。止める 90 秒、git 60 秒と submodule 780 秒、ビルド 1800 秒 × 2 (同じ checkout の 2 つまで)、起動と確認 600 秒の和 5130 秒より長くした |
| `retainMs` / `durable` / `cancel` | 3600000 / `true` / `none` |
| 同時に進める数 | 拠点で 1。ほかの操作とも一緒に動かさない |

要求は path の `id` だけ。

```text
daily-recover
├─ stop            その checkout の、動いていたサービス
├─ reset           after stop        前の commit へ
├─ build           after reset
├─ start           after build
└─ health-check    after start
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `stop` | - | 必須 | `services:コードの配列` | `stop-failed` (`partial`) | 自分 | 上限 90 秒 |
| `reset` | `stop` | 必須 | `gitHash` | `checkout-changed` (人の変更か、違う commit。`none`)、`reset-failed` (`partial`) | `git` | 上限 840 秒 |
| `build` | `reset` | 必須 | `exitCode, outputTail` | `build-failed` (`partial`) | 子プロセス | 上限 3600 秒 |
| `start` | `build` | 必須 | `services` | `spawn-failed` (`partial`) | 自分 | 上限 480 秒 |
| `health-check` | `start` | 必須 | `checkedAt` | `unhealthy` (`committed`)。起動したサービスは止める | 自分 | 上限 120 秒 |

深さ 2、単位 6。並列は無い。`data` は `id, gitHash`。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 409 | `recovery_unavailable_or_busy` | 0 | 戻す物が無い、ほかの操作が動いている | `daily-update.read` で確かめる |

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| `failed` で `recoveryPending` | `recover` | 前の版へ戻す | `failed` で、`recoveryPending` は偽 | `succeeded` | 二度目は 409 |
| 同じ | 途中の失敗 | 記録を残す | 変わらない | `failed` | 原因を直して、もう一度 |

| 入力・状況 | 期待結果 |
|---|---|
| サービスもビルドも無い checkout | 1 秒以内に `succeeded` |
| ビルドがある | 1 秒で `pending`、単位ごとに push |
| 人が checkout を変えていた | `reset` が `failed` (`checkout-changed`)。人の変更に触らない |

切り替え: 今は 202 `{ accepted: true }` を返し、結果は `daily-update.read` の行で読む。画面が移るまで残す。

## revisor-build.dispatch

| 項目 | 内容 |
|---|---|
| 目的 | Concordia が、保存済みの OS 別のビルドの依頼を、担当の拠点へ送らせる |
| 口 | チェーンは[サービス間の接続](service-link.md)の `0x0d10`。`POST /api/v1/revisor-builds/:id/dispatch` は「切り替え」の表のまま |
| 版 | 1 |
| 認証と認可 | 共通に加えて、中継を通らない loopback だけ (403 `loopback_required`) |
| 副作用 | あり。依頼と入力を相手の拠点へ送る。相手でビルドが走る。結果を Revisor に渡す |
| 使う相手 | `concordia` (TS 版) |
| `waitMs` | 1000 |
| `timeoutMs` | 依頼の `expires_at` まで。上限は 86400000 |
| `retainMs` / `durable` / `cancel` | 3600000 / `true` / `none` |
| 同時に進める数 | 4。同じ依頼は 1 |

要求は `ctx` と `requestId` (依頼の番号。HTTP では path の `id`) だけ。中身は Revisor と共有する folder の `requests/<id>.json` から読む。

```text
revisor-build
├─ submit          相手へ送り、終わるまで聞く。相手は revisor-build.remote.request
└─ ingest          after submit      結果を Revisor の照合へ渡す
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `submit` | - | 必須 | なし | `request-expired`、`macos-peer-unavailable` などの今の `reason` をハイフンに直したもの。5 分のあいだ答えが無ければ `unreachable` (`unknown`)。送り直さない。folder の中身の誤りは `build-request-or-input-missing`、`invalid-build-exchange-files` (不可)、`exchange-failed` (可) | 相手の `excubitor` | 依頼の期限まで |
| `ingest` | `submit` | 必須 | `classification` | `result-mismatch` (再試行不可)、`ingest-failed` (再試行可) | `revisor` の CLI | 上限 300 秒 |

`submit` が失敗したときの `effect` は、送った控え (`dispatch/<id>.json`) で決まる。一度も送っていなければ `none`、送った後に相手が失敗か断りを返せば `committed`、
送ったかもしれないのに終わりが分からなければ `unknown`。

深さは 2、単位は 3。並列は無い。相手には 5 秒ごとに聞く。相手のテストの失敗は `submit` の失敗にせず、結果として `ingest` へ渡す。
`data` は `operationId, verdict:{ classification, … }`。

チェーンの拒否は、`0x0d03` (番号の形)、`0x0d04` (権限)、`0x0d05` (同じ依頼が進んでいる)、`0x0d07` の `revisor_build_exchange_not_configured`。
次の表は HTTP の口のもの。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_build_request_id`、`invalid_build_exchange_files` | 0 | 番号か、folder の中身の誤り | 依頼を作り直す |
| 403 | `loopback_required` | 0 | 中継を通った | 同じ PC から呼ぶ |
| 404 | `unknown_action`、`build_request_or_input_missing` | 0 | 口の名前、依頼が無い | 確かめる |
| 503 | `revisor_build_exchange_not_configured` | 0 | 設定が無い | 設定する |
| 503 | `revisor_build_exchange_failed` | 1 | 読み書きの失敗 | ログを見る |

| 入力・状況 | 期待結果 |
|---|---|
| 相手が無効 | 1 秒以内に `submit` が `failed` |
| 途中で Excubitor が再起動 | 相手のビルドは続き、チェーンは `interrupted`。同じ依頼を新しい `chain` で出すと、送らずに結果を引き取る |
| 相手のビルドに 40 分 | 1 秒で `pending`。終わると `ingest` が走り、`succeeded` と `classification` |
| 送った後に応答が消える | 根は `failed`、`effect` は `unknown`。相手へは二度送らない |
| 依頼か入力のファイルが無い、中身が違う | まだ送っていなければ `submit` が `failed`、`effect` は `none` |
| 同じ依頼をもう一度 | 相手へは送らず、今の封筒 |

切り替え:

| 項目 | 内容 |
|---|---|
| 今の口 | `status` が `accepted` なら 202、ほかは 200。`status` は `accepted`、`pending`、`ingested`、`rejected`、`failed`、`unknown`。相手を 60 秒待つ |
| 今の相手 | Concordia の TS 版 (35 秒で諦める)。C++ 版の呼び出しは見つからない |
| 変わること | `reconcile` を繰り返さなくてよくなる |
| 並べて動かす間 | Concordia が移るまで残す |

## revisor-build.reconcile

`revisor-build.dispatch` と同じ形で、違うのは次だけ。

| 項目 | 内容 |
|---|---|
| 目的 | Concordia が、送った依頼の結果を引き取らせる |
| 口 | `POST /api/v1/revisor-builds/:id/reconcile`。チェーン (未実装) |
| `timeoutMs` | 362000。相手への問い合わせ 60 秒と `ingest` 300 秒に、2 秒を足した |

木は `submit` が `ask-peer` (相手の `revisor-build.remote.read`、上限 60 秒) に替わる。終わっていなければ、`ingest` を作らずに `succeeded` と `data.state: "running"` で終わる。
まだ送っていない依頼は `request-not-dispatched` で失敗し、送ることはしない。受け入れケースは、相手がまだ途中、終わって `ingest` まで進む (`pending` の後に push)、
相手に届かない (`ask-peer` が `failed`) の 3 つ。`dispatch` のチェーンが結果まで引き取るので、Concordia が移れば、この口は要らなくなる。

## revisor-build.remote.request

| 項目 | 内容 |
|---|---|
| 目的 | 本社の Excubitor が、この拠点の OS でのビルドと試験を頼む |
| 口 | `POST /api/v1/federation/operations/revisor-build` (17335)。チェーンは [`site.build.request`](service-link.md#sitebuildrequest) |
| 版 | 1 |
| 認証と認可 | [他拠点向けの口](federation.md)。`revisor-build` の許可。実行の直前にも確かめる |
| 副作用 | あり。入力を folder に置き、登録済みの試験を動かす |
| 使う相手 | `excubitor` (本社) |
| `waitMs` | 1000 |
| `timeoutMs` | 86400000。依頼の `expires_at` を過ぎたら `tests` が失敗する |
| `retainMs` / `durable` / `cancel` | 3600000 / `true` / `none`。ビルドの結果の folder はその後も残る |
| 同時に進める数 | [operation.request](#基本) と同じ枠。本文は 87MiB まで |

要求は `request` (依頼の全体)、`digest` (その SHA-256)、入力のファイル (合わせて 64MiB まで)。

```text
revisor-build-run
├─ authorize
└─ tests           after authorize
   └─ test  key=<試験の名前>    前の試験の後。依頼の並びの順
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `authorize` | - | 必須 | なし | `unauthorized` (再試行不可)、`authority-unavailable` (再試行可) | 本社と `cernere` | 上限 15 秒 |
| `tests` | `authorize` | 必須 | なし。結果は `revisor-build.remote.read` | `tests-not-run` (最後まで動かせなかった。`partial`) | `excubitor` | 依頼の期限まで |
| `test` | - (前の試験が終わってから足す) | 任意 | `name, exitCode` | `test-failed`、`test-timeout`、`not-run` | 子プロセス | 上限は登録の値。1 時間まで |

深さ 3、単位は `3 + 試験の数`。`unitLimit` に収まらない試験は木に出さない。試験は同じ folder を使うので並列にしない。試験の失敗は結果であり、根の失敗にしない。
ログの全体 (16MiB まで) は `trace` に入れず、`revisor-build.remote.read` で受け取る。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_macos_build_request`、`request_digest_mismatch`、`request_not_yet_valid`、`invalid_build_inputs` | 0 | 依頼の誤り | 依頼を作り直す |
| 403 | `operation_grant_required` | 0 | 許可が無い | 本社で許可を足す |
| 409 | `request_identity_conflict` | 0 | 同じ番号で中身が違う | 新しい番号で出す |
| 409 | `build_environment_mismatch`、`build_test_not_registered_on_site` | 0 | この拠点で動かせない | 拠点の登録を直す |
| 410 | `request_expired` | 0 | 期限切れ | 依頼を作り直す |
| 503 | `macos_executor_not_configured`、`macos_executor_unavailable` | 0 | 拠点の設定が無い、準備の失敗 | 拠点を直す |

| 入力・状況 | 期待結果 |
|---|---|
| 同じ依頼をもう一度 | 新しく動かさず、今の封筒 |
| 試験に 30 分 | 1 秒で `pending`、試験ごとに push |
| 試験の一つが失敗 | その `test` が `failed`、残りも動き、根は `succeeded` |

切り替え: 今は 202 と `operation` を返し、`revisor-build.remote.read` で読む。両方の拠点が新しくなるまで残す。

## revisor-build.remote.read

| 項目 | 内容 |
|---|---|
| 目的 | 本社の Excubitor が、頼んだビルドの状態と結果を受け取る |
| 口 | `GET /api/v1/federation/operations/revisor-build/:id` (17335)。`link` のある拠点の間では [`site.build.read`](service-link.md#sitebuildread) |
| 認証と認可 | [他拠点向けの口](federation.md)。監視の許可があり、頼んだ拠点であること |
| 副作用 | なし |
| 使う相手 | `excubitor` (本社) |

要求は path の `id`。成功は `operation` の要約と、終わっていれば `artifact:{ result, log }` (`log` は base64、元の大きさで 16MiB まで)。読取だけで、状態は変わらない。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 403 | `forbidden` | 0 | 監視の許可が無い | 本社で許可を足す |
| 404 | `not_found` | 0 | 記録が無い、別の拠点の依頼 | 確かめる |
| 503 | `build_result_unavailable` | 0 | 結果のファイルが読めない | 拠点を見る |

| 入力・状況 | 期待結果 |
|---|---|
| まだ動いている | `operation` だけ |
| 途中で本体が止まった | `operation.error` が `interrupted:` で始まる。結果が残っていれば `artifact` も返す |
