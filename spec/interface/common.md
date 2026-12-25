---
title: API に共通する決まり
type: interface
service: excubitor
domain: http-api
status: draft
---

# API に共通する決まり

`127.0.0.1:17332` の HTTP の口すべてに当てはまる契約を定める。各定義には、ここと違う点だけを書く。
一覧は [README.md](README.md)、書き方は [FORMAT_API.md](https://github.com/LUDIARS/AIFormat/blob/main/FORMAT_API.md)、
チェーンの意味は[ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md)に従う。

確かめた版: e31a69f (2026-12-25、コードを読んだだけで、動かしていない)

## 入口

| 項目 | 内容 |
|---|---|
| 待ち受け | `127.0.0.1` だけ。port は `EXCUBITOR_PORT`、既定は 17332。外からは公開の入口 ([viewer.md](viewer.md)) を通る |
| 版 | 契約の版は 1。path の `/api/v1` と同じ。項目を足すのは互換で、読む側は知らない項目を無視する。項目の意味、型、必須、`error` の値を変えるときは版を上げる |
| `waitMs` | 1000。違う API は定義に理由を書く |
| 本文 | UTF-8 の JSON |
| ほかの port | 17334 (画面のまとめ)、17335 (ほかの拠点)、17336 (公開の入口)、17337 (リモート MCP) は、それぞれの定義に書く |

`/api/*` と `/mcp` は、次の順に確かめてから処理へ渡す。`/health` と `/.well-known/*` は確かめない。

| 順 | HTTP | `error` | 条件 |
|---|---|---|---|
| 1 | 403 | `invalid_host`、`invalid_origin`、`cross_site_request` | `Host`、`Origin`、`Sec-Fetch-Site` が、同じ PC か許した公開の host のものでない |
| 2 | 401 | `access_required` | 公開の host への要求で、Cloudflare Access の JWT (`cf-access-jwt-assertion`) が無いか検証できない |
| 3 | 415 | `json_required` | GET、HEAD、OPTIONS 以外で、`content-type` が `application/json` でない |

- **3 は、本文が無い要求にも当てはまる。** `POST` も `DELETE` も、本文が無くても `content-type: application/json` を付ける。
  本文の項目が無い API には `{}` を送るとよい。TS 版の本体も同じに動く (2026-12-25、`hono` 4 と `@hono/node-server` 1.19.17 の組で、
  本文の無い `POST` と `DELETE` を送って確かめた)。
- 上の確認のほかに資格が要る API は、定義に書く。

## 認証と認可

口に届くかどうかは上の確認で決まり、届いた後は、人を区別しない。別の資格が要ると定義に書いた API を除き、どの人も同じ API を使える。

画面から始めたチェーンの持ち主は、空とする (AIFormat の
[利用者を確かめない口](https://github.com/LUDIARS/AIFormat/blob/main/protocol/chain-carriage.md#利用者を確かめない口))。
この口に届く人は、誰でもどのサービスも起動、停止でき、操作の一覧と結果も全員に見える。互いのチェーンを読み、取り消しても、
できることは増えないためである。人ごとに使える操作を分けるときは、チェーンの持ち主も同じ単位に変える。

## 要求と応答の決まり

| 項目 | 内容 |
|---|---|
| 操作者 | `x-excubitor-actor`。無ければ `anonymous` として記録する。名乗りであり、認証ではない |
| 要求の番号 | `x-request-id`、無ければ `x-correlation-id`。どちらも無ければ本体が作る。応答の `x-excubitor-request-id` に返す |
| HEAD | GET の口が答える |
| 知らない path | 移行の間は、Node の本体へ中継する。`/api/v1/internal/native/*` だけは 404。移行が終わったら 404 `not_found` にする |
| 例外 | 500 `{"error":"internal_server_error","message":文}` |
| 時刻 | 定義に書かなければ、UNIX エポックからのミリ秒の整数 |

## 大きさと時間の上限

| 対象 | 上限 | 超えたとき |
|---|---|---|
| 要求の頭 | 64KiB | 431 |
| 要求の本文 | 64MiB。小さい上限を持つ API は定義に書く | 413 |
| 同時の接続 | 256。購読も一つに数える | 503 `too_many_connections`。TLS の口では、応答を返さずに閉じる |
| 要求を読む間 | 65 秒 | 接続を閉じる |
| 応答を作る間 | API ごとの `timeoutMs` | 定義に書く |

## error の形

今の口は `{"error":"<符号>"}` を返し、API によって `message` か `detail` が付く。符号は小文字とアンダースコアで書く。

- 呼ぶ側は `error` だけで分ける。`message` と `detail` は人が読むもので、決まった形を持たない。
- `retryable` は、定義の表の値である。応答には入らない。`1` でも、副作用のある要求をそのまま送り直さない。
  先に対象の状態を読む。
- 今の口には、HTTP 200 で失敗を返すものがある。その API の定義に書く。

## 答え方

| 語 | 意味 |
|---|---|
| `単発` | 応答一つで終わる。自分の DB、メモリ、小さいファイルだけで答える |
| `チェーン` | ほかの物の完了を待つ。画面へは AIFormat の[チェーンの運び方](https://github.com/LUDIARS/AIFormat/blob/main/protocol/chain-carriage.md)で運ぶ |
| `チェーン (未実装)` | 上と同じ。木の形と値だけを定義してあり、コードは「切り替え」の表の「今の口」のまま動く |
| `購読 (SSE)` | つないでいる間、起きたことを流し続ける。終わりが無いので、期限も無い |
| `中継` | 中身を見ずにほかのサービスへ渡す。期限と副作用は、渡した先に従う |
| `ツールに従う` | MCP の口。呼ぶツールの答え方になる |

後の 3 つは FORMAT_API.md の一覧に無い語で、この文書だけの補いである。

## チェーンに共通する値

定義に書かなければ、次に従う。

| 項目 | 値 |
|---|---|
| 封筒、`ReadChain`、`CancelChain`、push | ステートフルプロセスチェーンの版 1 |
| 受け付ける前の拒否の符号 | 今の `error` と同じ値。`ctx` と識別、読み直しと取消の error は `CHAIN_*`。同じ対象の仕事が動いている、上限に達した、という拒否は、定義に符号があればそれ、無ければ `CHAIN_BUSY` |
| サービス間で運ぶとき | `Execute` で運ぶ操作だけ、[service-control.md](service-control.md) の表のとおりに番号のある `code` へ直す |
| 子の終わり方 | 書いていない単位は必須。並列の兄弟は、一つが失敗しても最後まで進める |
| `trace` に入れないもの | 秘密の値、資格、環境変数の値、コマンドの出力の全体、手元の path。出力は末尾の決めた長さだけを、秘密を伏せてから入れる |
| 台帳 | `durable` が `true` の API は、`data/excubitor.sqlite` に単位の行を書いてから封筒を送る。保存してはいけない値を返す API は `status-only` とし、識別と単位の状態だけを残す。開くのは一つのプロセスだけで、lock を取れない間、チェーンの口は `CHAIN_UNAVAILABLE` を返す ([記録の持ち主](../feature/service-chain.md#記録の持ち主)) |
| 本体の再起動 | 前のプロセスが止まってから読み戻す。続きを進める API は定義に書く。ほかは、動いていた単位を `failed` (`interrupted`、`effect` は `unknown`) で終える |
