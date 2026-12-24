---
title: Cloudflare の代行 の API
type: interface
service: excubitor
domain: cf-tunnel
status: draft
---

# Cloudflare の代行 の API

Cloudflare Tunnel の公開経路、DNS、Access のアプリと再利用ポリシーを、token を渡さずに読み書きする。
業務の意味と判断の決まりは [cf-tunnel-routes.md](../feature/cf-tunnel-routes.md) に置く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f に、枝 `native/api-1`〜`native/api-11` の直しを足したもの (2026-12-25、コードを読んだだけで、動かしていない)

全部の API が Cloudflare の API の完了を待つので、`チェーン` とする。口の欄の印は省き、ここに一度だけ書く:
**口はどれも `チェーン (運び方は未確定)`**。

## 共通の基本

| 項目 | 内容 |
|---|---|
| 版 | 1。項目の追加は互換 |
| 認証と認可 | 共通。変更と、`token-header` の読み取りは、許可の一覧 (allowlist) にある hostname だけ |
| `waitMs` | 1000 |
| `timeoutMs` | Cloudflare の呼び出し 1 回の上限 30 秒 (Lapilli の HTTP client の既定) × 回数に、手元の処理の 5 秒を足す。5 秒は案で、コードに上限は無い。値は各 API に書く |
| `retainMs` | 3600000 |
| `durable` | 読むだけの API は `false`、書く API は `true` |
| `cancel` | `none`。書き込みは Cloudflare の 1 回の要求で、取り消せない |
| 同時に進める数 | 読むだけの API は合わせて 4 (案)、書く API は 1。tunnel の設定とアプリは全体を読んで全体を書き戻すので、書く API を並べると前の変更が消える。今の HTTP は、書く要求を順に待たせる。チェーンでは、超えたら `CHAIN_BUSY` |

## 共通の木

```text
<API の名前>
├─ check                 入力、許可の一覧、資格情報を確かめる
├─ read    after check   Cloudflare の今の値を読み、変更の内容を決める
├─ write   after read    Cloudflare に書く (書く API だけ)
└─ save    after write   サービスの runtime-config に書く (cf-access.app.ensure と cf-access.app.remove だけ)
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 (再試行) | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `check` | - | 必須 | なし。通ったことだけを示す | `rejected` (不可)、`credentials-missing` (不可) | 自分 | 上限 5 秒 (案) |
| `read` | `check` | 必須 | 各 API の `data` のうち、今の値に当たる項目 | `rejected` (不可)、`tunnel-unresolved` (不可)、`cloudflare-failed` (可) | `cloudflare` の HTTP API | 上限 30 秒 × 読む回数 |
| `write` | `read` | 必須 | `changed:真偽` | `cloudflare-failed` (可)、`result-mismatch` (不可) | `cloudflare` の HTTP API | 上限 30 秒 × 書く回数 |
| `save` | `write` | 必須 | `configured:真偽` | `config-write-failed` (可) | 自分 | 上限 5 秒 (案) |

- 深さは 2。単位の数は最大 5。`after` でつながるので、並列の兄弟は無い。
- 変えるものが無ければ、`write` は `changed:false` で `succeeded` になる。
- 途中の結果は表示にだけ使う。`read` の結果は、`write` が終わるまで確定した変更ではない。
- 残る副作用: `check` と `read` は `none`。`write` は、Cloudflare が拒否を返したら `none`、時間切れと切断では `unknown`。
  `save` の失敗では、`save` 自身は `none` だが、`write` は済んでいる。

## 共通の応答とエラー

`data` は `succeeded` のときだけ入れる。要求を拒否する `code`:

| `code` | `retryable` | 条件 | 復旧 |
|---|---|---|---|
| `bad_request` | 0 | 必須の項目が無い、文字列でない、本文が JSON でない | 要求を直す |
| `CHAIN_BUSY` | 1 | 同時に進める数の上限 | 時間を置いて、同じ要求を出し直す |

根の失敗は `child-failed`。どの単位が失敗したかは `trace` で分かる。

今の HTTP では、同じ失敗を次の形で返す。`error` は各 API の「符号」、`message` は理由の文 (token は入らない)。

| HTTP | `error` | `retryable` | 条件 |
|---|---|---|---|
| 400 | `bad_request` | 0 | 上と同じ |
| 400 | 各 API の符号 | 0 | 許可の一覧、入力の形、今の値との矛盾で断った |
| 502 | 各 API の符号 | 1 | Cloudflare の失敗、時間切れ、資格情報が無い、tunnel を一つに決められない、手元の保存の失敗。原因は `message` でしか見分けられない |

## 共通の状態と受け入れケース

受付、読み直し、期限は [ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作) に従う。
書く API に固有の行:

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| 目的の状態でない | 書く API | `write` | 目的の状態 | `succeeded` | - |
| `write` の結果が不明 | 読む API で今の値を確かめる | 無し | - | - | 変わっていなければ新しい `chain` で出す |
| 許可の一覧に無い hostname | 書く API | 無し | 変更なし | `check` が `rejected` | 許可の一覧に足してから出す |

受け入れケースは全 API で共通で、各 API には固有のものだけを足す。

| 入力・状況 | 期待結果 |
|---|---|
| Cloudflare が 1 秒以内に全部答える | `succeeded` の応答一つ。push は無い |
| Cloudflare が遅い | 1 秒で `pending`。`check` は `succeeded`。残りは push で届く |
| `read` が Cloudflare の失敗で終わる | `read` は `failed` (`cloudflare-failed`)、`write` と `save` は `skipped`、根は `failed`。何も変わっていない |
| `write` が 30 秒で答えない | `write` は `failed`、`effect` は `unknown`。読む API で確かめる |

## 共通の切り替え

| 項目 | 内容 |
|---|---|
| 今の口 | 各 API の口。Cloudflare の呼び出しが全部終わるまで答えない。全体の期限は無い |
| 今の相手 | 各 API の「使う相手」。画面の `getJSON`・`postJSON` に期限は無い。MCP は 5 分で切る |
| 変わること | 1 秒で答える。時間切れが `unknown` として見える。資格情報の不足と Cloudflare の失敗を `error.kind` で見分けられる |
| 並べて動かす間 | 画面、MCP、Castra (feature の記述による。リポは未確認) が移るまで残す |

## cf-tunnel.route.list

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、tunnel の公開経路と、変えてよいかを見る |
| 口 | `GET /api/v1/cf-tunnel/routes` |
| 副作用 | なし |
| 使う相手 | `browser`、`mcp` (`excubitor_cf_tunnel_routes` の `list`) |
| `timeoutMs` | 65000 (2 回) |
| 使う単位 | `check`、`read` (tunnel の一覧、設定) |
| 符号 | `cf_tunnel_list_failed` |

要求 (query): `tunnel` (id か名前。任意)。省けるのは、アカウントの tunnel が 1 本だけのとき。

成功の `data` (`read` の結果も同じ):

| 項目 | 型 | 内容 |
|---|---|---|
| `tunnel` | `{id, name}` | |
| `allowed_hostnames` | 文字列の配列 | 許可の一覧 |
| `routes` | 配列。Cloudflare の評価の順 | `hostname`、`path` (`null` があり得る)、`service`、`mutable`、`access_required` |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| tunnel が 2 本あり、`tunnel` を省く | `read` が失敗。理由には件数だけを書き、名前を出さない (今の HTTP では 502) |

## cf-tunnel.route.add

| 項目 | 内容 |
|---|---|
| 目的 | 運用者か AI が、許可された hostname に公開経路を足す |
| 口 | `POST /api/v1/cf-tunnel/routes` |
| 副作用 | あり。tunnel の設定の全体を書き換える |
| 使う相手 | `mcp` (`add`)、`castra` (未確認) |
| `timeoutMs` | 155000 (5 回。`require_access` を使わなければ 3 回) |
| 使う単位 | `check`、`read` (tunnel の一覧、設定、アプリの一覧、組織)、`write` |
| 符号 | `cf_tunnel_add_failed` |

要求:

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `hostname` | 文字列 | 必須 | 許可の一覧にあるもの |
| `service` | 文字列 | 必須 | 転送先の URL。公開の入口で守る hostname は、入口の URL だけ |
| `path` | 文字列 | 任意 | 値域の検査は無い |
| `tunnel` | 文字列 | 任意 | id か名前 |
| `require_access` | 真偽 | 任意 | `true` のときだけ Access の JWT を必須にする |

成功の `data`: `ok` (`true`)、`tunnel` (`{id, name}`)、`require_access`、`routes` (`cf-tunnel.route.list` と同じ形)。

`rejected` になる条件: 許可の一覧に無い、同じ `hostname` と `path` がある、最後の受け皿の規則が無い、
`require_access` で Access のアプリが無い。公開の入口の決まりに反したときは、今の HTTP では 502 になる。

| 入力・状況 | 期待結果 |
|---|---|
| 応答を失って、同じ内容を新しい `chain` で出す | `rejected`。既にあるので、`cf-tunnel.route.list` で確かめる |

## cf-tunnel.route.remove

| 項目 | 内容 |
|---|---|
| 目的 | 運用者か AI が、公開経路を外す |
| 口 | `POST /api/v1/cf-tunnel/routes/remove` |
| 副作用 | あり。tunnel の設定の全体を書き換える |
| 使う相手 | `browser`、`mcp` (`remove`) |
| `timeoutMs` | 95000 (3 回) |
| 使う単位 | `check`、`read` (tunnel の一覧、設定)、`write` |
| 符号 | `cf_tunnel_remove_failed` |

要求: `hostname` (必須)、`path` (任意。足したときと同じ値)、`tunnel` (任意)。どれも文字列。
成功の `data`: `ok`、`tunnel`、`routes`。

`rejected` になる条件: 許可の一覧に無い、一致する規則が無い。

| 入力・状況 | 期待結果 |
|---|---|
| `path` のある経路を、`path` を省いて外す | `rejected`。ほかの経路を消さない |
| 応答を失って、もう一度出す | `rejected` (一致する規則が無い)。外れているので成功とみなしてよい |

## cf-tunnel.dns.ensure

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、経路のある hostname に CNAME を作る |
| 口 | `POST /api/v1/cf-tunnel/dns` |
| 副作用 | あり。DNS のレコードを作る。既にあれば何もしない |
| 使う相手 | `castra` (未確認) |
| `timeoutMs` | 215000 (7 回)。zone を探す回数は hostname のラベルの数 − 2 で、上限がコードに無い。3 回まで (ラベル 5 つ) を見込んだ |
| 使う単位 | `check`、`read` (tunnel の一覧、設定、zone × n、レコード)、`write` |
| 符号 | `cf_tunnel_dns_failed` |

要求: `hostname` (必須)、`tunnel` (任意)。
成功の `data`: `ok`、`hostname`、`zone` (名前)、`created` (真偽)。

`rejected` になる条件: 許可の一覧に無い、tunnel に経路が無い、zone が無い、別のレコードがある、同じ向き先だが proxied でない。

| 入力・状況 | 期待結果 |
|---|---|
| 同じ向き先の CNAME がもうある | `succeeded`、`created` は `false` |

## cf-tunnel.dns.remove

| 項目 | 内容 |
|---|---|
| 目的 | 運用者か AI が、この tunnel を向いた CNAME だけを消す |
| 口 | `POST /api/v1/cf-tunnel/dns/remove` |
| 副作用 | あり。DNS のレコードを消す |
| 使う相手 | `browser`、`mcp` (`remove_dns`) |
| `timeoutMs` | 185000 (6 回)。zone の回数は `cf-tunnel.dns.ensure` と同じ見込み |
| 使う単位 | `check`、`read` (tunnel の一覧、zone × n、レコード)、`write` |
| 符号 | `cf_tunnel_dns_remove_failed` |

要求: `hostname` (必須)、`tunnel` (任意)。
成功の `data`: `ok`、`hostname`、`zone`、`removed` (真偽)。

`rejected` になる条件: 許可の一覧に無い、zone が無い、レコードがこの tunnel を向いていない。

| 入力・状況 | 期待結果 |
|---|---|
| レコードがもう無い | `succeeded`、`removed` は `false`。もう一度出してよい |

## cf-tunnel.tunnel.remove

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、使っていない tunnel を消す |
| 口 | `POST /api/v1/cf-tunnel/tunnels/remove` |
| 副作用 | あり。tunnel を消す。元に戻せない |
| 使う相手 | `browser` |
| `timeoutMs` | 95000 (3 回) |
| 使う単位 | `check`、`read` (tunnel の一覧、設定)、`write` |
| 符号 | `cf_tunnel_remove_tunnel_failed` |

要求: `tunnel` (id か名前。必須。1 本だけでも省けない)、`confirm` (tunnel の名前をそのまま)。
成功の `data`: `ok`、`removed` (`true`)、`tunnel` (`{id, name}`)。

`rejected` になる条件: `confirm` が名前と違う、hostname のある経路が残っている、状態が `healthy` か `degraded`。

| 入力・状況 | 期待結果 |
|---|---|
| cloudflared がつながっている | `rejected`。消えない |
| 応答を失って、もう一度出す | `read` が失敗 (見つからない)。消えているので成功とみなしてよい |

## cf-access.policy.list

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、アプリに付ける再利用ポリシーを選ぶ |
| 口 | `GET /api/v1/cf-access/policies` |
| 副作用 | なし |
| 使う相手 | `castra` (未確認) |
| `timeoutMs` | 35000 (1 回) |
| 使う単位 | `check`、`read` |
| 符号 | `cf_access_policies_failed` |

要求: 無し。成功の `data`: `policies` に `{id, name, decision}` の配列。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| ポリシーが無い | `succeeded`。空の配列 |

## cf-access.identity-provider.list

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、ポリシーで必須にするログイン方法を選ぶ |
| 口 | `GET /api/v1/cf-access/identity-providers` |
| 副作用 | なし |
| 使う相手 | 見つからない |
| `timeoutMs` | 35000 (1 回) |
| 使う単位 | `check`、`read` |
| 符号 | `cf_access_idps_failed` |

要求: 無し。成功の `data`: `identity_providers` に `{id, name, type}` の配列。設定と秘密は返さない。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| Cloudflare の応答に client secret が入っている | `data` には出ない |

## cf-access.policy.read

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、ポリシーを通る人を確かめる |
| 口 | `GET /api/v1/cf-access/policies/:id` |
| 副作用 | なし |
| 使う相手 | 見つからない |
| `timeoutMs` | 65000 (2 回) |
| 使う単位 | `check`、`read` (ポリシー、ログイン方法の一覧) |
| 符号 | `cf_access_policy_failed` |

要求: path の `id`。成功の `data`: `policy` に次の要約。

| 項目 | 型 | 内容 |
|---|---|---|
| `id`、`name`、`decision` | 文字列 | |
| `emails` | 文字列の配列 | 個別のメール。個人の情報なので、ログと push の途中の結果に入れない |
| `loginMethods` | `{id, name, type}` の配列 | 登録に無い `id` では `name` と `type` が `null` |
| `otherRules` | 文字列の配列 | メールとログイン方法のほかの条件。`include.group` の形 |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 無い `id` | `read` が `cloudflare-failed` (今の HTTP では 502) |

## cf-access.policy.replace-members

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、ポリシーを通る人を入れ替える |
| 口 | `PUT /api/v1/cf-access/policies/:id/members` |
| 副作用 | あり。`apply` が `true` のときだけ書く。ポリシーを使う全部のアプリに効く |
| 使う相手 | 見つからない |
| `timeoutMs` | 125000 (4 回) |
| 使う単位 | `check`、`read` (ポリシー、ログイン方法の一覧)、`write` (更新と読み直し) |
| 符号 | `cf_access_policy_members_failed` |

要求:

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `emails` | 文字列の配列 | 必須 | 重なりを除いて 1〜50 件。1 件 320 バイト以内 |
| `login_method_ids` | 文字列の配列 | 任意 | 登録済みのもの |
| `replace_other_rules` | 真偽 | 任意 | `true` で、ほかの条件を消してよい |
| `apply` | 真偽 | 任意 | `true` で書く。省くと計画だけ |

成功の `data`: `ok`、`applied`、`changed`、`before` (`cf-access.policy.read` と同じ要約)、`after`。
`after` の形は二通りある。書いたときは要約、計画だけのときは `{emails, loginMethodIds}`。

`rejected` になる条件: 値域の外、Allow のポリシーでない、ほかの条件があるのに `replace_other_rules` が無い。

| 入力・状況 | 期待結果 |
|---|---|
| `apply` を省く | `write` は `changed:false`。`before` と `after` で差を見られる |
| 今と同じ人を `apply` で送る | `applied` も `changed` も `false` |

## cf-access.app.ensure

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、hostname (と path) を Access で守り、検証の値をサービスに渡す |
| 口 | `POST /api/v1/cf-access/apps` |
| 副作用 | あり。アプリを作る (同じ domain があれば使う)。サービスの runtime-config に `cloudflareAccess` を書く |
| 使う相手 | `castra` (未確認) |
| `timeoutMs` | 125000 (4 回) |
| 使う単位 | `check`、`read` (アプリの一覧、ポリシーの一覧、組織)、`write`、`save` |
| 符号 | `cf_access_app_failed` |

要求:

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `hostname` | 文字列 | 必須 | 許可の一覧にあるもの |
| `name` | 文字列 | 必須 | 英数字で始まる 64 文字以内 (英数字、空白、`.`、`_`、`-`) |
| `policy_id` | 文字列 | 必須 | Allow の再利用ポリシー。アプリが既にあれば使わない |
| `service` | 文字列 | 必須 | サービスコード (小文字で始まり、小文字、数字、`-`) |
| `path` | 文字列 | 任意 | `/` で始まる 1024 バイト以内の決まった文字。`.`、`..`、末尾の `/` は不可 |

成功の `data`:

| 項目 | 型 | 内容 |
|---|---|---|
| `ok` | `true` | |
| `app` | `{id, name, domain, created}` | |
| `team_domain`、`service` | 文字列 | |
| `runtime_config` | `{configured, keys}` | 値は返さない。検証の値 (AUD) も返さない |

`rejected` になる条件: 許可の一覧に無い、`name` か `path` の形、ポリシーが無いか Allow でない。

| 入力・状況 | 期待結果 |
|---|---|
| アプリを作った後で `save` が失敗 | 根は `failed`、アプリは残る。同じ内容を出し直すと、あるアプリを使って `save` を済ませる |

## cf-access.app.remove

| 項目 | 内容 |
|---|---|
| 目的 | 運用者か AI が、Access の保護を外す |
| 口 | `POST /api/v1/cf-access/apps/remove` |
| 副作用 | あり。アプリを消す。`service` があれば runtime-config から `cloudflareAccess` を外す |
| 使う相手 | `browser`、`mcp` (`remove_access`) |
| `timeoutMs` | 65000 (2 回) |
| 使う単位 | `check`、`read` (アプリの一覧)、`write`、`save` (`service` があるときだけ) |
| 符号 | `cf_access_app_remove_failed` |

要求: `hostname` (必須)、`path` (任意)、`service` (任意)。値域は `cf-access.app.ensure` と同じ。
`service` の設定を読めるかは、アプリを消す前に確かめる。読めなければ、何も消さない。
成功の `data`: `ok`、`removed` (`{id, name, domain}`)、`runtime_config` (`{configured, keys}` か `null`)。

`rejected` になる条件: 許可の一覧に無い、domain が一致するアプリが無い。

| 入力・状況 | 期待結果 |
|---|---|
| 公開経路が残ったまま消す | 断らない。経路を先に外すのは呼ぶ側の責任 |
| アプリを消した後で `save` が失敗 | 根は `failed`。出し直しは `rejected` になる。runtime-config は設定の API で直す |

## cf-access.app.token-header.read

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、サービス用 token を一つのヘッダで受ける設定を確かめる |
| 口 | `GET /api/v1/cf-access/apps/token-header` |
| 副作用 | なし |
| 使う相手 | 見つからない |
| `timeoutMs` | 65000 (2 回) |
| 使う単位 | `check`、`read` (アプリの一覧、アプリ) |
| 符号 | `cf_access_token_header_failed` |

要求 (query): `hostname` (必須。許可の一覧にあるもの)。
成功の `data`: `app` (`{id, name, domain}`)、`read_service_tokens_from_header` (文字列か `null`)。

`rejected` になる条件: 許可の一覧に無い、hostname の全体を守る self-hosted のアプリがちょうど 1 件でない。
読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| path 付きのアプリしか無い | `rejected` |

## cf-access.app.token-header.write

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、サービス用 token を受けるヘッダを決めるか外す |
| 口 | `PUT /api/v1/cf-access/apps/token-header` |
| 副作用 | あり。`apply` が `true` で値が変わるときだけ、アプリの設定の全体を書く |
| 使う相手 | 見つからない |
| `timeoutMs` | 125000 (4 回) |
| 使う単位 | `check`、`read` (アプリの一覧、アプリ)、`write` (更新と読み直し) |
| 符号 | `cf_access_token_header_failed` |

要求: `hostname` (必須)、`header` (必須。ヘッダ名として正しい 1〜64 文字か `null`)、`apply` (真偽、任意)。
成功の `data`: `ok`、`plan` (`apply` でないとき `true`)、`applied`、`changed`、`app`、`before`、`after` (文字列か `null`)。

`rejected` になる条件は `cf-access.app.token-header.read` と同じものと、`header` の形。
書いた後の読み直しが合わなければ、`write` を `result-mismatch` で終える。`effect` は `committed`。

| 入力・状況 | 期待結果 |
|---|---|
| `apply` を省く | `plan` は `true`。書かない |
| 元に戻す | `before` の値を `header` にして、同じ API を呼ぶ |
