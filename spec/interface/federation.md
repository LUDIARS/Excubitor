---
title: 拠点の API
type: interface
service: excubitor
domain: federation
status: draft
---

# 拠点の API

ほかの拠点の Excubitor を登録し、その状態と担当サービスをまとめて読む口と、拠点どうしが使う口を定める。仕組みと理由は
[federation-mesh](../feature/federation-mesh.md) と [security-mesh-cr-auth](../feature/security-mesh-cr-auth.md) にある。
拠点への依頼 (`operations`) は [operations.md](operations.md) に書く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f に、枝 `native/api-1`〜`native/api-11` の直しを足したもの (2026-12-25、コードを読んだだけで、動かしていない)

## この文書の共通

- ほかの拠点の値は、60 秒ごとの巡回 (`federation.peer_poll_sec`) がメモリに置いたものを返す。読む口は、ほかの拠点へ聞かない。
  その場で聞くのは `federation.peer.test` だけ。
- 時刻はどれも epoch のミリ秒。

拠点の状態 (`status`、`link`) の語:

| 語 | 意味 |
|---|---|
| `pending` | まだ聞いていない |
| `up` | 答えが契約に合った |
| `unregistered` | 相手が 403 `peer_not_registered` を返した |
| `unauthorized` | ほかの 401・403、相手の 503 `mesh_security_unavailable` と `authority_unavailable`、または自分の認証の設定が足りない |
| `down` | 答えが無い、ほかの HTTP の番号、契約に合わない本文 |

## 拠点間の口の共通

`federation.health.read`、`federation.node.read`、`federation.vault-env.read`、`federation.git-bundle.read` と、
[operations.md](operations.md) の `/api/v1/federation/operations*` に共通する。

### 待ち受け

| 項目 | 拠点間リスナー | 本体 |
|---|---|---|
| 場所 | `EXCUBITOR_FEDERATION_LISTEN` のアドレス。port の既定は catalog の 17335 | 17332 |
| 接続元 | `EXCUBITOR_FEDERATION_ALLOW_CIDRS` の範囲だけ。外は 403 `forbidden` | [共通](common.md) |
| TLS | 証明書を設定したときだけ。片方だけの設定なら待ち受けない | 無し。そのため `cr-v1` は通らない |
| 接続 | 64 | 256 |
| 本文 | 64KiB。`operations/reauthorize` と `colab/jobs` は 4KiB。超えると 413 `Payload Too Large` (text) | 認証の後で同じ値を見て、413 `body_too_large` |
| 要求 ID、操作者 | 無い | 共通 |
| 知らない path | 404 `not_found` | 共通 |

### 認証

要求ごとに確かめる。署名は method、path と query、時刻、nonce、本文の SHA-256 を結び付ける。

| 方式 | 資格 | ヘッダー | 許すこと |
|---|---|---|---|
| `cr-v1` | `Authorization: Bearer` に Cernere が出した短い token (最長 60 秒)、Ed25519 の証明 | `x-excubitor-auth: cr-v1`、`-workload` (主体)、`-audience` (宛先)、`-ts`、`-nonce`、`-signature` | token の `grants` にある操作と資源だけ |
| `legacy-monitor` | Bearer に相手の mesh token、自分の mesh token を鍵にした HMAC-SHA256 | `x-excubitor-ts`、`-nonce`、`-signature`。`-node` は拠点の名前 | `GET` の health と node だけ。HEAD も断る |

- どちらの方式かは、ピアごとに設定ファイル (`EXCUBITOR_MESH_SECURITY_FILE`) で決まる。登録済みで有効なピアだけが通る。
- `cr-v1` では、受ける側が要求ごとに Cernere へ token を照会する。上限 5 秒。照会の結果は覚えない。
- 認証は受け付ける前に行い、チェーンの単位に数えない。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 401 | `signature_required`、`unsupported_auth_mode` | 0 | 署名、nonce、時刻が無いか形が違う | 送る側の設定を直す |
| 401 | `unauthorized` | 0 | Bearer が違う | 登録し直す |
| 401 | `stale_request` | 0 | 時刻のずれが 30 秒 (`legacy-monitor` は 5 分) を超えた | 時計を合わせる |
| 401 | `replayed_request` | 0 | 同じ nonce。nonce の記録が 100000 件で一杯のときも | 新しい nonce で出し直す |
| 401 | `workload_authentication_failed` | 0 | Cernere が、token を無効か失効と答えた | 新しい token を取る |
| 401 | `invalid_workload_proof` | 0 | 証明が合わない | 鍵を確かめる |
| 403 | `peer_not_registered` | 0 | 受ける側に登録が無い | 受ける側で登録する |
| 403 | `mesh_https_required` | 0 | `cr-v1` を TLS なしで受けた | リスナーに TLS を設定する |
| 403 | `legacy_monitor_only`、`forbidden` | 0 | 許されない操作 | grant を直す |
| 503 | `mesh_security_unavailable` | 0 | 受ける側の設定が無いか読めない | 受ける側で直す |
| 503 | `authority_unavailable` | 1 | Cernere から判定が返らない (届かない、時間切れ、5xx、408、429)。失効とは扱わない | 時間を置く |
| 503 | `replay_store_unavailable` | 1 | nonce を保存できない | 時間を置く |

### 呼ぶ側の待ち

呼ぶ側は `native/src/federation/mesh_client.cpp`。リダイレクトは失敗にする。`cr-v1` では、下の時間の前に、token の発行を
Cernere に頼む時間 (上限 5 秒) が別にかかる。

| 口 | 呼ぶ側の待ち | 受ける側の上限 | 照らした結果 |
|---|---|---|---|
| health | 5 秒 (`federation.peer_timeout_ms`)、応答 16MiB | 照会 5 秒とメモリの読み取り | 照会が遅いと `down` になりうる |
| vault/env | token の発行も合わせて 8 秒、16MiB | 照会 5 秒と自分の Vault | 照会と発行の両方が遅いと、控えを使う |
| git/bundle | 10 分、大きさは決めていない | 照会 5 秒、git が 5 分を最大 3 回、送る時間 | チェーンに移して合わせる |
| node | 呼ぶ側が見つからない | 照会 5 秒と DB | - |

## federation.peer.list

| 項目 | 内容 |
|---|---|
| 目的 | 登録した拠点の一覧を読む |
| 口 | `GET /api/v1/peers` |
| 副作用 | なし |
| 使う相手 | `browser` (拠点、Vault)、`concordia`、AI のセッション |

要求は無し。成功の本文は `peers` の配列で、名前の順。

| 項目 | 型 | 内容 |
|---|---|---|
| `id`、`name`、`base_url` | 文字列 | `base_url` の末尾の `/` は落としてある |
| `token_hint`、`cf_secret_hint` | 文字列 (後者は null も) | 末尾 4 文字だけ。値は返さない |
| `cf_access_id` | 文字列か null | |
| `enabled` | 真偽 | |
| `last_ok_at`、`last_error` | 整数か null、文字列か null | 最後の巡回か test の結果 |
| `created_at`、`updated_at` | 整数 | 巡回の結果を書いたときも `updated_at` が進む |

固有のエラーは無い。読取だけで、状態は変わらない。

Concordia は `id` (1〜200 文字)、`name` (空白を除いて 1〜200 文字)、`enabled` だけを読む。256 件を超えると全体を断る。

| 入力・状況 | 期待結果 |
|---|---|
| 登録が無い | `{"peers":[]}` |

## federation.peer.add

| 項目 | 内容 |
|---|---|
| 目的 | ほかの拠点を登録する |
| 口 | `POST /api/v1/peers` |
| 副作用 | あり。DB に一行足す。token と Access の secret は暗号化して置く |
| 使う相手 | `browser` |

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `name` | 文字列 | 必須 | 1 文字以上 |
| `base_url` | URL | 必須 | `cr-v1` のピアは `https:` でないと呼べない (登録はできる) |
| `token` | 文字列 | 必須 | 1 文字以上。相手の mesh token |
| `cf_access_id`、`cf_access_secret` | 文字列 | 任意 | |
| `enabled` | 真偽 | 任意 | 既定は `true` |

成功は 201 で `ok:true, peer` (`peer.list` の一つ)。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_body` | 0 | 表に合わない。`detail` に項目ごとの理由 | 直す |
| 409 | `peer_exists` | 0 | 同じ `base_url` (末尾の `/` を除く) の登録がある | 一覧を読み、`peer.update` で直す |

応答を受け取れなかったら、一覧を読んでから決める。同じ要求をもう一度送っても、二つ目はできない。

| 入力・状況 | 期待結果 |
|---|---|
| 正しい要求 | 201。次の巡回 (60 秒以内) まで `pending` |
| 同じ `base_url` を二度登録 | 二度目は 409。名前が違っても同じ |

## federation.peer.update

| 項目 | 内容 |
|---|---|
| 目的 | 登録を直す、止める、戻す |
| 口 | `PATCH /api/v1/peers/:id` |
| 副作用 | あり。DB の行を書き換え、認証に使う控えもすぐに読み直す |
| 使う相手 | `browser` (有効・無効の切り替え) |

要求の項目は `peer.add` と同じで、全部任意。送った項目だけを変える。`cf_access_secret` を空文字にすると消す。
成功は 200 で `ok:true, peer`。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_body` | 0 | `peer.add` と同じ | 直す |
| 404 | `not_found` | 0 | `id` が無い | 一覧を読み直す |
| 409 | `peer_exists` | 0 | 新しい `base_url` が、ほかのピアのもの | 一覧を読む |

同じ要求をもう一度送ってよい。

| 入力・状況 | 期待結果 |
|---|---|
| `{"enabled":false}` | そのピアからの要求は、すぐに断る。拠点の表からも消える |
| `{}` | 200。`updated_at` だけが進む |

## federation.peer.remove

| 項目 | 内容 |
|---|---|
| 目的 | 登録を消す |
| 口 | `DELETE /api/v1/peers/:id` |
| 副作用 | あり。DB の行を消す。戻せない |
| 使う相手 | `browser` |

要求は無し。本文が無くても `content-type: application/json` が要る (共通)。成功は 200 で `ok:true`。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `not_found` | 0 | `id` が無い、または消した後 | そのままでよい |

| 入力・状況 | 期待結果 |
|---|---|
| ある `id` | 200。そのピアからの要求は、すぐに断る |
| `content-type` なし | 415 `json_required` |

## federation.peer.test

### 基本

| 項目 | 内容 |
|---|---|
| 目的 | 画面で、その拠点に今つながるかを確かめる |
| 口 | `POST /api/v1/peers/:id/test`。チェーン (運び方は未確定) |
| 版 | 1。項目の追加は互換 |
| 認証と認可 | 共通 |
| 副作用 | あり。巡回の控えと、登録の `last_ok_at`・`last_error` を書き換える |
| 使う相手 | `browser` |
| `waitMs` | 1000 |
| `timeoutMs` | 11000。token の発行 5 秒と、health の待ち 5 秒 (`federation.peer_timeout_ms` の既定) に、記録の 1 秒を足した |
| `retainMs` | 3600000 |
| `durable` | `true` |
| `cancel` | `none` |
| 同時に進める数 | 拠点ごとに 1。超えたら `CHAIN_BUSY` |

### 要求

`id:文字列` だけ。必須。登録済みのピア。

### チェーンの形

```text
peer-test
└─ peer-health     token を取り、相手の health を一度読む
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `peer-health` | - | 任意 | `node:文字列, latencyMs:整数` | `unreachable` (再試行可)、`unauthorized`、`unregistered`、`incompatible-payload` (どれも再試行不可) | `cernere` の token の発行と、相手の `federation.health.read` | 未確認。上限 10 秒 |

- 深さ 2、単位 2。並列は無い。
- つながらないことは、この API の答えの一つである。だから `peer-health` は任意とし、失敗しても根は `succeeded` になる。
- 相手の health は短く終わるので、相手の木は付けない。

### 応答とエラー

成功の `data`:

| 項目 | 型 | 内容 |
|---|---|---|
| `ok` | 真偽 | つながって、答えが契約に合った |
| `link` | 文字列 | [状態の語](#この文書の共通) |
| `status` | 整数か null | 相手の HTTP の番号 |
| `latency_ms` | 整数か null | |
| `error` | 文字列か null | |
| `node` | 文字列か null | 相手が名乗った名前 |

`pending` の間は入れない。

| `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|
| `not_found` (404) | 0 | `id` が無い | 一覧を読み直す |

### 状態と受け入れケース

固有の状態は無い。受付、読み直し、取消、期限は
[ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作)に従う。

| 入力・状況 | 期待結果 |
|---|---|
| 相手がすぐに答える | `succeeded` の応答一つ。`link` は `up` |
| 相手が 3 秒かかる | 1 秒で `pending`。続きで `succeeded`、`link` は `up` |
| 相手が動いていない | `peer-health` は `failed` か `timed_out`。根は `succeeded`、`ok` は `false`、`link` は `down` |
| 相手に登録されていない | 根は `succeeded`、`link` は `unregistered` |

### 切り替え

| 項目 | 内容 |
|---|---|
| 今の口 | 同じ。終わるまで答えず、最長で約 10 秒。つながらなくても HTTP 200 で `ok:false` |
| 今の相手 | 画面 (`frontend/src/lib/api.ts` の `testPeer`)。結果の本文は使わず、一覧を読み直す |
| 変わること | 1 秒で受付が返る |
| 並べて動かす間 | 画面を替えるまで残す |

## federation.self.read

| 項目 | 内容 |
|---|---|
| 目的 | ほかの拠点へ登録するときに伝える、自分の名前と URL を読む |
| 口 | `GET /api/v1/federation/self` |
| 副作用 | なし |
| 使う相手 | `browser` |

要求は無し。成功の本文:

| 項目 | 型 | 内容 |
|---|---|---|
| `node` | 文字列 | 拠点の名前 |
| `token_command` | 文字列 | token を取り出すコマンド。token は返さない |
| `listener` | `{ enabled:真偽, listening:文字列[], error:文字列か null }` | 拠点間リスナー |
| `mesh_base_urls` | 文字列の配列 | `http://<host:port>`。リスナーが TLS で待つときは `https://` |
| `mesh_auth` | `{ mode, legacy_monitor_peers, enabled_at, reason, warning }` | `mode` は `cr-v1`、`legacy-monitor-migration`、`unconfigured`、`invalid` |

固有のエラーは無い。設定が読めないことは `mesh_auth.mode` で伝える。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| リスナーの設定が無い | `listener.enabled:false`、`mesh_base_urls:[]` |

## federation.mesh.read

| 項目 | 内容 |
|---|---|
| 目的 | 拠点、拠点どうしのつながり、サービスごとの担当を一度に読む |
| 口 | `GET /api/v1/federation/mesh` |
| 副作用 | なし |
| 使う相手 | `browser`、`concordia`、AI のセッション |

要求は無し。成功の本文は `generated_at, self, stale_after_ms` と、次の 3 つの配列。

| 項目 | 主な項目 |
|---|---|
| `nodes` | `node, peer_id, is_self, status, stale, checked_at, last_ok_at, latency_ms, error, scan_completed_at, services_total, covered_total, covered_down, node_info, host, operations`。先頭が自分で、`peer_id` は null |
| `links` | `from, node, status, latency_ms, checked_at, last_ok_at, error, reported_by, stale`。向きごとに一行 |
| `coverage` | `code, name, project_code, repository, server_install_candidate, nodes:{ node, kind, covered, source, health, checked_at, stale }[], managed_by, issues`。`issues` は `duplicate_managed`、`uncovered`、`down` |

- `stale` は、**相手の答えを自分が受け取った時刻**から `stale_after_ms` (既定 180000) を過ぎたかどうか。
- `node` の名前は相手が名乗ったもので、重なりを調べない。

固有のエラーは無い。読取だけで、状態は変わらない。

Concordia は 8 秒待ち、8MiB まで読む。読む形と違う点:

| Concordia の読み方 | 合わないとき |
|---|---|
| `nodes[].node` は重ならない | 表の全体を断る (`ambiguous_site_identity`) |
| `peer_id` が、続けて読む `GET /api/v1/peers` で有効 | 表の全体を断る。2 つの読み取りの間に止めたときも (`registered_site_unavailable`) |
| 担当しているサービスは、拠点の合計で 1000 まで | 表の全体を断る (`service_status_too_large`) |
| 古いかどうかは、`stale` に加えて `scan_completed_at` (相手の時計) でも見る | 相手の時計が進んでいると、Excubitor の画面では新しいのに古いと出る |

項目の名前と型は一致している。

| 入力・状況 | 期待結果 |
|---|---|
| ある拠点に届かなくなった | `status` は `down`。最後に受け取った担当の行は残り、時間が過ぎると `stale` になる |
| まだ巡回していない | `status` は `pending`、件数は 0 |

## federation.coverage.list

| 項目 | 内容 |
|---|---|
| 目的 | この拠点が担当するサービスと死活を読む |
| 口 | `GET /api/v1/federation/coverage` |
| 副作用 | なし |
| 使う相手 | AI のセッション |

要求は無し。成功の本文は `node, scan, services`。`services` の形は `federation.health.read` と同じ。
固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 起動してすぐ | `health.state` は `unknown`、`scan` の中は null |

## federation.coverage.update

| 項目 | 内容 |
|---|---|
| 目的 | この拠点の担当を、catalog と違うものにする |
| 口 | `PUT /api/v1/federation/coverage/:code` |
| 副作用 | あり。この拠点の DB の上書きを足すか消す。サービスの起動と停止はしない |
| 使う相手 | `browser`、AI のセッション |

要求は `covered` だけ。必須で、`true` は担当、`false` は担当外、`null` は catalog に戻す。
成功は 200 で `ok:true, code, covered`。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_body` | 0 | `covered` が無い、型が違う | 直す |
| 404 | `not_found` | 0 | catalog に無い | 一覧を読み直す |

同じ要求をもう一度送ってよい。

| 入力・状況 | 期待結果 |
|---|---|
| `{"covered":null}` | 上書きが消え、`source` は `catalog` に戻る |

## federation.service.list

| 項目 | 内容 |
|---|---|
| 目的 | 自分と、ほかの拠点のサービスの一覧をまとめて読む。`federation.mesh.read` より前からある形 |
| 口 | `GET /api/v1/federation/services` |
| 副作用 | なし |
| 使う相手 | AI のセッション。画面には関数だけがあり、呼ぶ所は見つからない |

要求は無し。成功の本文は `local` と `peers` (配列)。どちらも `peer_id, name, base_url, ok, error, node, summary, services, host` を持ち、
`peers` の行には `status, checked_at, stale` もある。`services` の行は `code, name, state, port, git_branch` で、`peers` には
`covered, kind` もある。

固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 届かない拠点がある | HTTP 200。その行は `ok:false` で、最後に受け取った一覧が残る |

## overview.read

| 項目 | 内容 |
|---|---|
| 目的 | 最初の画面の、拠点とサービスの信号を読む |
| 口 | `GET /api/v1/overview` |
| 副作用 | なし |
| 使う相手 | `browser` (10 秒ごと)、`excubitor-remote-mcp` |

要求は無し。10 秒ごとに作り直す控えを返す。画面の決まりは [service-overview](../feature/service-overview.md) にある。

| 項目 | 型 | 内容 |
|---|---|---|
| `generated_at`、`stale_after_ms` | 整数 | `stale_after_ms` は自分の拠点に使う値。90 秒と、死活確認の間隔の 3 倍の大きい方 |
| `sites` | 配列 | `id, name, local, connected, stale, checked_at, services`。自分の `id` は `local` |
| `sites[].services` | 配列 | `code, name, state, observed, startup, versions, components`。`state` は `up`、`partial`、`down` |
| `sites[].services[].components` | 配列 | `project, code, name, state, observed, checked_at, version, startup, subdomain, frontend_url, disabled` |

ほかの拠点の `stale` は、相手の時計の `scan.completed_at` から 180 秒で決まり、`federation.mesh.read` と違う。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 503 | `snapshot_pending` | 1 | 起動してすぐで、まだ作っていない | 少し待つ |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 死活を見る設定の無いサービス | `state` は `down`、`observed` は `false` |

## federation.health.read

| 項目 | 内容 |
|---|---|
| 目的 | ほかの拠点が、この拠点の状態を読む |
| 口 | `GET /api/v1/federation/health` |
| 認証と認可 | [拠点間](#拠点間の口の共通)。`monitor` の許可 |
| 副作用 | なし (nonce の記録だけ) |
| 使う相手 | `excubitor` (ほかの拠点の巡回と test) |

要求は無し。10 秒ごとに作る控えを、そのまま返す。`schema` は 2。

| 項目 | 内容 |
|---|---|
| `schema`、`node`、`generated_at` | 版、名前、作った時刻 |
| `scan` | `started_at, completed_at, duration_ms, interval_ms`。まだなら null |
| `summary` | `service, services_total, up, down, unknown, open_errors` |
| `host` | 最後に計った機械の値。無ければ null |
| `services` | `code, name, project_code, kind, covered, source, repository, server_install_candidate, startup, state, port, git_branch, health:{ state, reason, detail, checked_at, reported_version }` |
| `links` | この拠点から見た、ほかの拠点の状態 |
| `node_info` | Excubitor の版、OS、リスナー、件数、`update_source` |
| `operations` | 最近の依頼 20 件 |
| `alerts` | 資源の警告。受ける側は 64 件まで |

受ける側は `schema` の番号と全項目の型を確かめ、違えば `down` にする。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 503 | `snapshot_pending` | 1 | まだ控えが無い | 次の巡回を待つ |

ほかは[拠点間の error](#認証)。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 登録済みのピア | 200。新しく集めずに控えを返す |
| `schema` の番号が違う相手 | 呼んだ側で `down`。両方を同じ版にするよう `error` に出る |

## federation.node.read

| 項目 | 内容 |
|---|---|
| 目的 | この拠点のサービスの一覧だけを読む。古い形 |
| 口 | `GET /api/v1/federation/node` |
| 認証と認可 | [拠点間](#拠点間の口の共通)。`monitor` の許可 |
| 副作用 | なし (nonce の記録だけ) |
| 使う相手 | 見つからない |

要求は無し。成功の本文は `node, summary, services:{ code, name, state, port, git_branch }[], host`。その場で DB を読む。
error は[拠点間の error](#認証)だけ。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 登録済みのピア | 200 |

## federation.vault-env.read

| 項目 | 内容 |
|---|---|
| 目的 | ほかの拠点が、サービスを起動するときに、許された環境変数の値を受け取る |
| 口 | `POST /api/v1/federation/vault/env` |
| 認証と認可 | [拠点間](#拠点間の口の共通)の `cr-v1` だけ。`vault` と `service:<code>` の許可。返すのは許可の `keys` にある名前だけ |
| 副作用 | なし。渡した名前を記録に残す (値は残さない) |
| 使う相手 | `excubitor` (取得元に本社を指定した拠点。[vault](../feature/vault.md)) |

要求は `service:文字列` (必須、1〜128 文字)。

| 項目 | 型 | 内容 |
|---|---|---|
| `env` | 文字列の map | 名前と**値そのもの** |
| `visibility` | 文字列の map | 名前ごとに `secret` か `shared` |
| `missing` | 文字列の配列 | 許されているが、登録が無い名前 |

| HTTP | `error` | `retryable` | 条件 | 復旧 | 呼ぶ側の扱い |
|---|---|---|---|---|---|
| 400 | `invalid_body` | 0 | `service` が無い、長い | 直す | 起動を止める |
| 401、403 | 拠点間の error、`vault_grant_required`、`vault_grant_expired` | 0 | 資格か許可が無い | 許可を直す | 失効とみなし、控えを使わずに起動を止める |
| 404 | `not_bound` | 0 | このサービスに登録が無い | - | 変数なしで進む |
| 5xx、答えなし | - | 1 | 一時の障害 | 待つ | 控えがあれば、それで起動する |

読取だけで、状態は変わらない。同じ要求は、新しい nonce でもう一度送ってよい。

| 入力・状況 | 期待結果 |
|---|---|
| 許可が 2 つの名前で、登録が 3 つ | 許された 2 つだけ |
| 受ける側が Cernere に届かない | 503 `authority_unavailable`。呼ぶ側は一時の障害とみなし、控えがあれば、それで起動する |

## federation.git-bundle.read

### 基本

| 項目 | 内容 |
|---|---|
| 目的 | 外へ出られない拠点が、repo の `main` を受け取る |
| 口 | `GET /api/v1/federation/git/bundle`。チェーン (運び方は未確定) |
| 版 | 1 |
| 認証と認可 | [拠点間](#拠点間の口の共通)の `cr-v1` だけ。`bundle` と `repository:<owner/name>` の許可 |
| 副作用 | なし。一時フォルダにファイルを作り、送り終えたら消す |
| 使う相手 | `excubitor` (取得元が `mesh` の拠点の update、deploy、bootstrap) |
| `waitMs` | 1000 |
| `timeoutMs` | 910000。git の 1 回の上限 5 分を 3 回と、照会や準備の 10 秒 |
| `retainMs` | 3600000 |
| `durable` | `false`。副作用が無いので、消えたらやり直せる |
| `cancel` | `cooperative`。今は git を途中で止めない |
| 同時に進める数 | repo ごとに 1。超えたら `CHAIN_BUSY` |

### 要求

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `repo` | 文字列 | 必須 | `owner/name` |
| `have` | 文字列 | 任意 | 相手が持つ commit。渡すと差分だけになる。今の呼ぶ側は渡さない (承認が全量の bundle の SHA-256 だから) |

### チェーンの形

```text
git-bundle
├─ find-main                      checkout と main の commit を探す
└─ create-bundle   after find-main   bundle を作る
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `find-main` | - | 必須 | `main:commit, upToDate:真偽` | `repository-not-found`、`main-not-found` (再試行不可) | 自分 (git) | 未確認。上限 300 秒 |
| `create-bundle` | `find-main` | 必須 | `ref:Id, bytes:整数, sha256:文字列` | `git-failed` (再試行可) | 自分 (git) | 未確認。上限 600 秒 |

- 深さ 2、単位 3。並列は無い。`upToDate` なら `create-bundle` を足さずに終える。
- どの単位も残る副作用は無い。
- `sha256` は途中の確認に使う。取り込んでよいかは、受け取る側の承認済みの値で決める。

### 応答とエラー

成功の `data` は `upToDate:真偽, main:commit, ref:Id か null, bytes, sha256`。中身は大きいので封筒に入れず、`ref` で別に受け取る。
**受け取り方は未確定。** `pending` の間は `data` を入れない。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_repo`、`invalid_have` | 0 | 形の誤り | 直す |
| 403 | `bundle_grant_required` | 0 | 許可が無い | 許可を足す |

ほかは[拠点間の error](#認証)。根の失敗は `child-failed`。

### 状態と受け入れケース

固有の状態は無い。

| 入力・状況 | 期待結果 |
|---|---|
| 小さい repo で、1 秒以内に作れる | `succeeded` の応答一つ |
| 作るのに 3 分かかる | 1 秒で `pending`。`create-bundle` が終わると `ref` が届く |
| `have` が今の `main` と同じ | `succeeded`、`upToDate:true`、`ref` は null |
| git が失敗する | `create-bundle` が `failed`、根は `child-failed`。やり直してよい |
| 作る間に、受け付けたときの token の期限が切れる | 仕事は続く。中身を受け取るときに、新しい資格を確かめる |

### 切り替え

| 項目 | 内容 |
|---|---|
| 今の口 | 同じ。作り終わるまで答えず、200 `application/octet-stream` で全体を流す。新しいものが無ければ 204。repo か `main` が無ければ 404、git の失敗は 500 で `error` に文。作る間に token の期限が切れると 403 `bundle_grant_expired` |
| 今の相手 | `native/src/federation/mesh_client.cpp` の `bundle`。10 分待つ |
| 変わること | 作るのに 60 秒を超える repo でも渡せる。待ちが途中で見える |
| 並べて動かす間 | 全部の拠点が新しい口を使うまで残す。拠点ごとに版が違うので、最後の拠点の更新を確かめてから消す |
