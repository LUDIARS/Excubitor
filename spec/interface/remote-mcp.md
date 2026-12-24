---
title: リモート MCP の API
type: interface
service: excubitor
domain: mcp-server
status: draft
---

# リモート MCP の API

claude.ai (Duet) が本人の代わりに Excubitor を操作する、OAuth 付きの MCP の口を定める。Excubitor とは別のプロセス
`excubitor-remote-mcp` が `127.0.0.1:17337` で答える。設計の理由と公開の手順は
[remote-mcp-duet](../feature/remote-mcp-duet.md) にある。
17332 の口ではないので、[共通の決まり](common.md) の Host・Origin の確認、操作者、要求 ID、中継は当てはまらない。下の表だけを使う。

確かめた版: e31a69f (2026-12-25、コードを読んだだけで、動かしていない)

catalog の起動コマンドは、この版でも TS 版 (`dist/remote-mcp/main.js`) を指す。本書は C++ 版の契約で、TS 版とは
[ツール](#ツールの表)と `/api/health` が違う。

## この文書の共通

| 項目 | 内容 |
|---|---|
| 待ち受け | `127.0.0.1` だけ。port は `EXCUBITOR_REMOTE_MCP_PORT`。外からは cloudflared と公開の入口 (17336) を通る |
| 接続と待ち | 接続 64、要求の頭 64KiB (431)、読み取りの待ち 65 秒。応答の期限は無い |
| 本文の上限 | 2MiB を超えると 413 `Payload Too Large` (text)。1MiB を超えると、どの path でも 413 の JSON-RPC の error |
| 回数の上限 | プロセス全体で 1 分ごとに、`read` 60、`control` 10、`spawn` 3、`oauth` 30。設定で変えられる |
| 停止スイッチ | CLI `excubitor-remote-mcp disable` で、OAuth の同意と token の発行、`/mcp` が 503 になる。取り消しと死活は止まらない |
| 知らない path | 404 `{"error":"not_found"}` |
| 例外 | 500 `Internal Server Error` (text) |
| 監査 | 本人の email、ツール、結果を 1 行ずつ記録する。依頼文は長さと SHA-256 だけ |

- HEAD は GET と同じに扱う。

## remote-mcp.health.read

| 項目 | 内容 |
|---|---|
| 目的 | Excubitor の監視が、プロセスの生存を確かめる |
| 口 | `GET /health` |
| 認証と認可 | なし。公開の入口を通っても答える |
| 副作用 | なし |
| 使う相手 | `excubitor` (catalog の死活確認) |

要求は無し。成功の本文は `ok:true, service:"excubitor-remote-mcp", started_at:ISO8601`。固有のエラーは無い。
読取だけで、状態は変わらない。DB も停止スイッチも見ない。

| 入力・状況 | 期待結果 |
|---|---|
| 停止スイッチが入っている | 200。止まっていることは分からない |

## remote-mcp.liveness.read

| 項目 | 内容 |
|---|---|
| 目的 | 同じ PC の相手が、動いている版を確かめる |
| 口 | `GET /api/health` |
| 認証と認可 | なし。`cf-connecting-ip` か `cf-ray` が付いた要求 (公開の入口から来たもの) には 404 |
| 副作用 | なし |
| 使う相手 | 見つからない |

要求は無し。成功の本文は `ok:true, service:"excubitor-remote-mcp", version:文字列`。版は `EXCUBITOR_SERVICE_VERSION` から取る。
読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 公開の入口を通した要求 | 404 `not_found` |

## remote-mcp.resource-metadata.read

| 項目 | 内容 |
|---|---|
| 目的 | MCP のクライアントが、認可サーバの場所を知る (RFC 9728) |
| 口 | `GET /.well-known/oauth-protected-resource`、`GET /.well-known/oauth-protected-resource/mcp` |
| 認証と認可 | なし |
| 副作用 | なし |
| 使う相手 | `claude.ai` |

要求は無し。成功の本文:

| 項目 | 型 | 内容 |
|---|---|---|
| `resource` | URL | `<public_base_url>/mcp`。token の宛先と同じ |
| `authorization_servers` | URL の配列 | `public_base_url` 一つ |
| `scopes_supported` | 文字列の配列 | `excubitor.read`、`excubitor.control`、`excubitor.spawn` |
| `bearer_methods_supported` | 文字列の配列 | `header` |
| `resource_name` | 文字列 | 表示名 |

固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 停止スイッチが入っている | 200。設定の値をそのまま返す |

## remote-mcp.server-metadata.read

| 項目 | 内容 |
|---|---|
| 目的 | MCP のクライアントが、OAuth の口と対応する方式を知る (RFC 8414) |
| 口 | `GET /.well-known/oauth-authorization-server` |
| 認証と認可 | なし |
| 副作用 | なし |
| 使う相手 | `claude.ai` |

要求は無し。成功の本文は `issuer`、`authorization_endpoint`、`token_endpoint`、`revocation_endpoint`、`scopes_supported` と、
次の対応表。

| 項目 | 値 |
|---|---|
| `response_types_supported` | `code` |
| `grant_types_supported` | `authorization_code`、`refresh_token` |
| `code_challenge_methods_supported` | `S256` |
| `token_endpoint_auth_methods_supported`、`revocation_endpoint_auth_methods_supported` | `client_secret_basic`、`client_secret_post` |
| `client_id_metadata_document_supported` | `false`。動的な登録も無い |

固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 登録の口を探す | `registration_endpoint` は無い。client は事前に登録した一つだけ |

## remote-mcp.authorize.open

| 項目 | 内容 |
|---|---|
| 目的 | 本人のブラウザに、アクセスを許すかを聞く画面を出す |
| 口 | `GET /oauth/authorize` |
| 認証と認可 | Cloudflare Access の JWT (`cf-access-jwt-assertion`) を検証し、email が許可リストにあること。検証の鍵を取り直すときは最長 5 秒待つ |
| 副作用 | あり。同意待ちを一つ、メモリに置く (10 分、最大 32。あふれたら古い方から捨てる) |
| 使う相手 | `browser` (claude.ai が開く) |

要求 (query):

| 項目 | 必須 | 値域 |
|---|---|---|
| `client_id` | 必須 | 設定の一つと一致 |
| `redirect_uri` | 必須 | 登録済みのどれかと完全一致 |
| `response_type` | 必須 | `code` |
| `code_challenge`、`code_challenge_method` | 必須 | 43 文字の base64url、`S256` |
| `scope` | 任意 | 空白区切り。省くと 3 つ全部 |
| `state` | 任意 | そのまま返す |
| `resource` | 任意 | あれば `<public_base_url>/mcp` と一致 |

成功は 200 の HTML。error は、`redirect_uri` を確かめられたかどうかで形が違う。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 (HTML) | - | 0 | 登録されていない client か `redirect_uri` | 登録を直す |
| 403 (HTML) | - | 0 | Access の JWT が無い、検証できない、許可した email でない | Access から入り直す |
| 429 (HTML) | - | 1 | `oauth` の回数の上限 | 1 分待つ |
| 503 (HTML) | - | 0 | 停止スイッチ | 管理者が戻す |
| 302 | `unsupported_response_type`、`invalid_request`、`invalid_scope`、`invalid_target` | 0 | 要求の誤り。`redirect_uri` に `error`、`error_description`、`state` を付ける | 要求を直す |

| 入力・状況 | 期待結果 |
|---|---|
| 正しい要求 | email、接続先、scope を示す画面。`request_id` を隠した form が入る |
| 知らない `redirect_uri` | 400 の画面。そこへは送らない |

## remote-mcp.authorize.decide

| 項目 | 内容 |
|---|---|
| 目的 | 本人が、画面で許可か拒否を押す |
| 口 | `POST /oauth/authorize` |
| 認証と認可 | Access の JWT。画面を見せた email と同じであること |
| 副作用 | あり。許可なら認可 code を一つ発行する (SHA-256 で DB に置く。60 秒、1 回限り) |
| 使う相手 | `browser` |

要求 (form): `request_id` 必須、`decision` は `approve` だけが許可で、ほかは拒否になる。
成功は 302。`redirect_uri` に `code`、`state`、`iss` を付ける。拒否は `error=access_denied`。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 (HTML) | - | 0 | `request_id` が無い、使い済み、10 分を過ぎた、email が違う | 最初からやり直す |
| 403、503 (HTML) | - | 0 | `authorize.open` と同じ | 同じ |

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| 同意待ち | `approve` | 同意待ちを消し、code を発行 | 発行済みの code | 302 `code` | 二度目は 400 |
| 同意待ち | それ以外の `decision` | 同意待ちを消す | 終わり | 302 `access_denied` | 最初から |
| 同意待ち | 10 分経過、または再起動 | 消える | 無し | 400 | 最初から |

| 入力・状況 | 期待結果 |
|---|---|
| 許可を二度押す | 二度目は 400。code は一つ |

## remote-mcp.token.issue

| 項目 | 内容 |
|---|---|
| 目的 | claude.ai が code を token に替え、期限の前に取り直す |
| 口 | `POST /oauth/token` |
| 認証と認可 | client の資格。Basic か、form の `client_id` と `client_secret` |
| 副作用 | あり。access token と refresh token を発行する (どちらも SHA-256 で DB に置く) |
| 使う相手 | `claude.ai` |

要求 (`application/x-www-form-urlencoded`):

| 項目 | 必須 | 値域 |
|---|---|---|
| `grant_type` | 必須 | `authorization_code`、`refresh_token` |
| `code`、`redirect_uri`、`code_verifier` | `authorization_code` のとき必須 | `code_verifier` は 43〜128 文字 |
| `refresh_token` | `refresh_token` のとき必須 | 最後に受け取ったもの |
| `resource` | 任意 | あれば `<public_base_url>/mcp` と一致 |

成功の本文は `access_token, token_type:"Bearer", expires_in:秒, refresh_token, scope`。期限の既定は access 600 秒、refresh 30 日。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_request` | 0 | form でない | 直す |
| 400 | `invalid_grant` | 0 | code か refresh token が無効、期限切れ、使い済み、PKCE の不一致 | 同意からやり直す |
| 400 | `invalid_target`、`unsupported_grant_type` | 0 | 要求の誤り | 直す |
| 401 | `invalid_client` | 0 | client の資格が違う | 設定を直す |
| 429 | `slow_down` | 1 | `oauth` の回数の上限 | 1 分待つ |
| 503 | `temporarily_unavailable` | 0 | 停止スイッチ | 管理者が戻す |

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| 発行済みの code | 引き換え | code を使い済みにしてから、宛先と PKCE を見る | token の系列が一つできる | 200 か `invalid_grant` | 合わなくても code は使い済み。最初から |
| 有効な refresh token | 取り直し | 使い済みにし、系列の access token を失効させ、新しい組を発行 | 新しい組だけが有効 | 200 | 下を見る |
| 使い済みの refresh token | もう一度送る | 系列の全部を失効させる | 失効 | `invalid_grant` | 同意からやり直す |

**取り直しの応答を受け取れなかった client が、同じ refresh token を送り直すと、系列の全部が失効する。** 再送してよい要求ではない。

| 入力・状況 | 期待結果 |
|---|---|
| 正しい code と verifier | 200。`scope` は同意したもの |
| 同じ code をもう一度 | `invalid_grant`。先に出した token は失効しない |

## remote-mcp.token.revoke

| 項目 | 内容 |
|---|---|
| 目的 | client が接続を終える (RFC 7009) |
| 口 | `POST /oauth/revoke` |
| 認証と認可 | client の資格。`token.issue` と同じ |
| 副作用 | あり。渡した token の系列を全部失効させる |
| 使う相手 | `claude.ai` (使うかどうかは未確認) |

要求 (form) は `token` 必須。成功は 200 で本文は空。知らない token でも 200。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_request` | 0 | form でない | 直す |
| 401 | `invalid_client` | 0 | client の資格が違う | 直す |
| 429 | `slow_down` | 1 | `oauth` の回数の上限 | 1 分待つ |

| 入力・状況 | 期待結果 |
|---|---|
| 停止スイッチが入っている | 200。失効は止めない |
| 同じ token をもう一度 | 200。変化なし |

## remote-mcp.call

| 項目 | 内容 |
|---|---|
| 目的 | claude.ai が、許されたツールを呼ぶ |
| 口 | `POST /mcp`。`GET` と `DELETE` は 405 (`Allow: POST`) |
| 答え方 | 呼ぶツールに従う。応答は SSE で、15 秒ごとに `: keepalive` |
| 認証と認可 | `Authorization: Bearer <access token>`。宛先が `<public_base_url>/mcp` であること。query の token は受けない。`Origin` があれば断る |
| 副作用 | 呼ぶツールに従う |
| 使う相手 | `claude.ai` |

要求と応答の形、版、error の段は [mcp.md](mcp.md#mcpcall) と同じ。ここだけの拒否は次の通りで、どれも JSON-RPC の形
(`code` は -32000)。

| HTTP | `message` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 401 | `authorization required`、`invalid token` | 0 | token が無い、無効、期限切れ、宛先違い。`WWW-Authenticate` に資源メタデータの URL を付ける | token を取り直す |
| 403 | `browser origins are not accepted` | 0 | `Origin` がある | サーバから呼ぶ |
| 413 | `request body too large` | 0 | 本文が 1MiB を超えた | 小さくする |
| 503 | `remote MCP is disabled` | 0 | 停止スイッチ | 管理者が戻す |

| 入力・状況 | 期待結果 |
|---|---|
| 期限の切れた access token | 401 と `error="invalid_token"`。refresh token で取り直せる |
| `tools/list` | 設定で許したツールだけ。`allowed_services` と `spawn` が空なら、読むだけの 4 つ |

## ツールの表

一行が一つの API である。`*` は必須。許すかどうかは、scope → 回数の上限 → 許可リスト → 確認 token の順に見る。
断りは `isError: true` と `refused: <理由>`、失敗は `error: <理由>` の文で返る。

| 名前 | ツール | 引数 | 呼ぶ口 | 待つ上限 | scope と回数 | 答え方 | 副作用 |
|---|---|---|---|---|---|---|---|
| `remote-mcp.service.list` | `ex_list_services` | 無し | [`GET /api/v1/services`](services.md#servicelistread) | 10 秒 | `read` | 単発 | なし |
| `remote-mcp.service.read` | `ex_service_status` | `code`* | [`GET /api/v1/services/:code`](services.md#servicedetailread) | 10 秒 | `read` | 単発 | なし |
| `remote-mcp.overview.read` | `ex_overview` | 無し | `GET /api/v1/overview` ([federation.md](federation.md#overviewread)) | 10 秒 | `read` | 単発 | なし |
| `remote-mcp.problem.list` | `ex_recent_problems` | 無し | [`GET /api/v1/error-tasks?state=open`](errors.md#errortasklist) | 10 秒 | `read` | 単発 | なし |
| [`remote-mcp.service.start`](#remote-mcpservicestart) | `ex_start_service` | `code`* | `POST /api/v1/services/:code/control` | 200 秒 | `control` | チェーン (運び方は未確定) | あり |
| [`remote-mcp.service.restart`](#remote-mcpservicerestart) | `ex_restart_service` | `code`*、`confirm_token` | 同じ | 200 秒 | `control` | チェーン (運び方は未確定)。確認 token を返す 1 回目は単発 | 2 回目だけあり |
| [`remote-mcp.session.spawn`](#remote-mcpsessionspawn) | `cc_spawn_session` | `template`*、`project`* (各 128 文字まで)、`prompt`* (20000 文字まで)、`model` | Concordia の `POST /v1/admin/spawn-session` | 60 秒 | `spawn` | チェーン (運び方は未確定) | あり |

- `code` は `^[a-z0-9][a-z0-9._-]{0,63}$`。
- **停止のツールは無い。** 設定の `allowed_services` は `stop` を受け付けるが、C++ 版には使うツールが無い。TS 版には `ex_stop_service`
  がある。反対に、`ex_overview` と `ex_recent_problems` は C++ 版だけにある。
- 読むだけのツールは、client が切れたら Excubitor への要求も切る。変えるツールは切らない。
- `excubitor`、`excubitor-*`、`cloudflared` を含むサービスは、設定に関係なく操作を断る (`service_always_denied`)。

読むだけの 4 つの結果。Excubitor の応答を写さず、次の項目だけを返す。

| ツール | 結果 |
|---|---|
| `ex_list_services` | `services:{ code, name, tier, state, health_ok, allowed_actions }[]` |
| `ex_service_status` | 上の一つに、`disabled, health_detail, port, git_branch, git_hash, package_version, updated_at` を足したもの。無ければ `refused: unknown service` |
| `ex_overview` | `generated_at, sites:{ name, local, connected, stale, checked_at, services:{ up, partial, down }, needs_attention:{ code, name, state, not_running:文字列[] }[] }[]`。時刻は ISO8601 |
| `ex_recent_problems` | `open:件数, problems:{ service, severity, count, first_seen_at, last_seen_at }[]`。50 件まで。ログの中身は返さない |

## remote-mcp.service.start

### 基本

| 項目 | 内容 |
|---|---|
| 目的 | 本人が claude.ai から、許したサービスを起動する |
| 口 | MCP の `tools/call`、`ex_start_service`。チェーン (運び方は未確定) |
| 版 | 1。項目の追加は互換 |
| 認証と認可 | [remote-mcp.call](#remote-mcpcall) と、`excubitor.control` の scope、`allowed_services` に `start` があること |
| 副作用 | あり。サービスのビルドと起動 |
| 使う相手 | `claude.ai` |
| `waitMs` | 1000 |
| `timeoutMs` | 2460000。呼ぶ先の [service.start](service-control.md#値) の 2400000 に、結果を戻す 60000 を足した |
| `retainMs` | 3600000 |
| `durable` | `true` |
| `cancel` | `none`。呼ぶ先に取消が無い |
| 同時に進める数 | サービスごとに 1。同じサービスへの依頼は、呼ぶ先で前の終わりを待つ。受付の回数は 1 分に 10 |

### 要求

`code:文字列` だけ。必須。値域は[ツールの表](#ツールの表)。

### チェーンの形

```text
remote-service-start
└─ service-control     Excubitor に起動を頼む。その下に、相手の単位が付く
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `service-control` | - | 必須 | 相手の `data` | 相手のまま。加えて `unreachable` (再試行不可。`effect` は `unknown`) | `excubitor` の [service.start](service-control.md#servicestart) | 未計測。上限 2400000 |

- 深さは 2 に、相手の木の深さを足したもの。単位の数は 2 に相手の分を足し、相手に渡す `unitLimit` は 64 とする。合計 65 まで。
- 並列の兄弟は無い。
- 相手の途中の単位 (ビルド、起動、確認) は進み具合の表示にだけ使う。起動したとは扱わない。

### 応答とエラー

成功の `data` は `code, action, exit_code:整数か null, stdout_tail, stderr_tail`。末尾は 2000 文字まで。`pending` の間は入れない。

受け付ける前の拒否は次の通り。

| 理由 | `retryable` | 条件 | 復旧 |
|---|---|---|---|
| `this connection was not granted the control scope` | 0 | 同意に入っていない | 接続し直す |
| `rate limit exceeded; wait a minute` | 1 | 1 分に 10 回 | 待つ |
| `service_always_denied`、`service_not_in_allowlist`、`action_not_in_allowlist` | 0 | 許可リスト | 設定を直す |

根の失敗は `child-failed`。

### 状態と受け入れケース

固有の状態は無い。受付、読み直し、取消、期限は
[ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作)に従う。

| 入力・状況 | 期待結果 |
|---|---|
| ビルドの無いサービスが 1 秒以内に起動する | `succeeded` の応答一つ |
| ビルドに 10 分かかる | 1 秒で `pending`。単位が終わるごとに続きが届き、最後に `succeeded` |
| ビルドが失敗する | `service-control` が `failed`、根は `child-failed`。`stderr_tail` に理由 |
| 途中で claude.ai が切れる | 起動は続く。読み直しで同じ仕事の結果を読む。同じ依頼を新しく出さない |
| 許可リストに無いサービス | 受け付けずに断る。Excubitor は呼ばない |

### 切り替え

| 項目 | 内容 |
|---|---|
| 今の口 | 同じツール。Excubitor の答えを 200 秒待ち、過ぎると `isError` で「結果は不明。`ex_service_status` を確かめてから」と返す。起動は止まらない |
| 今の応答 | `{ code, action, ok, http_status, exit_code, error, stdout_tail, stderr_tail }`。`ok` が偽なら `isError: true` |
| 今の相手 | claude.ai。1 回の呼び出しを 240 秒で打ち切る ([remote-mcp-duet](../feature/remote-mcp-duet.md) §2.2) |
| 変わること | 200 秒の打ち切りが無くなる。ビルドの間も途中が見える |
| 並べて動かす間 | Excubitor の口がチェーンに移るまで今の動きを残す |

## remote-mcp.service.restart

`remote-mcp.service.start` と同じ形で、違うのは次だけ。

| 項目 | 内容 |
|---|---|
| 目的 | 本人が claude.ai から、確認を挟んでサービスを再起動する |
| 口 | MCP の `tools/call`、`ex_restart_service`。1 回目は単発、2 回目はチェーン (運び方は未確定) |
| 認証と認可 | `allowed_services` に `restart` があること。2 回目は確認 token も |
| 副作用 | 1 回目は、確認 token をメモリに置くだけ。2 回目はビルド、停止、起動 |
| `waitMs` / `timeoutMs` | 1000 / 2460000 |

要求は `code` (必須) と `confirm_token` (任意、128 文字まで)。1 回目の応答は
`confirmation_required:true, code, action, current_state, confirm_token, expires_in_sec:60, next`。
チェーンの木は `start` と同じで、根の名前だけが `remote-service-restart` になる。

| 理由 | `retryable` | 条件 | 復旧 |
|---|---|---|---|
| `confirm_token is invalid, expired, already used, or for a different service/action` | 0 | token が合わない | 1 回目からやり直す |

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| 確認前 | token なしで呼ぶ | token を発行する。本人、サービス、操作に結び付く | 確認待ち (60 秒) | token | 何度でもよい。前の token も残る |
| 確認待ち | token を付けて呼ぶ | token を使い切り、再起動を頼む | 依頼済み | チェーンの応答 | 同じ token は使えない。結果が不明なら状態を確かめる |
| 確認待ち | 違うサービスの token | token を使い切る | 確認前 | 断り | 1 回目から |
| 確認待ち | 60 秒経過、または再起動 | 消える | 確認前 | 断り | 1 回目から |

token は、呼んだ本人の確認があったことの証明にはならない。取り違えと、1 回目での実行を防ぐだけである。

| 入力・状況 | 期待結果 |
|---|---|
| `confirm_token` なし | 再起動せずに、token と今の状態を返す |
| token を付けて、1 秒以内に終わる | `succeeded` の応答一つ |
| token を付けて、ビルドに 5 分かかる | 1 秒で `pending`、続きは後で届く |
| ビルドが失敗する | 根は `failed`。前のプロセスが残るかどうかは、呼ぶ先の `effect` に従う |

### 切り替え

`remote-mcp.service.start` と同じ。再起動はビルドを先に行うので、200 秒を超えた後に確かめても、まだ前の版が `running` と見える
ことがある。

## remote-mcp.session.spawn

### 基本

| 項目 | 内容 |
|---|---|
| 目的 | 本人が claude.ai から、決めたテンプレートの AI セッションを Concordia に起動させる |
| 口 | MCP の `tools/call`、`cc_spawn_session`。チェーン (運び方は未確定) |
| 版 | 1 |
| 認証と認可 | `excubitor.spawn` の scope、設定の `spawn.templates` と `spawn.projects`。Concordia へは専用の token (`x-concordia-remote-caller`) を付ける |
| 副作用 | あり。セッションの起動と、LLM の利用 |
| 使う相手 | `claude.ai` |
| `waitMs` | 1000 |
| `timeoutMs` | 61000。Concordia を待つ上限 60000 に、結果を戻す 1000 を足した |
| `retainMs` | 3600000 |
| `durable` | `true` |
| `cancel` | `none` |
| 同時に進める数 | 決まっていない。受付の回数は 1 分に 3 |

### 要求

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `template`、`project` | 文字列 | 必須 | 1〜128 文字。設定にある名前 |
| `prompt` | 文字列 | 必須 | 1〜20000 文字 |
| `model` | 文字列 | 任意 | 1〜128 文字 |

### チェーンの形

```text
remote-session-spawn
└─ spawn-session     Concordia に起動を頼む
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `spawn-session` | - | 必須 | 相手の応答 | `refused` (再試行不可)、`unreachable` (再試行不可。`effect` は `unknown`) | `concordia` の `POST /v1/admin/spawn-session` | 未確認。上限 60 秒 |

深さ 2、単位 2。並列は無い。セッションの中の仕事は、このチェーンに含めない。

### 応答とエラー

成功の `data` は `result` (Concordia の応答)。拒否は scope、回数、`template_not_in_allowlist`、`project_not_in_allowlist`。
根の失敗は `child-failed`。

### 状態と受け入れケース

固有の状態は無い。

| 入力・状況 | 期待結果 |
|---|---|
| 起動が 1 秒以内に終わる | `succeeded` の応答一つ |
| 起動に 20 秒かかる | 1 秒で `pending`、続きで `succeeded` |
| Concordia が断る | `spawn-session` が `failed`、根は `child-failed` |
| 応答を受け取れない | `effect` は `unknown`。送り直さずに Concordia を確かめる |

### 切り替え

| 項目 | 内容 |
|---|---|
| 今の口 | 同じツール。60 秒待ち、`{ ok, http_status, result }` を返す |
| 今の相手 | claude.ai。呼ぶ先の Concordia は、TS 版にだけこの口がある。C++ 版は 404 `not_ported` |
| 変わること | 1 秒で受付が返る |
| 並べて動かす間 | Concordia C++ 版の代わりの口が決まるまで、作り替えない |
