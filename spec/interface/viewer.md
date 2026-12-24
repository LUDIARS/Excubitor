---
title: 統合ビューと公開の入口 の API
type: interface
service: excubitor
domain: viewer
status: draft
---

# 統合ビューと公開の入口 の API

統合ビューのワーカー (17334) の口と、公開の入口 (17336) が受けて中継する契約を扱う。書くのは、外から見える
path、拒否、変わる header だけである。業務の意味は [unified-viewer.md](../feature/unified-viewer.md)、
[viewer-dmz.md](../feature/viewer-dmz.md)、[viewer-monitor.md](../feature/viewer-monitor.md)、
[intrusion-request-filter.md](../feature/intrusion-request-filter.md) に置く。

確かめた版: e31a69f (2026-12-25、コードを読んだだけで、動かしていない)

## この文書で共通のこと

**[共通の決まり](common.md) は、`viewer.backend.refuse` のほかには当たらない。** どちらも本体とは別の listener で、
操作者の header、要求 ID、本体の error の形を使わない。

| 項目 | 統合ビュー (`excubitor-viewer`) | 公開の入口 |
|---|---|---|
| 待ち受け | `127.0.0.1:17334` (番号は catalog) | `127.0.0.1:17336` (番号は catalog)。設定があるときだけ開く |
| 認証 | 無し。Cloudflare Access が前にある前提 | 無し。Cloudflare が付ける header と、国・頻度・path で判断する |
| 要求の頭 | 16 KiB。受け取りは 65 秒まで | 16 KiB。受け取りは 15 秒まで |
| 要求の全体 | 95 秒まで。本文の大きさの上限は無い | 60 秒まで。本文の大きさの上限は無い |
| 相手の応答の頭を待つ時間 | 要求の始まりから 30 秒 | 何も動かない時間が 60 秒まで |
| 何も流れないときの切断 | 300 秒 | 60 秒 |
| 接続の数 | 1024。超えた接続は答えずに閉じる | 同じ |

- どちらも `CONNECT`、知らない method、`chunked` のほかの `transfer-encoding` は、答えずに接続を閉じる。
  `Host` の無い HTTP/1.1 は 400、`expect` が `100-continue` でなければ 417。
- 拒否の本文は JSON でなく、`text/plain` か空である。機械は HTTP の status だけで判断する。

### 答え方の `中継`

中継する口は、相手の応答を流れるままに返す。仕事を持たず、終わりを決めるのは相手なので、`単発` にも `チェーン` にも当たらない。
答え方の欄に `中継` と書く。中身の契約は、相手のサービスの定義に従う。SSE と WebSocket も切らずに通す。

## viewer.health.read

| 項目 | 内容 |
|---|---|
| 目的 | 監視する側が、ワーカーが今の一覧で答えられるかを確かめる |
| 口 | `GET /health` (17334) |
| 認証と認可 | 無し |
| 副作用 | なし |
| 使う相手 | `excubitor` (catalog の死活の確認) |

要求: 無し。成功の `data`: `{"ok":true,"component":"viewer-dmz"}`。

| HTTP | 本文 | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 503 | `Viewerの公開対象一覧を取得できません。` | 1 | 一覧のファイルが無い、壊れている、期限 (最後の更新から 30 秒) を過ぎた | 本体が動いているかを確かめる |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 本体が止まって 30 秒を過ぎた | 503。ワーカーは動いている |
| 本体が戻った | 再起動しなくても 200 に戻る |

## viewer.service.list

| 項目 | 内容 |
|---|---|
| 目的 | 統合ビューの画面が、選べるサービスを並べる |
| 口 | `GET /api/v1/viewer/services` (17334) |
| 認証と認可 | 無し |
| 副作用 | なし |
| 使う相手 | `browser` (統合ビュー) |

要求: 無し。成功の `data`: `services` に、次の形の配列。見せないサービスは、名前も理由も出さない。

| 項目 | 型 | 内容 |
|---|---|---|
| `code`、`name` | 文字列 | |
| `href` | 文字列 | `/viewer/apps/<code>/…` |
| `excludedReason` | 常に `null` | |
| `status` | `up`、`down`、`unknown` | 監視の状態を写したもの |

エラーは `viewer.health.read` の 503 と同じ。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 見せるサービスが無い | 200。Excubitor の監視の画面だけ |

## viewer.page.read

| 項目 | 内容 |
|---|---|
| 目的 | 利用者の browser が、統合ビューの外枠を開く |
| 口 | `GET /viewer/`、`/viewer/runtime.js`、`/viewer/storage.js`、`/assets/*` (17334) |
| 認証と認可 | 無し |
| 副作用 | なし |
| 使う相手 | `browser` |

要求: 無し。`GET /` と `GET /viewer` は `/viewer/` へ 308 で送る (`/` は query を残す)。
成功: ページは `text/html` で `referrer-policy: same-origin`、二つの script は `cache-control: no-store`。

| HTTP | 本文 | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 503 | `Viewerのフロントエンドをビルドしてください。` か一覧の文 | 0 | 画面のファイルが無い | 画面を build する |
| 404 | `Not found` | 0 | どの口にも当たらない。`GET`・`HEAD` のほかの method も、中継の口のほかでは 404 | - |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 管理の口 (`/api/v1/services` など) を 17334 で呼ぶ | 404。管理の口は、このワーカーに無い |

## viewer.monitor.read

| 項目 | 内容 |
|---|---|
| 目的 | 利用者が、外からサービスの稼働を見る (見るだけ) |
| 口 | `GET /viewer/apps/excubitor/` (画面)、`GET /viewer/apps/excubitor/snapshot` (17334) |
| 認証と認可 | 無し |
| 副作用 | なし |
| 使う相手 | `browser` (監視の画面。10 秒ごと) |

要求: 無し。どちらも `cache-control: no-store`。snapshot の `data`: `projects` に、`project_code`、`project_name`、`components` の配列。
component は次の項目だけを持つ。path、コマンド、環境変数、ログ、host 名は出さない。

| 項目 | 型 |
|---|---|
| `code`、`name`、`state` | 文字列 |
| `component`、`runtime`、`package_version`、`docker_id` | 文字列か `null` |
| `port`、`last_seen_at`、`health_checked_at` | 数か `null` |
| `git` | `{branch, hash, dirty}`。それぞれ `null` があり得る |
| `disabled`、`monitor_only`、`health_ok` | 真偽。`disabled` は省くことがあり、`health_ok` は `null` があり得る |
| `host` | 常に `null` |

| HTTP | 本文 | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 405 | `Method not allowed` | 0 | `GET`・`HEAD` でない | - |
| 404 | `Not found` | 0 | ほかの path | - |
| 503 | `Monitorの表示情報を取得できません。` か一覧の文 | 1 | 表示の情報が無い、一覧の期限切れ | 本体を確かめる |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| `POST /viewer/apps/excubitor/snapshot` | 405 |

## viewer.app.relay

| 項目 | 内容 |
|---|---|
| 目的 | 利用者の browser が、統合ビューの中でサービスの画面と API を使う |
| 口 | 全部の method の `/viewer/apps/:code/*` (17334)。答え方は `中継` |
| 認証と認可 | catalog で見せると決めたサービスだけ。別のアプリの画面から出た要求は、書くものを拒否し、読むものは cookie を外す |
| 副作用 | 相手のサービスによる |
| 使う相手 | `browser` |

要求の決まり:

- `:code` は一覧にあるもの。転送先は一覧の loopback の URL だけで、要求の中の URL や port は使わない。
- `/viewer/apps/:code` (末尾の `/` なし) は、`/` を足した所へ 308 で送る。
- 元の path に `%2f`、`%5c`、`%00`、`\` があれば断る。`..` を解いた後に `/viewer/apps/:code/` の下に無ければ断る。
- 別のアプリかどうかは、`sec-fetch-site: same-origin` の要求の `referer` で決める。
- 相手に送らない header: `authorization`、`forwarded`、`x-forwarded-*`、`x-real-ip`、`cf-*`、`x-excubitor-*`、ほかのサービスの cookie。
  足す header: `x-forwarded-prefix` (`/viewer/apps/:code`)。`host` は相手のもの。`origin` は変えない。

応答は、相手の status と本文を返す。変わるのは次の点だけ。

- `text/html`、JavaScript、`text/css` は 16 MiB まで全体を読み、URL を `/viewer/apps/:code` の下に書き換える。ほかは流れるままに返す。
- cookie の名前と path、`location` を統合ビューの中のものに変える。`cache-control: no-store`、`referrer-policy: same-origin` を付ける。
  `service-worker-allowed`、`clear-site-data`、`alt-svc` は外す。

| HTTP | 本文 | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `Invalid Viewer path` | 0 | path の決まりに合わない | - |
| 403 | `Service workers are disabled inside Viewer` | 0 | `service-worker: script` | - |
| 403 | `別のアプリからの要求は受け付けません` | 0 | 別のアプリからの、`GET`・`HEAD` でない要求 | そのアプリの画面から出す |
| 404 | `このサービスはViewerの対象外、またはWeb入口が未登録です。` | 0 | 一覧に無い | catalog で見せる設定をする |
| 405 | `Method not allowed` | 0 | `TRACE` | - |
| 502 | `このサービスへ接続できません。…` | 読むだけなら 1 | 相手につながらない、30 秒で応答の頭が来ない | 相手の稼働を確かめる。書く要求は、届いたかどうか分からない |
| 502 | `Viewer document exceeds rewrite limit` | 0 | 書き換える本文が 16 MiB を超える | - |
| 503 | 一覧の文 | 1 | 一覧が無い、期限切れ | 本体を確かめる |

ワーカーは状態を持たない。

| 入力・状況 | 期待結果 |
|---|---|
| SSE を開く | 流れ続ける。300 秒何も来なければ切れる |
| アプリ A の画面から、アプリ B へ `fetch` で `POST` | 403。B に届かない |
| 相手が 30 秒考える `POST` | 502。相手では処理が続いていることがある |

## viewer.app.connect

| 項目 | 内容 |
|---|---|
| 目的 | 利用者の browser が、統合ビューの中でサービスの WebSocket を使う |
| 口 | WebSocket `/viewer/apps/:code/*` (17334)。答え方は `中継` |
| 認証と認可 | catalog で見せると決めたサービスだけ。別のアプリの画面からかどうかは見分けない |
| 副作用 | 相手のサービスによる |
| 使う相手 | `browser` |

要求: 握手の path の決まりと header は `viewer.app.relay` と同じ。cookie は、そのサービスの分だけを送る。

| HTTP (握手) | `retryable` | 条件 |
|---|---|---|
| 404 | 0 | 一覧に無い、path が違う。`excubitor` も同じ |
| 502 | 1 | 相手につながらない |
| 503 | 1 | 一覧が無い、期限切れ |
| 答えずに切断 | 0 | path に使えない文字がある |

拒否の本文は空。つながった後は、どちらかが閉じると両方を閉じる。開いている接続は、一覧の期限が切れても残る。

| 入力・状況 | 期待結果 |
|---|---|
| ワーカーを止める | 開いている WebSocket が全部切れる |

## viewer.backend.refuse

| 項目 | 内容 |
|---|---|
| 目的 | 管理の口 (17332) に、統合ビューの path を出さないことを固定する |
| 口 | 全部の method の `/viewer`、`/viewer/*`、`/api/v1/viewer/*` (17332) |
| 認証と認可 | 共通。`/viewer*` には当たらず、`/api/v1/viewer/*` は確認を通ってから 404 になる |
| 副作用 | なし |
| 使う相手 | 無し。呼んではいけない |

要求: 読まない。応答は、いつも 404 で、本文は `text/plain` の `404 Not Found`。Node の子へも渡さない。`retryable` は 0、復旧は 17334 を使うこと。
読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| `GET http://127.0.0.1:17332/viewer/` | 404 |
| `POST /api/v1/viewer/services` に `content-type` が無い | 415 (共通の確認が先) |

## ingress.request.relay

| 項目 | 内容 |
|---|---|
| 目的 | 公開 host への要求を全部受け、守りの判断を通ったものだけを、決めた相手へ渡す |
| 口 | 全部の method と path、WebSocket (17336)。答え方は `中継` |
| 認証と認可 | 下の判断だけ。利用者の認証は、相手のサービスか Cloudflare Access が持つ |
| 副作用 | あり。全部の要求を、アドレスと path を伏せた記録に残す。断ったときは通知を送ることがある |
| 使う相手 | `cloudflared` (Tunnel) だけ |

要求の決まり:

- `Host` はちょうど一つで、設定した経路の key (経路の識別か hostname) と同じ。経路ごとに相手は一つで、要求では選べない。
- 要求の行の path は `/` で始まり、`//` で始まらず、8192 バイト以内。
- 送り元のアドレスと国は、Cloudflare が付ける `cf-connecting-ip` と `cf-ipcountry` で読む。

断る理由。**理由は応答に書かない。** 記録にだけ残す。

| 記録の理由 | 条件 |
|---|---|
| `invalid_identity` | `cf-connecting-ip` が IP でない |
| `unknown_country`、`foreign_country` | 国が分からない、許す国でない。設定で例外にした path と header か送り元は通る。Tor は例外にしない |
| `exploit_path` | path を解いた結果が `..`、`.env`、`.git`、`/etc/passwd` などに当たる |
| `request_burst` | 1 分あたりの要求が上限 (既定 600) に達した |
| `temporary_limit` | サービスごとの頻度の制限の間 |
| `capacity_exceeded` | 1 分に数える相手が 10000 を超えた |

| 応答 | `retryable` | 条件 |
|---|---|---|
| 403。本文は空、接続を閉じる | 0 | 要求ごとに断る設定 (`request-filter`) で、上のどれかか、経路が無い |
| 503。本文は空、接続を閉じる | 0 | 入口ごと閉じる設定 (`site-cutoff`) で、上のどれか、経路が無い、または前の事件で閉じたまま |
| 答えずに切断 | 0 | 断った WebSocket。`websocket` でない upgrade |
| 502。本文は空、接続を閉じる | 読むだけなら 1 | 相手につながらない、応答が無い |
| 接続できない | - | 設定が無い、起動の途中か失敗、停止中。守れない入口は開かない |

通したときは、要求の path、query、header、本文を変えずに相手へ送る。変えるのは `host` (相手のもの) と、接続の header だけ。応答の中身も変えない。

状態を持つのは `site-cutoff` のときだけである。

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| `armed` | 断る理由に当たる、認証の失敗が 1 分の上限 (既定 20) に達する、記録を書けない | 事件を記録し、開いている接続を全部閉じ、Tunnel の経路も閉じる | `blocked` | 503 | 人が復旧の手順を行う。API では解けない |
| `blocked` | どの要求でも | 無し | 変更なし | 503 | 同じ |

`request-filter` では、断るのはその要求だけで、入口は開いたままにする。相手の 401・403 と 404 が多いときも記録する
(サービスごとの制限を有効にした設定では、しばらく断る)。

| 入力・状況 | 期待結果 |
|---|---|
| 許す国から、設定した host へ | 相手の応答がそのまま返る |
| `/%2e%2e/.env` | 403 か 503。相手に届かない |
| 知らない `Host` | 403 か 503 |
| 本体を止める | 入口も閉じる。Cloudflare の側の失敗として見える |
