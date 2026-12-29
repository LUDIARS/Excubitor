---
title: Concordia からの実行の口
type: interface
service: excubitor
domain: service-chain
status: draft
---

# Concordia からの実行の口

Concordia が、サービスの起動、再起動、停止を頼み、進み具合と結果を受け取る口を定める。
形の正本は AIFormat の[サービス共通操作契約](https://github.com/LUDIARS/AIFormat/blob/main/protocol/service-operations.md) (版 2)、
運び方は[サービス間 transport](https://github.com/LUDIARS/AIFormat/blob/main/protocol/service-transport.md)、続きの受け取り方は
[ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md) (版 1) にある。
ここには、Excubitor が決めた値と、正本が受け手に任せていることだけを書く。操作の意味、単位、時間は
[service-control.md](service-control.md#サービスの操作に共通すること) に書く。

C++ 版だけにある。確かめた版: 枝 `native/b3-service-execute`。

## この文書で共通のこと

| 項目 | 内容 |
|---|---|
| 相手 | `concordia` だけ。ほかのサービスには `FORBIDDEN`。`browser` と `browser-guest` を名乗る相手は接続させない |
| 運び方 | Celeritas (wire v4、`ludiars-service/4`)。同じ PC では名前付きパイプか AF_UNIX で、port は使わない。名前は `excubitor`。別の PC からの待受はまだ開かない |
| 認証 | Cernere の[サービス間の接続](https://github.com/LUDIARS/Cernere/blob/main/spec/interface/service-link.md)のとおり。接続は、登録した公開鍵の指紋で相手を決める。`serviceAuth` は Cernere が出した `excubitor` 宛ての資格で、要求ごとに確かめる |
| 認可 | 相手が `concordia` であること。`Execute` には、さらに Cernere の登録の `service_scopes` に `service:control` が要る。どちらかを欠けば `FORBIDDEN` |
| 開く条件 | 設定に [`serviceLink`](../feature/service-chain.md#サービスへの口) があるときだけ。無ければ、ほかの口の動きは何も変わらない |
| `subjectAuth` | 使わない。付いていれば `UNAUTHENTICATED` (失効を確かめる手段がまだ無い) |
| `contractVersion` | `Describe`、`Execute`、`GetStatus`、`GetResult`、`Cancel` は 2。`ReadChain` と `CancelChain` は 1 |
| 記録 | 受付は `data/excubitor.sqlite` に保存してから答える。[記録の持ち主](../feature/service-chain.md#記録の持ち主)でない間は、`Describe` のほかを `UNAVAILABLE` (`ReadChain` は `CHAIN_UNAVAILABLE`) で断る |

| 番号 | 操作 | 使い方 |
|---|---|---|
| `0x0301` | `Describe` | 宣言と `declRev` を受け取る |
| `0x0302` | `Execute` | 起動、再起動、停止を始める |
| `0x0303` | `GetStatus` | `kick` から今の状態を引く |
| `0x0304` | `GetResult` | `kick` から確定した結果を引く |
| `0x0305` | `Cancel` | 途中では `CANCEL_UNSUPPORTED`。止められる仕事は無い |
| `0x0401` | `ReadChain` | 切れた後に、封筒の続きを受け取る |
| `0x0402` | `CancelChain` | `Execute` で始めたチェーンには `CHAIN_CANCEL_UNSUPPORTED`。[自分の契約](service-link.md)のチェーンは、その定義に従う |

## 宣言

`Describe` が返す `catalog` は [capabilities.json](capabilities.json) と同じ値である。`declRev` は、その決定的 CBOR の SHA-256。

- `target.pin` は、宣言のとおりに `service: excubitor`、`subject`、`version: 1.0.0`、`revision`、`declRev`、`contractVersion: 2` を入れる。
  `declRev` を設定に書き写さず、操作を始める前に `Describe` で受け取る。Excubitor が新しくなって宣言が変われば、前の `pin` の新しい
  `Execute` は `PIN_MISMATCH` になる。受付済みのものは、前の `pin` のまま読める。
- `wantedRev` は、今の `declRev` だけを扱う。
- `resource` は `code`。`scopes` の `service.control` は、Cernere の登録では `service:control` と書く。

## excubitor.describe

| 項目 | 内容 |
|---|---|
| 目的 | Concordia が、頼める操作と `pin` に入れる値を知る |
| 口 | `Describe` (`0x0301`)。`単発` |
| 副作用 | なし |
| `waitMs` | 1000 |

要求は正本の表のとおり。応答は `catalog`、`declRev`。`service` が `excubitor` でなければ `NOT_FOUND`、`wantedRev` が今の `declRev` でなければ `VERSION_UNSUPPORTED`。

## excubitor.execute

| 項目 | 内容 |
|---|---|
| 目的 | 人か Concordia が始めたサービスの操作を、終わりまで見届ける |
| 口 | `Execute` (`0x0302`)。`チェーン` |
| 副作用 | あり |
| `waitMs` / `timeoutMs` | 1000 / `service.start` と `service.restart` は 2400000、`service.stop` は 90000 |
| `retainMs`、`durable`、`cancel` | 3600000、`true`、`none` |

### 要求

```json
{
  "ctx": { "tenant": "ludiars", "project": "services", "chain": "c-81", "call": "1.1", "unitLimit": 7 },
  "target": {
    "pin": { "service": "excubitor", "subject": "service.restart", "version": "1.0.0", "revision": 1, "declRev": "<hex 64 桁>", "contractVersion": 2 },
    "kick": "k-81-1", "attempt": 1
  },
  "origin": { "by": "person", "root": "confirm-42", "run": "confirm-42", "step": "start", "entry": "confirm" },
  "idem": "confirm-42.start", "inputHash": "<hex 64 桁>",
  "args": { "code": "memoria", "build": "never" },
  "acceptBy": "2026-12-26T03:00:30.000Z", "deadline": "2026-12-26T03:42:00.000Z", "waitMs": 1000
}
```

| 項目 | Excubitor での扱い |
|---|---|
| `ctx.tenant`、`ctx.project` | 識別の一部として使うだけで、値は決めない。同じ操作の出し直しと、後の `GetStatus` などでは同じ値にする。Cernere の資格には照らす項目が無い |
| `ctx.unitLimit` | `service.start` と `service.restart` は 7 以上、`service.stop` は 3 以上。足りなければ `CHAIN_LIMIT_EXCEEDED` (`0x0406`) |
| `ctx.waitMs`、`ctx.deadline`、`ctx.parentCall` | 付けたら `INVALID_ARGUMENT`。待ちと期限は `ctx` の外に書く |
| `target.attempt` | 1 だけ (`maxAttempts` が 1)。2 以上は `PRECONDITION_FAILED`。失敗の後にもう一度頼むときは、新しい `idem` と `kick` で出す |
| `origin` | [始まり方](service-control.md#execute-の始まり方)のとおり。権限には使わず、記録に残す |
| `args.code` | 必須。catalog のサービスコード。`excubitor` と `excubitor-viewer-dmz` は `FORBIDDEN` |
| `args.build` | 任意。`auto` (既定) か `never`。自分でビルドした後なら `never`。`service.stop` に付けたら `INVALID_ARGUMENT` |
| `waitMs` | 1000 より長ければ 1000 とみなす |
| `deadline` | `timeoutMs` より先なら `timeoutMs` で打ち切る。短くすると途中で `timed_out` になる。仕事は止まらず、効果は `unknown` になるので、宣言の `timeoutMs` に通信の分を足した時刻にする |
| `approvalId` | 要らない。付いていても見ない (同じ要求かどうかの比較には入る) |
| `previousKick` | 前の `Execute` が受付の前に断られたときに付ける。同じ `idem` でよい |

`inputHash` は、次の map の決定的 CBOR の SHA-256 (小文字 hex) とする。計算し直して合わなければ `INVALID_ARGUMENT`。

```json
{ "tenant": "…", "project": "…", "requester": "concordia", "subject": "service", "run": "…", "step": "…", "pin": { }, "args": { } }
```

`subject` は実行主体で、利用者のいない要求では `service` という決まった語。`pin` と `args` は、要求に入れたものと同じ map。

### 封筒

応答、push、`ReadChain` の応答の封筒は、どれも `data` に `snapshot` と、終端のときだけ `result` を入れる。`trace` は
[単位](service-control.md#単位)のとおり。

```json
{
  "chain": "c-81", "call": "1.1", "seq": 14, "chainState": "succeeded",
  "data": {
    "snapshot": { "execution": "ex-…", "status": "succeeded", "seq": 14, "observedAt": "…Z", "effect": "committed", "cancelPending": false, "resultId": "ex-….result" },
    "result": {
      "id": "ex-….result", "origin": { "by": "kick", "kick": "k-81-1" }, "attempt": 1, "status": "succeeded",
      "startedAt": "…Z", "finishedAt": "…Z", "effect": "committed",
      "outcome": "restarted", "refs": { "code": "memoria", "changed": true, "running": true, "pid": 4120, "git-hash": "1cab84038a6d", "health": "ok" }, "entities": []
    }
  },
  "trace": []
}
```

| 項目 | 内容 |
|---|---|
| `snapshot.seq` | 根の行の `seq`。封筒の `seq` ではない |
| `snapshot.observedAt` | その封筒を作った時刻 |
| `snapshot.effect` | 始まる前は `none`、途中は `unknown`。途中までに残った副作用は、`trace` の単位ごとの `effect` で見る |
| `outcome` | `service.start` は `started` か `unchanged` (もう動いていた)、`service.restart` は `restarted`、`service.stop` は `stopped` か `unchanged` (もう止まっていた) |
| `refs` | 名前と型は宣言の `gives`。値の無いもの (`pid`、`git-hash`) は key ごと省く。`git-hash` は短い形のことがある |
| `error.kind` | 失敗した単位の理由。どの単位も失敗していなければ、根の理由。宣言の `errors` のどれかか、共通の `interrupted` |
| `error.retryable` | 理由が再試行可で、`effect` が `none` のときだけ真 |
| `effect` | 操作の全体に残った副作用 |

失敗したときは、`result` に `refs` が無い。前のプロセスがどうなったかは `trace` で見分ける。

| `service.restart` の失敗 | サービス |
|---|---|
| `stop-process` の行が無いか、`skipped` | 前のプロセスに触っていない |
| `stop-process` が `succeeded` で、`spawn` が `failed` か `skipped` | 止まっている |
| `spawn` が `succeeded` で、`health-check` が `failed` (`unhealthy`) | 新しいプロセスが動いているが、応答が確かめられない |
| `spawn` が `succeeded` で、`health-check` が `failed` (`exited`) | 起動の直後に落ちた |
| 根が `interrupted` か `timed_out` | 分からない。`service.detail.read` で確かめる |

**`succeeded` は、死活確認が通ったことを示す。** Concordia は、その後に死活を読み直さなくてよい。

### 受け付ける前の拒否

正本の判定の順に従う。どれも、何も始めない。

| `code` | `retryable` | 条件 |
|---|---|---|
| `VERSION_UNSUPPORTED` | 0 | フレームの `contractVersion` が 2 でない |
| `UNAUTHENTICATED` | 0 | 資格を検証できない、`subjectAuth` が付いている |
| `INVALID_ARGUMENT` | 0 | 型、必須、知らない key、項目どうしの整合、`inputHash`、宣言に合わない `args` |
| `FORBIDDEN` | 0 | 相手が `concordia` でない、`service:control` が登録に無い、Excubitor 自身を指した |
| `PIN_MISMATCH` | 0 | 今の宣言と合わない `pin` |
| `EXPIRED` | 0 | `acceptBy` か `deadline` を過ぎた |
| `IDEM_CONFLICT` | 0 | `idem` か `kick` か、`chain` と `call` の組が同じで、内容が違う |
| `PRECONDITION_FAILED` | 0 | catalog に無い `code`、無効のサービス (停止は断らない)、`attempt` が 2 以上 |
| `CHAIN_LIMIT_EXCEEDED` | 0 | `unitLimit` か深さが足りない |
| `BUSY` | 1 | 途中のチェーンの数の上限 |
| `UNAVAILABLE` | 1 | 記録の持ち主でない、記録に書けない |

**同じサービスの操作がもう動いているとき、毎日の更新が動いているとき、監督役につながらないときは、拒否ではなく、受け付けた後の
`failed` になる。** 判断するのが監督役で、受付の後に分かるためである。`error.kind` は `service-busy`、`daily-update-active`、
`supervisor-unavailable` で、`effect` は `none`。

### 出し直しと読み直し

- 応答を受け取れなかったら、`Execute` を送り直さず、`ReadChain` か `GetStatus` で確かめる。同じ内容の `Execute` が届いても、二度は動かず、今の封筒を返す。
- 本体が再起動したら、途中のチェーンは `failed` (`interrupted`、`unknown`) で終わる。監督役の仕事は続く。
- 終端から 1 時間は結果を読める。その後の 24 時間は `GONE` (`ReadChain` は `CHAIN_GONE`)、その後は `NOT_FOUND`。
- `kick` が `NOT_FOUND` でも、`acceptBy` より前なら、遅れて届くことがある。

## excubitor.execution.status.read

| 項目 | 内容 |
|---|---|
| 目的 | `Execute` の答えを受け取れなかった Concordia が、`kick` から状態を引く |
| 口 | `GetStatus` (`0x0303`)。`単発` |
| 副作用 | なし。push の届け先を動かさない |
| `waitMs` | 1000 |

応答は `snapshot`、`chain`、`call`。保存した所までを返すので、封筒で見た状態より戻ることは無い。

| `code` | 条件 |
|---|---|
| `NOT_FOUND` | その `tenant`、`project`、`kick` の受付が無い。`attempt` か `execution` が合わない |
| `GONE` | 終端から 1 時間を過ぎた |
| `PIN_MISMATCH` | `target.pin` が、受け付けたものと違う |
| `NOT_READY` | `snapshot.seq` が `minSeq` に届いていない |

## excubitor.execution.result.read

`GetResult` (`0x0304`)。応答は `snapshot`、`result`、`chain`、`call`。拒否は上の表と同じで、終端でなければ `NOT_READY`、
`resultId` が違えば `PRECONDITION_FAILED`。

## excubitor.execution.cancel

`Cancel` (`0x0305`)。終わっていれば `disposition: already-terminal` と `snapshot`。途中なら `CANCEL_UNSUPPORTED`。ビルドの途中で止めると、
生成物が中途半端に残るためである。

## 受け入れケース

| 入力・状況 | 期待結果 |
|---|---|
| ビルドに時間のかかる `service.restart` | 1 秒で `pending`。単位が進むたびに push が届き、最後の封筒に `result` |
| もう止まっているサービスの `service.stop` | 1 秒以内に `succeeded`、`outcome: unchanged` |
| ビルドの失敗 | `failed`、`error.kind: build-failed`。前のプロセスは動いたまま |
| 途中で接続が切れ、つなぎ直して `ReadChain` | 続きの行と、終わりの `result` が届く。仕事は一回 |
| 同じ `kick` の同じ `Execute` | 仕事は一回。今の封筒 |
| 同じ `idem` で `args` が違う | `IDEM_CONFLICT` |
| `by` が `person` で、`flow` も付いている | `INVALID_ARGUMENT` |
| 登録していない鍵の相手、`browser` を名乗る相手 | つながらない |
| ほかのサービス宛ての資格、ほかのサービスの資格、期限切れ、世代が古い | `UNAUTHENTICATED` |
| Cernere で `service:control` を外した後の `Execute` | `FORBIDDEN`。何も始めない |
| Cernere で鍵を失効させた | 張ってある接続が切れ、つなぎ直せない |
| `concordia` でない、登録したサービス | `FORBIDDEN` |
| 受け付けた後に本体が再起動 | `failed` (`interrupted`)。同じ `Execute` を出し直しても、二度は動かない |

## Concordia と組で試す

`native/tests/parity/service_node_probe.cpp` (`excubitor-service-probe <フォルダ>`) は、この口だけを、試験の中で作る鍵で開く。サービスは起動せず、
監督役の答えをまねる。Cernere の[サービス間の接続](https://github.com/LUDIARS/Cernere/blob/main/spec/interface/service-link.md)も、
試験用のものを同じプロセスで開くので、Concordia の側は本番と同じ組み立て (`portus::ServiceTrust` と `portus::ServiceSession`) でつなげる。

- フォルダに `concordia.key.pem` など、3 つのサービスの秘密鍵を作る。証明書は、それぞれが起動の時に自分で作る。
- 用意ができると、JSON を 1 行出す: `excubitor` と `cernere` の `localName` と `keySha256`、`concordia` の `clientId` と `clientSecret`、`declRev`。
- 標準入力が閉じるまで答える。同じフォルダで動かし直すと、再起動した Excubitor になる。

| `code` | 動き |
|---|---|
| `alpha` | 約 3 秒。`pending` と push |
| `quick` | すぐ終わる |
| `broken` | ビルドの失敗 (`build-failed`) |
| `off` | 無効のサービス (`PRECONDITION_FAILED`)。停止はできる |

## 切り替え

| 項目 | 内容 |
|---|---|
| 今の口 | `POST /api/v1/services/:code/control` ([今の口](service-control.md#今の口)) |
| 今の相手 | Concordia の確認、配備、`/ex-run`、`/ex-reboot` |
| 変わること | 120 秒で諦めずに終わりまで待てる。失敗の理由が決まった語になる。出し直しても二度動かない |
| 並べて動かす間 | 今の口は、Concordia が移った後も残す。消すのは K.M. の承認の後 |
