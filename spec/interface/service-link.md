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

チェーンの受付そのものの拒否 (`CHAIN_CONFLICT`、`CHAIN_GONE`、`CHAIN_UNAVAILABLE` など) は、チェーンの番号 (`0x04`) のまま返す。
