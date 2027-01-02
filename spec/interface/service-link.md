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
| `0x0d04` | `site.bundle.create` | [下](#sitebundlecreate) | 無し。`bundle` の許可で決める | 拠点の間 |
| `0x0d05` | `site.file.read` | [下](#sitefileread) | 無し。その相手のために置いた物だけ | 拠点の間。Colab の成果は `concordia` が同じ PC から |
| `0x0d06` | `site.build.request` | [下](#sitebuildrequest) | 無し。操作の許可で決める | 拠点の間 |
| `0x0d07` | `site.build.read` | [下](#sitebuildread) | 無し。`monitor` の許可で決める | 拠点の間 |
| `0x0d08` | `aws.job.submit` | [aws-compute.md](aws-compute.md#awsjobsubmit) | `concordia` だけ。`compute:control` | 同じ PC だけ |
| `0x0d09` | `aws.job.read` | [aws-compute.md](aws-compute.md#awsjobread) | 同上 | 同じ PC だけ |
| `0x0d0a` | `aws.job.cancel` | [aws-compute.md](aws-compute.md#awsjobcancel) | 同上 | 同じ PC だけ |
| `0x0d0b` | `aws.target.list` | [aws-compute.md](aws-compute.md#awstargetlist) | 同上 | 同じ PC だけ |
| `0x0d0c` | `colab.peer.job.submit` | [colab.md](colab.md#colabpeerjobsubmit) | 同上 | 同じ PC だけ |
| `0x0d0d` | `colab.peer.job.read` | [colab.md](colab.md#colabpeerjobread) | 同上 | 同じ PC だけ |
| `0x0d0e` | `colab.peer.job.cancel` | [colab.md](colab.md#colabpeerjobcancel) | 同上 | 同じ PC だけ |
| `0x0d0f` | `colab.peer.job.collect` | [colab.md](colab.md#colabpeerjobcollect) | 同上 | 同じ PC だけ |
| `0x0d10` | `revisor-build.dispatch` | [operations.md](operations.md#revisor-builddispatch) | 同上 | 同じ PC だけ |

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

要求は `operation_id` (`chain-` と、`<chain>:<call>` の SHA-256)、`action`、`resource`、`request_digest`。全部必須。成功は `grant:文字列`。受け取った側は、受付のときと同じに確かめてから使う。

| 番号 | 理由 | `retryable` | 条件 |
|---|---|---|---|
| `0x0d04` | `peer_not_registered`、`approval_not_found` | 0 | 相手が違う、頼んでいない、使い切った、24 時間を過ぎた |
| `0x0d06` | `authority_unavailable` | 1 | Cernere から新しい許可が出ない |

| 入力・状況 | 期待結果 |
|---|---|
| 同じ控えで二度目 | `approval_not_found` |

## site.bundle.create

[`federation.git-bundle.read`](federation.md#federationgit-bundleread) のチェーンの形。目的、木、`data` はそこに書く。`link` のある拠点の間で使う。

| 項目 | 内容 |
|---|---|
| 口 | `0x0d04`。チェーン |
| 認証と認可 | [`site.operation.request`](#siteoperationrequest) と同じ確かめ方で、`bundle` と `repository:<owner/name>` の許可 |
| `waitMs` / `timeoutMs` | 1000 / 910000 |
| `retainMs` / `durable` / `cancel` | 3600000 / `false` / `none` |

要求は `ctx`、`grant` (必須)、`repo` (必須、`owner/name`)。理由は `peer_not_registered`、`bundle_grant_required` など [`site.operation.request`](#siteoperationrequest) と
同じ語で、同じ repo の bundle を作っている途中なら `0x0d05`。

## site.file.read

封筒に入らない大きさの中身を、置いた側から少しずつ読む。

| 項目 | 内容 |
|---|---|
| 口 | `0x0d05`。単発。30 秒待つ |
| 認証と認可 | `ref` を渡した相手だけ。bundle では、最初の一つを読むときに `grant` をもう一度確かめる |
| 副作用 | なし |

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `ref` | 文字列 | 必須 | 置いた側が付けた名前。推測できない 64 文字 |
| `offset` | 整数 | 必須 | 0 から。最初は必ず 0 |
| `grant` | 文字列 | 中身による | `offset` が 0 のときだけ見る |

成功は `data` (base64、元の大きさで 512KiB まで) と `last:真偽`。読む側は、先に知らされた `bytes` と `sha256` を最後に確かめ、違えば捨てる。
置いた物は、15 分読まれなければ消える。一つの相手に 8 つまでで、超えたら古い物から消える。

| 番号 | 理由 | `retryable` | 条件 |
|---|---|---|---|
| `0x0d04` | `file_not_held` | 0 | 無い、消えた、ほかの相手の物 |
| `0x0d04` | `file_not_opened`、`invalid_offset` | 0 | 最初を読まずに続きを頼んだ、終わりより後ろ |
| `0x0d04` | 許可の理由 | 0 | `grant` が通らない |

## site.build.request

[`revisor-build.remote.request`](operations.md#revisor-buildremoterequest) のチェーンの形。目的、木、依頼の決まりはそこに書く。

| 項目 | 内容 |
|---|---|
| 口 | `0x0d06`。チェーン。頼む側は受付を 60 秒待つ |
| 認証と認可 | [`site.operation.request`](#siteoperationrequest) と同じ確かめ方で、`operation:revisor-build` の許可。実行の直前にも確かめる |
| `retainMs` / `durable` / `cancel` | 3600000 / `true` / `none` |

要求は `ctx`、`grant`、`payload:{ ref, bytes, sha256 }`。`payload` は今の口の本文で、受ける側が頼んだ拠点から [`site.file.read`](#sitefileread) で取る。
同じ要求かは `sha256` で比べる。場所が空いていなければ、断らずに列で待つ。理由の語は今の口の `error` と同じ。同じ依頼が別の `ctx` で前に来ていれば
`0x0d07` の `build_known_already` で、続きは `site.build.read` で読む。

## site.build.read

[`revisor-build.remote.read`](operations.md#revisor-buildremoteread) と同じもの。

| 項目 | 内容 |
|---|---|
| 口 | `0x0d07`。単発。60 秒待つ |
| 認証と認可 | `monitor` の許可があり、頼んだ拠点であること |

要求は `grant` と `id`。成功は `operation` の要約と、終わっていれば `result` と `log:{ ref, bytes, sha256 }`。ログは [`site.file.read`](#sitefileread) で取る。
理由は `forbidden`、`not_found`、`build_result_unavailable`。
