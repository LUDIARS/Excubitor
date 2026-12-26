---
title: ほかのサービスへの自分の契約
type: interface
service: excubitor
domain: service-chain
status: draft
---

# ほかのサービスへの自分の契約

サービス間の接続で受ける操作のうち、[Concordia からの実行](service-execute.md) (`0x03`) で運べないものの番号と、共通の決まりを定める。
操作の意味と結果は、それぞれの定義に書く。運び方は
[サービス間 transport](https://github.com/LUDIARS/AIFormat/blob/main/protocol/service-transport.md)、続きの受け取り方は
[ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md)に従う。

C++ 版だけにある。

| 番号 | 操作 | 定義 | 相手に要る権限 (`service_scopes`) | 経路 |
|---|---|---|---|---|
| `0x0d01` | `secrets.resolve` | [secrets.md](secrets.md#サービス間の接続での形) | `secret:read` | 同じ PC だけ |
| `0x0d02` | `site.operation.request` | [下](#siteoperationrequest) | 無し。操作ごとの許可で決める | 拠点の間 |
| `0x0d03` | `site.grant.renew` | [下](#sitegrantrenew) | 無し。頼んだ物の控えで決める | 拠点の間 |

- 契約の番号は `0x0d`、`contractVersion` は 1。番号は AIFormat の台帳へ登録するまでの仮の割り当てである。
- 接続、認証、開く条件、`subjectAuth` の扱い、記録は、[service-execute.md の共通](service-execute.md#この文書で共通のこと)と同じ。
- 要求は `ctx` と、操作の定義にある項目だけ。知らない項目があれば断る。
- チェーンの続きは `ReadChain` (`0x0401`) で読む。`CancelChain` は、操作の定義に取消があるときだけ受ける。

| 番号 | `code` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| `0x0d01` | `EXCUBITOR_VERSION_UNSUPPORTED` | 0 | `contractVersion` が違う | 部品を上げる |
| `0x0d02` | `EXCUBITOR_UNAUTHENTICATED` | 0 | 資格が違うか切れている、または受けない経路 | 資格を取り直す |
| `0x0d03` | `EXCUBITOR_INVALID_ARGUMENT` | 0 | `ctx` か項目が定義と違う | 要求を直す |
| `0x0d04` | `EXCUBITOR_FORBIDDEN` | 0 | 権限が無い | Cernere の登録に権限を足す |
| `0x0d05` | `EXCUBITOR_BUSY` | 1 | 操作の同時の上限か、接続の上限 | 時間を置いて出し直す |
| `0x0d06` | `EXCUBITOR_UNAVAILABLE` | 1 | 内部の失敗 | 時間を置く |
| `0x0d07` | `EXCUBITOR_REJECTED` | 理由による | 操作の前提が合わない | 理由ごとの定義を見る |

`diagnostics` の先頭に `code` があれば、それが操作の定義にある理由の語 (`operation_grant_required` など)。無ければ番号だけで決まる。

チェーンの受付そのものの拒否 (`CHAIN_CONFLICT`、`CHAIN_GONE`、`CHAIN_UNAVAILABLE` など) は、チェーンの番号 (`0x04`) のまま返す。

## site.operation.request

| 項目 | 内容 |
|---|---|
| 目的 | ほかの拠点が、この拠点の操作を頼む ([operation.remote.request](operations.md#operationremoterequest) のチェーンの形) |
| 口 | `0x0d02`。チェーン。`link` を設定した拠点だけ |
| 認証と認可 | 接続の相手が、設定の `link.service` の拠点であること。`grant` が、その操作と対象の許可で、接続の相手の鍵に結び付いていること |
| 副作用 | あり |
| 使う相手 | `excubitor` (ほかの拠点) |
| `waitMs` / `timeoutMs` | 1000 / [操作ごとの値](operations.md#操作ごとの単位) |
| `retainMs` / `durable` / `cancel` | 3600000 / `true` / `none` |
| 同時に進める数 | [operation.request](operations.md#基本) と同じ枠 |

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `ctx` | チェーンの文脈 | 必須 | 共通 |
| `grant` | 文字列 | 必須 | Cernere が出した、この操作だけの token。同じ要求かを比べる値には入れない |
| `request` | map | 必須 | [operation.request の要求](operations.md#要求) |

木は [operation.request](operations.md#操作ごとの単位) と同じで、最初に `authorize` が付く。`data` も同じ。

| 番号 | 理由 | `retryable` | 条件 |
|---|---|---|---|
| `0x0d04` | `peer_not_registered` | 0 | 接続の相手が `link` のある有効な拠点でない |
| `0x0d04` | `workload_authentication_failed`、`invalid_workload_proof` | 0 | 許可が無効か失効した、別の鍵の物 |
| `0x0d04` | `operation_grant_required` | 0 | 許可がこの操作か対象の物でない |
| `0x0d06` | `authority_unavailable`、`mesh_security_unavailable` | 1 (設定が無ければ 0) | Cernere から判定が返らない、設定が読めない |
| `0x0d05` | `operation_busy`、`daily_update_active` | 1 | 場所が空いていない |
| `0x0d07` | [operation.request の `error`](operations.md#応答とエラー) | 表のとおり | 対象や checkout の状態 |

| 入力・状況 | 期待結果 |
|---|---|
| 別の操作の許可を付けた | `operation_grant_required`。何も始まらない |
| 同じ `ctx` で、期限の切れた許可を付けて送り直す | 今の封筒。許可は受け付けるときと実行の直前に確かめ、読み直しでは見ない |

## site.grant.renew

| 項目 | 内容 |
|---|---|
| 目的 | 受けた拠点が、待つ間に切れた許可を、頼んだ拠点から取り直す ([operation.remote.reauthorize](operations.md#operationremotereauthorize) の代わり) |
| 口 | `0x0d03`。単発 |
| 認証と認可 | 接続の相手が、頼んだ先の拠点であること。頼んだ物の控えと全部の項目が同じで、まだ使っていないこと |
| 副作用 | あり。控えを使い切る |
| 使う相手 | `excubitor` (ほかの拠点)。12 秒待つ |

要求は `operation_id` (`chain:<chain>:<call>`)、`action`、`resource`、`request_digest`。全部必須。成功は `grant:文字列`。受け取った側は、受付のときと同じに確かめてから使う。

| 番号 | 理由 | `retryable` | 条件 |
|---|---|---|---|
| `0x0d04` | `peer_not_registered`、`approval_not_found` | 0 | 相手が違う、頼んでいない、使い切った、24 時間を過ぎた |
| `0x0d06` | `authority_unavailable` | 1 | Cernere から新しい許可が出ない |

| 入力・状況 | 期待結果 |
|---|---|
| 同じ控えで二度目 | `approval_not_found` |
