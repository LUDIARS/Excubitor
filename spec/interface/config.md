---
title: 設定 の API
type: interface
service: excubitor
domain: secrets
status: draft
---

# 設定 の API

暗号化した設定 (`config.enc`) を読み書きする `/api/v1/config/*`。ドメインの根、通知の webhook、Cloudflare Tunnel の許可 host、
サービスごとの実行時設定を扱う。業務の意味は [サービスの実行時設定](../feature/service-runtime-config.md)、
[Cloudflare Tunnel](../feature/cf-tunnel-routes.md)、[パッケージ更新の監査](../feature/package-update-audit.md)、
[Ergo の更新の配信](../feature/ergo-watch-delivery.md) に置く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f に、枝 `native/api-1`〜`native/api-11` の直しを足したもの (2026-12-25、コードを読んだだけで、動かしていない)

## この文書で共通のこと

- **webhook の URL と実行時設定の値は、入れるだけで、どの応答にも出さない。** 応答とログに出すのは、有無と key の名前までとする。
- `source` は `env`、`config`、`unset` のどれか。環境変数があれば、保存した値より優先する。
- `storePath` は `config.enc` の場所 (文字列)。
- 要求の本文が JSON として読めないときは `{}` として扱う。書いていない key は、特に断らない限り無視する。
- 本文の大きさは共通の上限だけで、項目ごとの上限は書いたものに限る。`config.enc` は 16MiB までで、超える保存は 400 で断る。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_body` | 不可 | 本文が要求の表に合わない。`detail` は `{formErrors:文字列[], fieldErrors:{項目:文字列[]}}` | 要求を直す |
| 500 | `config_save_failed` | 可 | 値は正しいが、保存できない。`message` に理由。`runtime-config` の口は `runtime_config_save_failed` を返す | 主鍵と `config.enc` を確かめる |

PUT は全体を置き換える。同じ内容なら、何度送っても結果は同じになる。

## config.read

| 項目 | 内容 |
|---|---|
| 目的 | 設定画面が、ドメインの根と Cloudflare Tunnel の設定をまとめて読む |
| 口 | `GET /api/v1/config` |
| 副作用 | なし |
| 使う相手 | `browser` |

要求: 無し。
成功の `data`: `domain_root` ([config.domain-root.read](#configdomain-rootread) と同じ)、`cf_tunnel` ([config.cf-tunnel.read](#configcf-tunnelread) と同じ)。
固有のエラーは無い。環境変数のドメインの根が不正なら、共通の 500 になる。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 何も設定していない | 200。どちらの `source` も `unset` |

## config.domain-root.read

| 項目 | 内容 |
|---|---|
| 目的 | サービスの公開 host 名を作る根を読む |
| 口 | `GET /api/v1/config/domain-root` |
| 副作用 | なし |
| 使う相手 | 見つからない (画面は `config.read` を使う) |

要求: 無し。
成功の `data`: `domain_root` に次を入れる。

| 項目 | 型 | 内容 |
|---|---|---|
| `value` | 文字列 | 効いている値。無ければ空。`localhost` か、`.` で始まる host の末尾 |
| `source` | 文字列 | `env`、`config`、`unset` |
| `configured` | 真偽 | 保存した値があるか |
| `env` | 文字列か null | 環境変数の値 |
| `default_value` | 文字列 | 常に空 |
| `storePath` | 文字列 | 上のとおり |

固有のエラーは無い。環境変数の値が不正なら、共通の 500 になる。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 保存した値と環境変数の両方がある | `value` は環境変数の値、`source` は `env`、`configured` は true |

## config.domain-root.update

| 項目 | 内容 |
|---|---|
| 目的 | 設定画面が、ドメインの根を変える |
| 口 | `PUT /api/v1/config/domain-root` |
| 副作用 | あり。`config.enc` に保存し、カタログを読み直す |
| 使う相手 | `browser` |

要求: `domain_root:文字列` 必須、1 文字以上。前後の空白と末尾の `/` は落とし、小文字にする。`localhost` か host 名の形。
scheme、path、`,`、空白は拒否する。
成功の `data`: `ok:true`、`domain_root` (`config.domain-root.read` と同じ)。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_domain_root` | 不可 | 値が host 名の形でない | 値を直す |

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| 任意の値 | 正しい値 | 保存してから、カタログを読み直す | 新しい値 | 200 | 同じ値で再実行してよい |
| 任意の値 | 保存の後、カタログの読み直しに失敗 | 保存は済んでいる。前のカタログを使い続ける | 新しい値 | 200。`warning` は `catalog_reload_failed`、`message` に理由 | カタログを直し、同じ値を送り直す |
| 任意の値 | 不正な値 | 無し | 変更なし | 400 | 値を直す |

Node の子が残っている間は、子のカタログの読み直しも待つ (上限 60 秒。失敗しても応答は 200)。移行が終われば無くなるので、単発とする。

| 入力・状況 | 期待結果 |
|---|---|
| `Example.com/` | 200。`value` は `.example.com` |
| `https://example.com` | 400 `invalid_domain_root`。保存しない |

## config.cf-tunnel.read

| 項目 | 内容 |
|---|---|
| 目的 | Cloudflare Tunnel で公開してよい host 名の一覧を読む |
| 口 | `GET /api/v1/config/cf-tunnel` |
| 副作用 | なし |
| 使う相手 | 見つからない (画面は `config.read` を使う) |

要求: 無し。
成功の `data`: `cf_tunnel` に、`allowed_hostnames:文字列[]`、`allowed_hostnames_source:文字列` (`env`、`config`、`unset`)、
`stored:{allowed_hostnames:文字列[]}`、`direct_env_credentials:真偽` (Cloudflare の資格が環境変数に揃っているか。値は出さない)、`storePath`。
固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 環境変数と保存した一覧の両方がある | `allowed_hostnames` は環境変数の値、`stored` は保存した値 |

## config.cf-tunnel.update

| 項目 | 内容 |
|---|---|
| 目的 | 設定画面が、公開してよい host 名の一覧を変える |
| 口 | `PUT /api/v1/config/cf-tunnel` |
| 副作用 | あり。`config.enc` に保存する。Cloudflare には触れない |
| 使う相手 | `browser` |

要求: `allowed_hostnames:文字列[]` 任意。省くと今の一覧を保つ。空の配列で消す。件数の上限は無い。小文字にし、重複と空の文字列を除く。
成功の `data`: `ok:true`、`cf_tunnel` (`config.cf-tunnel.read` と同じ)。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_cf_tunnel_settings` | 不可 | scheme、path、`,`、空白を含む host 名 | `message` を見て値を直す |

| 入力・状況 | 期待結果 |
|---|---|
| `["App.Example.com","app.example.com"]` | 200。一件にまとめて保存する |
| `["https://app.example.com"]` | 400。保存しない |

## config.runtime-config.read

| 項目 | 内容 |
|---|---|
| 目的 | サービスの画面が、実行時設定の有無と key の名前を読む |
| 口 | `GET /api/v1/config/services/:code/runtime-config` |
| 副作用 | なし |
| 使う相手 | `browser` |

要求: `code` は `[a-z][a-z0-9-]*`。カタログにあるかは確かめない。
成功の `data`: `code:文字列`、`runtime_config:{configured:真偽, keys:文字列[]}`。`keys` は一番上の段の名前だけで、名前の順。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_service_code` | 不可 | `code` の形が違う、または保存した値が object でない | `code` を直す |
| 500 | `runtime_config_status_failed` | 可 | `config.enc` を読む途中の失敗。`message` は無い | Excubitor のログを見る |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 設定の無いサービス | 200。`configured` は false、`keys` は空 |

## config.runtime-config.update

| 項目 | 内容 |
|---|---|
| 目的 | サービスの画面が、実行時設定の全体を置き換えるか消す |
| 口 | `PUT /api/v1/config/services/:code/runtime-config` |
| 副作用 | あり。`config.enc` に保存する。効くのは、次にサービスを起動したとき |
| 使う相手 | `browser` |

要求: `code` は `config.runtime-config.read` と同じ。`config:object か null` 必須。null で消す。object の中身は確かめない。大きさは JSON で 1MiB まで。
成功の `data`: `ok:true`、`code`、`runtime_config` (`config.runtime-config.read` と同じ)。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_runtime_config` | 不可 | `code` の形が違う、1MiB を超える | `message` を見て直す |
| 500 | `runtime_config_save_failed` | 可 | 保存できない。`message` は無い | 主鍵と `config.enc` を確かめる |

| 入力・状況 | 期待結果 |
|---|---|
| `{"config":{"a":1}}` | 200。`keys` は `["a"]`。値は応答にもログにも出ない |
| `{"config":null}` | 200。`configured` は false |
| `{}` | 400 `invalid_body` |

## config.runtime-config.elements.update

| 項目 | 内容 |
|---|---|
| 目的 | 値を読まずに、実行時設定の配列の要素だけを書き換えるか消す |
| 口 | `PATCH /api/v1/config/services/:code/runtime-config/elements` |
| 副作用 | あり。一致した要素があるときだけ、`config.enc` に保存する |
| 使う相手 | 見つからない (人の手作業) |

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `key` | 文字列 | 必須 | 1〜128 文字。一番上の段の、配列の名前 |
| `match` | object | 必須 | 一つ以上。値は文字列、数、真偽、null。すべて一致した要素が対象。null は、無い項目にも一致する |
| `set` | object | どちらか一つ | 一つ以上。値の型は `match` と同じ。一致した要素に上書きする |
| `remove` | 真偽 | どちらか一つ | true で、一致した要素を消す |

ほかの key は拒否する。
成功の `data`: `ok:true`、`code`、`matched:整数`、`runtime_config` (`config.runtime-config.read` と同じ)。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_runtime_config_update` | 不可 | `code` の形が違う、設定が無い、`key` が配列でない、`set` と `remove` が両方あるか両方無い、`match` か `set` が空、書いた後の設定が 1MiB を超える | `message` を見て直す |
| 500 | `runtime_config_save_failed` | 可 | 保存できない | `config.runtime-config.update` と同じ |

読んで書くまでを一つの排他の中で行う。

| 入力・状況 | 期待結果 |
|---|---|
| 一致する要素が無い | 200。`matched` は 0。書き込まない |
| `remove` で 2 件一致 | 200。`matched` は 2。同じ要求をもう一度送ると 0 |

## config.notifications.read

| 項目 | 内容 |
|---|---|
| 目的 | 設定画面が、三つの通知先の状態を読む |
| 口 | `GET /api/v1/config/notifications` |
| 副作用 | なし |
| 使う相手 | `browser` |

要求: 無し。成功の `data`:

| 項目 | 内容 |
|---|---|
| `discord` | `configured:真偽, enabled:真偽, source:文字列, downtime_threshold_sec:整数 (既定 60), notify_recovery:真偽 (既定 true), peer_alerts:真偽, storePath` |
| `package_audit_discord` | `configured:真偽, enabled:真偽, source:文字列, storePath` |
| `ergo_watch_discord` | `configured:真偽, private_configured:真偽, enabled:真偽, storePath` |

固有のエラーは無い。環境変数か保存した webhook の URL が不正なら、共通の 500 になる。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| どれも設定していない | 200。`configured` はすべて false |

## config.notifications.discord.update

| 項目 | 内容 |
|---|---|
| 目的 | 設定画面が、停止と復旧の通知先を変える |
| 口 | `PUT /api/v1/config/notifications/discord` |
| 副作用 | あり。`config.enc` に保存する。Discord には送らない |
| 使う相手 | `browser` |

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `enabled` | 真偽 | 必須 | true なら、webhook が今回の値、保存した値、環境変数のどれかに要る |
| `webhook_url` | 文字列 | 任意 | Discord の webhook の `https` の URL。省くか空なら、保存した値を保つ |
| `clear_webhook` | 真偽 | 任意 | 既定 false。true なら保存した URL を消す (`webhook_url` より優先) |
| `downtime_threshold_sec` | 整数 | 任意 | 60〜86400、既定 60 |
| `notify_recovery` | 真偽 | 任意 | 既定 true |
| `peer_alerts` | 真偽 | 任意 | 省くと、保存した値を保つ |

省いた `downtime_threshold_sec` と `notify_recovery` は、保存した値ではなく既定に戻る。
成功の `data`: `ok:true`、`discord` (`config.notifications.read` の `discord` と同じ)。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_discord_webhook` | 不可 | URL の形か host が違う、有効なのに webhook が無い | `message` を見て直す |

| 入力・状況 | 期待結果 |
|---|---|
| `{"enabled":true}` で webhook がどこにも無い | 400。保存しない |
| `{"enabled":false}` | 200。保存した URL は残る |

## config.notifications.package-audit.update

| 項目 | 内容 |
|---|---|
| 目的 | 設定画面が、パッケージ監査の通知先を変える |
| 口 | `PUT /api/v1/config/notifications/package-audit/discord` |
| 副作用 | あり。`config.enc` に保存する |
| 使う相手 | `browser` |

要求: `enabled:真偽` 必須、`webhook_url:文字列` 任意、`clear_webhook:真偽` 任意 (既定 false)。意味は `config.notifications.discord.update` と同じ。
成功の `data`: `ok:true`、`discord` (`config.notifications.read` の `package_audit_discord` と同じ)。
エラーは `config.notifications.discord.update` と同じ。

| 入力・状況 | 期待結果 |
|---|---|
| 正しい URL と `enabled:true` | 200。`configured` と `enabled` が true。URL は応答に出ない |

## config.notifications.ergo-watch.update

| 項目 | 内容 |
|---|---|
| 目的 | Ergo の更新の配信先を変える |
| 口 | `PUT /api/v1/config/notifications/ergo-watch/discord` |
| 副作用 | あり。`config.enc` に保存する |
| 使う相手 | 見つからない (人の手作業。README に手順がある) |

要求: `enabled:真偽` 必須。`webhook_url`、`private_webhook_url` は文字列で任意。`clear_webhook`、`clear_private_webhook` は真偽で任意 (既定 false)。
意味は `config.notifications.discord.update` と同じ。環境変数は見ない。
成功の `data`: `ok:true`、`discord` (`config.notifications.read` の `ergo_watch_discord` と同じ)。
エラーは `config.notifications.discord.update` と同じ。

| 入力・状況 | 期待結果 |
|---|---|
| `enabled:true` で `webhook_url` が無い | 400。`private_webhook_url` だけでは足りない |

## 試し送りの共通の形

[config.notifications.discord.test](#confignotificationsdiscordtest) と
[config.notifications.package-audit.test](#confignotificationspackage-audittest) は、送り先だけが違い、次を共有する。

| 項目 | 内容 |
|---|---|
| 版 | 共通 |
| 認証と認可 | 共通 |
| 副作用 | あり。決まった一行を Discord に投稿する。設定は変わらない |
| `waitMs` | 1000 |
| `timeoutMs` | 6000。Discord への送信の上限 5 秒 (接続から応答までの全体) に、結果を書く 1 秒を足した |
| `retainMs` | 3600000 |
| `durable` | `true` |
| `cancel` | `none`。送った投稿は取り消せない |
| 同時に進める数 | 送り先ごとに 1。超えたら `CHAIN_BUSY` |

要求の項目は無い。

```text
discord-test
└─ discord-post      Discord に一度だけ送る
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `discord-post` | - | 必須 | なし (届いたことだけで足りる) | `discord-refused` (2xx 以外。再試行は 429 と 5xx だけ可。`effect` は `none`)、`discord-unreachable` (つながらないか、途中で切れた。再試行可。`effect` は `unknown`)。5 秒で終わらなければ `timed_out` (`effect` は `unknown`) | Discord の webhook | 未測定、上限 5 秒 |

- 深さは 2、単位は 2。並列の兄弟は無い。自動では送り直さない。
- 途中の結果は無い。webhook の URL は、`trace`、`message`、ログに入れない。
- 成功の `data`: `sent:真偽` (true)。`pending` の間は `data` を入れない。

| `code` | `retryable` | 条件 | 復旧 |
|---|---|---|---|
| `notification_disabled` | 0 | 通知が無効か、webhook が無い | 設定してから送る |
| `CHAIN_BUSY` | 1 | 同じ送り先の試し送りが動いている | 終わりを待つ |

根の失敗は `child-failed`。固有の状態は無い。受付、読み直し、期限は
[ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md) に従う。

| 入力・状況 | 期待結果 |
|---|---|
| Discord が 0.3 秒で受け取る | `succeeded` の応答一つ。push は無い |
| Discord が 3 秒で受け取る | 1 秒で `pending`、その後の push で `succeeded` |
| Discord が 404 を返す | `discord-post` は `failed` (`discord-refused`)、根は `failed` |
| 5 秒たっても応答が無い | `discord-post` は `timed_out` (`effect` は `unknown`)、根は `failed`。届いた可能性がある |

| 切り替え | 内容 |
|---|---|
| 今の口 | 送り終わるまで答えない。200 `{ok:true, message}`、無効なら 400 `notifications_disabled`、失敗なら 502 `webhook_test_failed`。失敗の答えには `ok:false` と `message` も付く。Node 版の失敗には `error` が無い |
| 今の相手 | `browser` (設定画面) |
| 変わること | 1 秒で必ず答える。失敗の種類が `error.kind` で分かる |
| 並べて動かす間 | 設定画面を新しい形に替えるまで今の口を残し、替えたら消す |

## config.notifications.discord.test

| 項目 | 内容 |
|---|---|
| 目的 | 設定画面が、停止と復旧の通知先に届くかを確かめる |
| 口 | `POST /api/v1/config/notifications/discord/test`。チェーン (未実装) |
| 使う相手 | `browser` |

残りは [試し送りの共通の形](#試し送りの共通の形)。

## config.notifications.package-audit.test

| 項目 | 内容 |
|---|---|
| 目的 | 設定画面が、パッケージ監査の通知先に届くかを確かめる |
| 口 | `POST /api/v1/config/notifications/package-audit/discord/test`。チェーン (未実装) |
| 使う相手 | `browser` |

残りは [試し送りの共通の形](#試し送りの共通の形)。
