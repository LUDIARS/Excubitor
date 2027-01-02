---
title: サービスの操作の API
type: interface
service: excubitor
domain: local-control
status: draft
---

# サービスの操作の API

サービスの起動、停止、再起動、緊急の復旧、まとめての起動と、Excubitor 自身の操作の口を定める。
動かし方と画面は [service-overview](../feature/service-overview.md)、配備の知らせは
[service-deployed-event](../feature/service-deployed-event.md) にある。更新とほかの拠点への依頼は [operations.md](operations.md) に書く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f に、枝 `native/api-1`〜`native/api-11` の直しを足したもの (2026-12-25、コードを読んだだけで、動かしていない)

## サービスの操作に共通すること

`service.start`、`service.restart`、`service.stop` は、同じ形の木を使う。違いは、足す単位と `subject` だけである。

### 口

| 相手 | 口 |
|---|---|
| Concordia (サービス間) | [実行の口](service-execute.md)。[サービス共通操作契約](https://github.com/LUDIARS/AIFormat/blob/main/protocol/service-operations.md)の `Execute` (`0x0302`)。`target.pin` は `service: excubitor` と、下の `subject`、`version: 1.0.0`。操作の番号は増やさない |
| 画面、MCP、CLI | `POST /api/v1/services/:code/control`。本文に `ctx` があればチェーン ([画面からの始まり方](#画面からの始まり方))、無ければ[今の口](#今の口)。画面は `ctx` を送る (Node 版は見ずに、今の口として答える)。MCP と CLI は、まだ送っていない |

### `Execute` の始まり方

`origin` の形の正本は、サービス共通操作契約の[始まり方](https://github.com/LUDIARS/AIFormat/blob/main/protocol/service-operations.md#始まり方)である。`contractVersion` は 2。ここには、受ける側の扱いだけを書く。

| `by` | `by` のほかに受ける項目 | 例 |
|---|---|---|
| `flow`、`session` | `root, parent?, run, step, flow, flowRev` | 運営の flow の工程 |
| `person` | `root, parent?, run, step, entry` | 人が始めた確認、`/ex-run`、`/ex-reboot` |
| `service` | `root, parent?, run, step, entry` | 配備の知らせを受けた再起動 |

- 項目が足りない、`by` に合わない項目がある、知らない `by` は、`INVALID_ARGUMENT` で断る。何も始めない。
- `by` は Concordia の申告である。動かしてよいかは、相互認証の相手と `target` だけで決め、`by` では変えない。
- 操作の記録には `run` を残す。誰が頼んだかは Concordia の記録から引く。`x-excubitor-actor` は HTTP の口だけのもので、`Execute` には無い。
- 同じ識別での出し直しは、`origin` の全体も同じでなければ同じ内容とみなさない。

### 画面からの始まり方

運び方は AIFormat の[チェーンの運び方](https://github.com/LUDIARS/AIFormat/blob/main/protocol/chain-carriage.md)に従う。C++ 版だけにある。

```json
{ "ctx": { "chain": "<UUID v4>", "call": "1", "unitLimit": 256, "waitMs": 1000 }, "action": "start", "build": "auto" }
```

- 続きは `GET /api/chains/:chain/:call?afterSeq=`、取消は `POST /api/chains/:chain/:call/cancel`。この 3 つの操作の取消は `CHAIN_CANCEL_UNSUPPORTED`。
  WebSocket はまだ無いので、画面は 2 秒以上の間を置いて `GET` で読む。
- 表に無い項目と、合わない値は `invalid_body` で断る。`ctx` の形が合わなければ `CHAIN_INVALID_ARGUMENT`。
- 受付の後に監督役が断ったものは、拒否ではなく、始まらなかったチェーンになる。根の `failed` の `error.kind` は `service-busy`、`daily-update-active`、
  `supervisor-unavailable`、`catalog-changed` (どれも `none`、新しいチェーンで出し直せる)、`supervisor-outdated` (監督役が古い。`none`)、`supervisor-failed` (`unknown`)。
- 画面は、`supervisor-outdated` のときだけ、同じ操作を `ctx` 無しで頼み直す。何も始まっていないので、二度は動かない。
- 監督役との接続が切れたら、同じ名前で 2 秒おきに 30 回までつなぎ直す。だめなら `interrupted` (`unknown`)。
- **本体が再起動したら、途中のチェーンは `interrupted` で終わる。** 監督役の仕事は続く。結果は `service.detail.read` で確かめる。
  監督役の記録から木を続けるのは、まだ作っていない。

### 値

| 項目 | 内容 |
|---|---|
| 版 | 1。項目を足すだけなら互換 |
| 認証と認可 | HTTP は[共通](common.md)。サービス間は、相互認証で確かめた相手が Concordia であること。`excubitor` と `excubitor-viewer-dmz` は対象にできない ([excubitor.control](#excubitorcontrol) を使う) |
| 副作用 | あり。ビルドの生成物、プロセス、監査の記録、起動した版の知らせ |
| `waitMs` | 1000 |
| `timeoutMs` | 2400000 (40 分)。[単位の上限](#単位)を `after` の順に足した 2275000 より長くした |
| `retainMs` | 3600000 |
| `durable` | `true` |
| `cancel` | `none`。ビルドの途中で止めると生成物が中途半端に残る。長いビルドは期限で止める |
| 同時に進める数 | サービスごとに 1、同じ checkout を使うサービスの間でも 1。動いていれば、待たせずに `service_busy` で断る。緊急の復旧はこの数に入れない |

順番待ちをさせないのは、前の仕事のビルドの長さだけ期限が狂うのと、受け付けた時点の判断 (今の版、止まっているか) が古くなるためである。

### 要求

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `code` | 文字列 | 必須 | catalog にあるサービスコード。HTTP では path に入れる |
| `build` | 文字列 | 任意 | `auto` (既定。catalog に `build_command` があればビルドする)、`never` (呼び出し元がこの checkout をもうビルドした)。`service.stop` では使わない |

`never` は、Concordia の配備と確認、`service.update` のように、手前で同じ checkout をビルドした相手のためにある。
使わないと、同じビルドが二度走る。

### チェーンの形

```text
service-start                                service-restart                              service-stop
├─ check                                     ├─ check                                     ├─ check
├─ prepare-env    after check                ├─ prepare-env    after check                └─ stop-process   after check
├─ build          after prepare-env          ├─ build          after prepare-env
├─ spawn          after build                ├─ stop-process   after build
└─ health-check   after spawn                ├─ spawn          after stop-process
                                             └─ health-check   after spawn
```

`check` が終わった時に、要る単位だけを足す。要らない単位は作らず、`after` は手前にある単位を指す。

| 場合 | 足す単位 |
|---|---|
| `build_command` が無い、または `build: never` | `build` を作らない |
| 起動の対象がもう動いている (`service.start`) | `health-check` だけ |
| 再起動の対象が止まっている (`service.restart`) | `stop-process` を作らない |
| 停止の対象が止まっている (`service.stop`) | 何も足さない。`changed: false` で成功する |
| Docker と Android | `build` と、再起動の `stop-process` を作らない。止めて起こすのは `spawn` の一つの命令で行う。Android は `prepare-env` も作らない |

### 単位

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `check` | - | 必須 | `code, running:真偽か null, gitHash:文字列か null, willBuild:真偽`。`running` は、Docker では分からないので null | `catalog-changed` (再試行可)。受付の後に catalog から消えた、無効になった | `excubitor` (監督役) | 上限 5 秒 |
| `prepare-env` | 前の表 | 必須 | なし (値は秘密なので返さない)。`env:件数` だけ | `env-missing` (必須の環境変数が無い。再試行不可)、`vault-unavailable` (再試行可)。どちらも `none` | `excubitor`。拠点では本社の Vault | 上限 15 秒 |
| `build` | 同じ | 必須 | `exitCode:整数か null, outputTail:文字列 (4000 文字まで), gitHash` | `build-failed`、`build-timeout`。どちらも再試行不可、`partial` (生成物が残る) | `excubitor` (子プロセス) | ふだんは未計測。上限 1800 秒 |
| `stop-process` | 同じ | 必須 | `stopped:真偽` | `stop-failed` (再試行可、`unknown`) | `excubitor` | 上限 65 秒 (合図の後 5 秒で強制。Android は `adb` 60 秒) |
| `spawn` | 同じ | 必須 | `pid:整数か null, version:文字列か null` | `port-in-use` (再試行不可)、`launch-credential` (再試行可)、`spawn-failed` (再試行不可)。`none`。起動したかを確かめられなかったときは `unknown` | `excubitor`、Cernere の起動資格 | 上限 270 秒 (port の空き 10 秒、Cernere 10 秒 × 3 回、本人確認 10 秒。Docker は 30 秒、Android は `adb` 60 秒 × 4 回) |
| `health-check` | 同じ | 必須 | `health:"ok"・"alive", checks:整数, checkedAt:時刻` | `unhealthy`、`exited` (再試行不可、`committed`) | `excubitor` がサービスへ聞く | 上限 120 秒 |

- 深さは 2、単位は 7 まで。Concordia が渡す `unitLimit` は 7 以上とする。
- 並列の兄弟は無い。失敗したら、後の単位は `skipped` になる。
- **`health-check` が通るまで成功にしない。** catalog に死活確認か port があれば、2 秒おきに 3 回続けて通ることを確かめ、`ok` とする。
  無ければ、同じ 3 回の間、起動したプロセスが生きていることを確かめ、`alive` とする。`alive` は、応答できることの証拠ではない。
  Docker で死活確認も port も無ければ、確かめる物が無いので、命令の成功だけで `alive` とする。
- `unhealthy` のとき、起動したプロセスは止めない。戻すかどうかは呼び出し元が決める。`exited` は、起動してすぐ落ちたとき。
- `build` が失敗した `service.restart` では、前のプロセスが動き続ける。前の版が動いているとは限らず、生成物は変わりうる。
- 途中の結果は表示に使ってよい。サービスが使えるという判断は、根の `succeeded` だけで行う。

### 応答とエラー

根の `data` は、終端のときだけ入れる。失敗の時も入れる。

| 項目 | 型 | 内容 |
|---|---|---|
| `code`、`action` | 文字列 | 要求のまま |
| `changed` | 真偽 | 何もしなくてよかったときは偽 |
| `running` | 真偽 | 終わった時点で動いているか |
| `pid`、`gitHash` | 整数、文字列、null | 今のプロセス |
| `health` | `ok`、`alive`、`failed`、null | `health-check` の結論 |

`Execute` では、成功した時だけ、この値を `result.refs` に入れる。名前と `outcome` は[実行の口](service-execute.md#封筒)に書く。`entities` は空とする
(Excubitor はサービスに版の番号を持たない)。

受け付ける前の拒否:

| 今の `error` と HTTP | `Execute` の `code` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| `invalid_body` 400 | `INVALID_ARGUMENT` | 0 | 要求の表に合わない | 直す |
| `not_found` 404 | `PRECONDITION_FAILED` | 0 | catalog に無い | 名前を確かめる |
| `service_disabled` 400 | `PRECONDITION_FAILED` | 0 | 無効のサービス。停止は断らない | catalog を直す |
| `use_excubitor_target` 409 (新) | `FORBIDDEN` | 0 | Excubitor 自身 | [excubitor.control](#excubitorcontrol) |
| `service_busy` 409 (新) | 受け付けた後の `failed` (`service-busy`) | 1 | 同じサービスか checkout の操作が動いている | その終わりを待つ。同じ要求の出し直しなら、断らずに今の封筒を返す |
| `daily_update_active` 409 (新) | 受け付けた後の `failed` (`daily-update-active`) | 1 | 毎日の更新が動いている | 終わりを待つ |
| `local_control_unavailable` 503 | 受け付けた後の `failed` (`supervisor-unavailable`) | 1 | 監督役につながらない | 監督役を起動する |

根の失敗の `error.kind` は `child-failed`。監督役が途中で止まったときは `interrupted` で、`effect` は `unknown` とする。

### 状態

受付、読み直し、期限は[ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作)に従う。固有の行だけを書く。

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| 止まっている | `service.start` | 環境、ビルド、起動、確認 | 動いている | `started` | 二度目は `unchanged` |
| 止まっている | `service.start` のビルドが失敗 | 起動しない | 止まっている | `failed` | 直して、新しいチェーンで出す |
| 動いている | `service.restart` のビルドが失敗 | 前のプロセスに触らない | 動いている | `failed`。`running: true` | 同じ |
| 動いている | `service.restart` の `spawn` が失敗 | 前のプロセスは止まった後 | 止まっている | `failed`。`running: false` | `service.start` |
| 動いている | `health-check` が通らない | プロセスは残す | 動いている | `failed`。`health: failed` | 呼び出し元が戻すか、ログを見る |
| 止まっている | `service.stop` | 無し | 止まっている | `unchanged` | 可 |
| 操作中 | 本体だけが再起動 | 監督役が続ける。本体は起動の後、監督役の記録から木を続ける (画面のチェーンは、まだ `interrupted` で終わる) | 変わらない | 接続が切れる | `ReadChain`、`GetStatus` |
| 操作中 | 監督役が止まる | 子のビルドは止まる。起動済みのサービスは残る | 不明 | `failed` (`interrupted`) | `service.detail.read` で確かめてから決める |

### 受け入れケース

| 入力・状況 | 期待結果 |
|---|---|
| ビルドの無いサービスを、動いている状態で `service.start` | 6 秒ほどの `health-check` があるので 1 秒で `pending`、その後 `succeeded` と `unchanged` |
| 止まっているサービスを `service.stop` | 1 秒以内に `succeeded` と `unchanged` |
| ビルドに 10 分かかる `service.restart` | 1 秒で `pending`。`build`、`stop-process`、`spawn` の終わりごとに push が届き、最後に `succeeded` |
| `build` が失敗 | `build` が `failed`、後の単位は `skipped`、根は `failed`。前のプロセスは動いたまま |
| 起動の直後にプロセスが落ちる | `health-check` が `failed` (`exited`)、根は `failed` |
| 応答を受け取れず、同じ `chain` と `call` で出し直す | ビルドは一回。今の封筒が返る |
| `origin` の `by` が `person` で、`flow` も付いている | `INVALID_ARGUMENT`。何も始めない |
| 操作の途中で、別の相手が同じサービスを再起動 | `service_busy`。ビルドは重ならない |

### 今の口

`POST /api/v1/services/:code/control`、本文は `{ "action": "start"|"stop"|"restart", "build": "auto"|"never" }`。`build` は任意で、意味は[要求](#要求)と同じ。`stop` では見ない。

`runtime: native` のサービスでは、`command`・`stdout`・`stderr` は空文字で返す (プログラムの出力と引数はログにだけ残す)。起動に失敗して段が分かる時は `startup_stage` を添える。

安全モードと、監督が起動していない時の C++ 本体は、サービスを見せるだけで操作しない。この口は 502、`ctx` 付きと `/api/chains` は受けない。

| 項目 | 内容 |
|---|---|
| 今の応答 | 終わるまで答えない (ビルドの上限 30 分に、前の操作の終わりを待つ時間が足される)。`ok, action, exit_code, command, stdout, stderr, cli`、切ったときは `*_truncated`、監督役の失敗なら `error: "local_control_<種類>"`。`stdout` と `stderr` は 24KiB まで |
| 今の status | 200 は成功、503 は監督役につながらない、それ以外の失敗は 502 |
| 今の相手 | Concordia (確認、配備、`/ex-run`、`/ex-reboot`。120 秒で諦める)、MCP (300 秒)、リモート MCP (200 秒)、画面、Corpus (5 秒) |
| 変わること | 1 秒で答える。`ok` は「プロセスを作れた」から「死活確認が通った」へ変わる。止まっているサービスの停止は失敗でなくなる。動いている間の二つ目は、待たずに断る。要求の識別が付き、送り直しても二度実行しない |
| 並べて動かす間 | 今の口は、Concordia がサービス間の接続へ、画面と MCP が HTTP のチェーンへ移るまで残す。中は同じ仕事を呼ぶ。消すのは、K.M. の承認の後 |

## service.start

| 項目 | 内容 |
|---|---|
| 目的 | 人か Concordia が、止まっているサービスを、使える状態まで起動する |
| 口 | `Execute` の `subject` は `service.start`。HTTP は `{ "action": "start" }` と `ctx`。チェーン |
| 副作用 | あり |
| 使う相手 | `concordia`、`browser`、`mcp`、`remote-mcp` (同じ PC の MCP とリモート MCP)、`corpus` (hub の宣言から) |

ほかの項目、木、エラー、受け入れケースは[共通すること](#サービスの操作に共通すること)に従う。

## service.restart

| 項目 | 内容 |
|---|---|
| 目的 | 人か Concordia が、新しいコードか設定で、サービスを動かし直す |
| 口 | `Execute` の `subject` は `service.restart`。HTTP は `{ "action": "restart" }` と `ctx`。チェーン |
| 副作用 | あり。止まる時間は `stop-process` の初めから `health-check` が通るまで。ビルドの間は前のプロセスが動く |
| 使う相手 | `concordia`、`browser`、`mcp`、`remote-mcp` |

ほかは[共通すること](#サービスの操作に共通すること)に従う。

## service.stop

| 項目 | 内容 |
|---|---|
| 目的 | 人か Concordia が、サービスを止める |
| 口 | `Execute` の `subject` は `service.stop`。HTTP は `{ "action": "stop" }` と `ctx`。チェーン |
| 副作用 | あり |
| 使う相手 | `concordia`、`browser`、`mcp`、`corpus` (hub の宣言から) |
| `timeoutMs` | 90000。`check` 5 秒と `stop-process` 65 秒に、記録の分を足した |

ほかは[共通すること](#サービスの操作に共通すること)に従う。

## service.emergency

| 項目 | 内容 |
|---|---|
| 目的 | 人が、port を握って離さないプロセスを止め、起動できる状態へ戻す |
| 口 | `POST /api/v1/services/:code/emergency`。チェーン (未実装) |
| 版 | 1 |
| 認証と認可 | 共通 |
| 副作用 | あり。プロセスの停止、監査の記録。`claude-port-fix` は LLM を使う |
| 使う相手 | `browser`、`cli` |
| `waitMs` | 1000 |
| `timeoutMs` | 180000。LLM の上限 120 秒と、停止の上限 15 秒 × 4 件より短くない |
| `retainMs` / `durable` / `cancel` | 3600000 / `true` / `none` |
| 同時に進める数 | サービスごとに 1。**サービスの操作の列には入らない。** ビルドの途中でも動く |

要求:

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `action` | 文字列 | 必須 | `kill-port`、`claude-port-fix` |
| `port` | 整数 | 任意 | 1〜65535。省けば catalog の port。そのサービスが宣言した port だけ |
| `prompt` | 文字列 | 任意 | 4000 文字まで。`claude-port-fix` だけが使う |

```text
service-emergency
├─ check
└─ kill-port         after check     action が kill-port
   または ask-claude  after check     action が claude-port-fix
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `check` | - | 必須 | `port:整数か null, pids:整数の配列` | `port-not-declared` (再試行不可、`none`) | `excubitor` | 上限 5 秒 |
| `kill-port` | `check` | 必須 | `pids:整数の配列` | `kill-failed` (再試行可、`partial`) | `excubitor` | 上限 1 件 15 秒、4 件まで |
| `ask-claude` | `check` | 必須 | `outputTail:文字列 (4000 文字まで)` | `llm-failed`、`llm-timeout` (再試行不可、`unknown`) | Claude の CLI | 上限 120 秒 |

深さ 2、単位 2。並列は無い。`data` は `action, port, pids`。port を握るものが無ければ `pids` は空で、成功とする。
受け付ける前の拒否は 404 `not_found`、400 `service_disabled`、400 `invalid_body`、503 `local_control_unavailable`。根の失敗は `child-failed`。

| 入力・状況 | 期待結果 |
|---|---|
| 1 つのプロセスが port を握っている | 1 秒以内に `succeeded`。`pids` に 1 件 |
| `claude-port-fix` | 1 秒で `pending`、`ask-claude` が終わると `succeeded` |
| 宣言していない port | `check` が `failed`。何も止めない |
| 同じサービスのビルドの途中 | 待たずに動く |

切り替え:

| 項目 | 内容 |
|---|---|
| 今の口 | 終わるまで答えない。`ok, action, code, port, pids, stdout, stderr, cli`。失敗は 502 |
| 今の相手 | 画面 |
| 変わること | 今は、同じサービスのほかの操作と同じ列に並ぶので、ビルドの途中では最長 30 分待つ。この列から外す |
| 並べて動かす間 | 画面がチェーンへ移るまで残す |

## service.android-status.read

| 項目 | 内容 |
|---|---|
| 目的 | 画面が、Android のサービスの端末での状態を出す |
| 口 | `GET /api/v1/services/:code/android-status`。チェーン (未実装) |
| 版 / 副作用 | 1 / なし |
| 使う相手 | `browser` |
| `waitMs` / `timeoutMs` | 1000 / 62000。`adb` の上限 60 秒に、戻りの 2 秒を足した |
| `retainMs` / `durable` / `cancel` | 60000 / `false` / `none` |
| 同時に進める数 | サービスごとに 1。同じ問い合わせは、動いているものの結果を使う |

要求は path の `code` だけ。木は根 `android-status` の下に単位 `adb-status` が一つ (監督役の `adb`、上限 60 秒、失敗は `adb-failed` で再試行可)。深さ 2、単位 2。
`data` は監督役の `service-status` と同じ (`service_code, running, state` ほか)。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `not_found` | 0 | catalog に無い | 名前を確かめる |
| 400 | `not_android_service` | 0 | `runtime` が `android` でない | `service.detail.read` を使う |
| 502 | `android_status_unavailable` | 1 | `adb` が答えない | 端末の接続を見る |
| 503 | `local_control_unavailable` | 1 | 監督役につながらない | 監督役を起動する |

| 入力・状況 | 期待結果 |
|---|---|
| 端末がつながっている | 1 秒以内に `succeeded` |
| `adb` の起動に 5 秒かかる | 1 秒で `pending`、続きで `succeeded` |
| 端末が無い | `adb-status` が `failed` |

切り替え: 今は同じ口が `adb` の終わりを待って 200 で返す。画面が移るまで残す。

## launch.preflight.run

| 項目 | 内容 |
|---|---|
| 目的 | 画面が、まとめて起動する前に、足りない物を見せる |
| 口 | `POST /api/v1/launch/preflight`。チェーン (未実装) |
| 版 / 副作用 | 1 / なし |
| 使う相手 | `browser` |
| `waitMs` / `timeoutMs` | 1000 / 62000。環境変数の取得の上限 60 秒に、待ち受けの一覧と戻りの 2 秒を足した |
| `retainMs` / `durable` / `cancel` | 60000 / `false` / `none` |
| 同時に進める数 | 4。超えれば 409 `launch_busy` |

要求: `codes:文字列の配列` (任意。省けば保存した組)。依存先も足して調べる。

```text
launch-preflight
├─ listeners      待ち受けている port の一覧
└─ environment    環境変数、path、catalog の宣言 (listeners と並列)
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `listeners` | - | 必須 | なし (一覧は中だけで使う) | `listeners-failed` (再試行可) | `excubitor` | 上限 2 秒 |
| `environment` | - | 必須 | `checked:整数` | `vault-unavailable` (再試行可)。足りない物が見つかるのは失敗でない | `excubitor`。拠点では本社の Vault | 上限 60 秒 |

深さ 2、単位 3。途中の結果は表示しない。
`data` は `ok:真偽, services:{ code, name, ready:真偽, injectedKeys:名前の配列, checks:{ kind, status:"ok"・"warn"・"fail", detail }[] }[]`。
環境変数は名前だけで、値は返さない。拒否は 400 `invalid_body` (`codes` の形)。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 必須の環境変数が一つ足りない | 1 秒以内に `succeeded`。そのサービスだけ `ready: false` |
| 拠点で本社の Vault が遅い | 1 秒で `pending`、続きで `succeeded` |
| 本社の Vault に届かず、控えも無い | `environment` が `failed`、根は `child-failed` |

切り替え: 今は同じ口が終わりを待って 200 で返す (`identityPresent` と `needsIdentity` はいつも偽)。画面が移るまで残す。

## launch.start

| 項目 | 内容 |
|---|---|
| 目的 | 人が、選んだサービスを依存の順にまとめて起動する |
| 口 | `POST /api/v1/launch/start`。本文に `ctx` があればチェーン ([画面からの始まり方](#画面からの始まり方)と同じ)、無ければ今の口。画面は `ctx` を送る |
| 版 | 1 |
| 認証と認可 | 共通。操作者が無いときは `launcher` |
| 副作用 | あり。サービスのビルドと起動 |
| 使う相手 | `browser` |
| `waitMs` | 1000 |
| `timeoutMs` | 12600000 (3 時間半)。段が 5 つ、一段の上限は `service.start` の 2400 秒なので、その和に準備の 60 秒を足した 12060 秒より長くした |
| `retainMs` / `durable` / `cancel` | 3600000 / `true` / `none`。監督役は始めた操作を途中で止められないので、取り消すと、木の上では `skipped` の単位が実際には動く |
| 同時に進める数 | 拠点で 1。動いていれば 409 `launch_busy`。中で同時に動かすのは 8 つまで、`build_command` のあるものは 2 つまで |

要求: `codes:文字列の配列` (任意。省けば保存した組)。依存先と、`uses_corpus` のサービスがあれば `corpus` を足す。

```text
launch-start
├─ preflight
├─ tier  key=infra          after preflight
│  ├─ service  key=<code>   ┐ 同じ段のサービスは並列。その下に service.start の単位が付く
│  └─ service  key=<code>   ┘
├─ tier  key=cernere        after 前の tier
├─ tier  key=corpus         after 前の tier
├─ tier  key=uses-corpus    after 前の tier
└─ tier  key=others         after 前の tier
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `preflight` | - | 必須 | `ready:文字列の配列, notReady:文字列の配列` | `preflight-failed` (再試行可、`none`) | [launch.preflight.run](#launchpreflightrun) と同じ | 上限 60 秒 |
| `tier` (`key` は段。始めるサービスの無い段は作らない) | 前の段 | 任意 | `started:整数, failed:整数` | `child-failed` | 自分 | 子の上限 |
| `service` (`key` はコード) | 同じ checkout を使う前のサービス。無ければ `-` | 任意 | [service.start](#応答とエラー) の `data` | `service.start` の単位の表 | 自分 | 上限 2400 秒 |

- 深さは 4。単位は `2 + 段の数 (5 まで) + サービスの数 × 7` まで。`unitLimit` に収まらなければ (256 なら 35 サービスより多いとき)、サービスの下の単位を作らず、
  `service` 一行だけにする (249 サービスまで)。それも超えれば 400 `too_many_services`。
- 並列の兄弟は、一つが失敗しても進める。段が失敗しても次の段を始める。準備の足りないサービス、無効のサービス、Excubitor 自身は単位にせず、`data.results` に
  `skipped: true` と理由 (`not-ready`、`disabled`、`excubitor-itself`) を書く。catalog に無いコードは、今の口と同じく何も言わずに外す。
- 次の段は、前の段の `health-check` が終わってから始める。今の 1.5 秒の間は要らなくなる。

`data` は `results: { code, ok, skipped, reason:文字列か null }[]`。全部動けば `succeeded`、一つでも動かなければ根は `failed` で、
`error.kind` は `some-not-started`、`effect` は `partial` (何も始めなかったなら `none`)、`data` も入れる。`reason` は、失敗した単位の `error.kind`。

| 入力・状況 | 期待結果 |
|---|---|
| 全部がもう動いている | `health-check` の後に `succeeded` |
| 5 サービス、うち 2 つがビルドあり | 1 秒で `pending`。サービスごとに push が届く |
| 一つのビルドが失敗 | ほかは最後まで進み、根は `failed` (`some-not-started`)。どれが動かなかったかは `data.results` |

切り替え:

| 項目 | 内容 |
|---|---|
| 今の口 | 全部が終わるまで答えない。`{ preflight, results: { code, ok, skipped, message }[] }`。**全部失敗しても 200** |
| 今の相手 | 画面 |
| 変わること | 段の中が並列になる (今は一つずつ)。失敗が根に出る |
| 並べて動かす間 | 画面が移るまで残す |

## launch.stop

[launch.start](#launchstart) と同じ形で、違うのは次だけ。

| 項目 | 内容 |
|---|---|
| 目的 | 人が、選んだサービスを依存の逆の順にまとめて止める |
| 口 | `POST /api/v1/launch/stop`。本文に `ctx` があればチェーン、無ければ今の口 |
| `timeoutMs` | 480000。段が 5 つ、一段の上限は `service.stop` の 90 秒 |
| `cancel` | `none` |

`preflight` は無い。段は起動の逆の順で、`service` の下に付くのは `service.stop` の単位。依存先は足さず、`codes` にあるものだけを止める。
受け入れケースは、規定時間内 (全部がもう止まっている)、`pending` の後の push (1 秒を超える停止)、一つの停止の失敗 (ほかは止め、根は `failed` の
`some-not-stopped`) の 3 つ。切り替えも同じで、今は 1 サービスずつ止め、いつも 200 で返す。

## local-control.status.read

| 項目 | 内容 |
|---|---|
| 目的 | 画面が、監督役につながるかを見せる |
| 口 | `GET /api/v1/local-control/status` |
| 副作用 | なし |
| 使う相手 | `browser` |

要求は無し。成功は `ok:true, supervisor:{…}` (監督役の `excubitor-status`)。監督役を最長 1 秒待つ。同じ PC の中の管なので単発とする。
読取だけで、状態は変わらない。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 503 | `local_control_unavailable` | 1 | 1 秒で答えない、監督役がいない | `cli` のコマンドを使う |

| 入力・状況 | 期待結果 |
|---|---|
| 監督役が止まっている | 503。`cli` に、手で確かめるコマンド |

## excubitor.control

| 項目 | 内容 |
|---|---|
| 目的 | 人が、Excubitor の本体を止める、動かし直す |
| 口 | `POST /api/v1/excubitor/control`。チェーン (未実装) |
| 版 | 1 |
| 認証と認可 | 共通。サービス間の接続からは受けない |
| 副作用 | あり。本体が止まる。登録したサービスは動き続ける |
| 使う相手 | `browser`、`cli` |
| `waitMs` | 1000 |
| `timeoutMs` | 1260000。起動の確かめは設定で 600 秒まで伸び、一度だけ延ばすので 1200 秒。ほかの単位に 60 秒 |
| `retainMs` / `durable` / `cancel` | 3600000 / `true` / `none` |
| 同時に進める数 | 1。動いていれば 409 `service_busy` |

要求: `action` は `start`、`stop`、`restart`。必須。

```text
excubitor-control
├─ prepare                    監督役に受け付けさせる
├─ stop-backend  after prepare        stop、restart
├─ start-backend after 前の単位        start、restart
└─ ready-check   after start-backend  start、restart
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `prepare` | - | 必須 | `operationId` | `refused` (再試行可、`none`) | 監督役 | 上限 5 秒 |
| `stop-backend` | `prepare` | 必須 | なし (止まったことだけが要る) | `stop-failed` (`unknown`) | 監督役 | 上限 20 秒 |
| `start-backend` | 前の単位 | 必須 | `pid` | `spawn-failed` (`committed`) | 監督役 | 上限 30 秒 |
| `ready-check` | `start-backend` | 必須 | `version` | `not-ready` (`committed`) | 監督役が `GET /health` へ聞く | 上限 1200 秒 |

- 深さ 2、単位 5。並列は無い。
- **`stop` と `restart` は、`prepare` が終わったら規定時間を待たずに `pending` で答える。** 答えが相手へ出た後で、本体を止める。
  相手が切れていて答えを渡せなければ、止めない。
- 本体は止まっている間、push を送れない。呼び出し元はつなぎ直して読む。`stop` の終わりは、次に本体が動いた時に読める。

`data` は `action, running:真偽, version:文字列か null`。拒否は 400 `invalid_body`、409 `service_busy`、503 `local_control_unavailable`。

| 入力・状況 | 期待結果 |
|---|---|
| 動いている時に `start` | 1 秒以内に `succeeded` |
| `restart` | すぐ `pending`。接続が切れ、つなぎ直して読むと `succeeded` と新しい `version` |
| 新しい版が立ち上がらない | `ready-check` が `failed`。本体につながらないので、`excubitorctl excubitor status` で読む |

切り替え:

| 項目 | 内容 |
|---|---|
| 今の口 | `start` は終わりを 5 秒待つ。`stop` と `restart` は 202 と `operation_id, state: accepted`。後の結果を読む口は無い |
| 今の相手 | 画面、`excubitorctl` (監督役へ直に) |
| 変わること | 再起動の結果を、同じ識別で読める |
| 並べて動かす間 | 画面が移るまで残す |

## local-control.request

| 項目 | 内容 |
|---|---|
| 目的 | 本体と CLI が、監督役にサービスと本体の操作を頼む |
| 口 | 同じ PC の named pipe (Windows) か unix socket。1 行の JSON で要求し、1 行の JSON で答える。版は `protocol_version` 1。中身はチェーン (未実装) |
| 認証と認可 | OS の権限。同じ利用者だけがつながる |
| 副作用 | あり |
| 使う相手 | `excubitor` (本体)、`cli` |
| `waitMs` / `timeoutMs` | 1000 / 頼む操作に従う |
| `retainMs` / `durable` / `cancel` | 3600000 / `true` / `none` |

要求は `operation_id, target, action, actor, dispatch` と、緊急の時の `port`、`prompt`。1 行は 64KiB まで。
木は[サービスの操作](#チェーンの形)と[excubitor.control](#excubitorcontrol)のもの。監督役が実際に単位を進め、本体はその行を自分の木に写す。

| `error.code` | `retryable` | 条件 | 復旧 |
|---|---|---|---|
| `INVALID_JSON`、`INVALID_REQUEST`、`FRAME_TOO_LARGE` | 0 | 形の誤り | 直す |
| `OPERATION_ID_CONFLICT` | 0 | 同じ `operation_id` で中身が違う | 新しい ID を使う |
| `SERVICE_NOT_FOUND`、`SERVICE_DISABLED` | 0 | 対象 | catalog を直す |
| `PREPARE_NOT_SUPPORTED`、`COMMIT_NOT_SUPPORTED`、`OPERATION_NOT_PREPARED` | 0 | 二段の操作の誤り | 直す |
| `OPERATION_FAILED` | 1 | 毎日の更新が動いている、など | 終わりを待つ |
| `CONTROL_FAILED`、`EMERGENCY_FAILED` | 0 | 操作が失敗した。中身は `result` | ログを見る |
| `SUPERVISOR_START_FAILED`、`SUPERVISOR_CLOSING`、`INTERNAL_ERROR` | 1 | 監督役の側 | 起動し直す |

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| Ø | 要求 | 受付を `data/local-control-state.json` に書き、対象の列に並べる | 受付済み | 終わってから 1 行 | - |
| 受付済み | 同じ `operation_id`、同じ中身 | 無し | 変わらない | 同じ結果 | 可。覚えているのは最後の 100 件 |
| 受付済み | 監督役の再起動 | `INTERRUPTED` にする | 終わり | 接続が切れる | 状態を確かめる |

受け入れケース:

| 入力・状況 | 期待結果 |
|---|---|
| `status` | 1 秒以内に 1 行 |
| ビルドのある `restart` | 受付の行、単位が変わるたびの行、終わりの行 |
| ビルドの失敗 | 終わりの行が `ok: false` と `CONTROL_FAILED` |

切り替え: 今は、終わりの 1 行だけを返し、途中が無い。版 2 で、終わりの行の前に単位の行を流し、`operation_id` で読み直す `action` を足す。
版 1 の CLI が残る間は、`protocol_version` を見て答え方を分ける。

## ctl.run

| 項目 | 内容 |
|---|---|
| 目的 | 人が、本体が動いていなくてもサービスと本体を操作する |
| 口 | CLI `excubitorctl service <code> <start・stop・restart・status・kill-port・claude-port-fix>`、`excubitorctl excubitor <start・stop・restart・status>`。`--json`、`--port=<n>`。TS 版は `npm run ctl -- …` |
| 答え方 | チェーン (未実装)。`status` は単発 |
| 副作用 | あり。`status` はなし。監督役がいなければ起動する (`status` と本体の `stop` は起動しない) |
| 使う相手 | `cli` |
| `waitMs` / `timeoutMs` | 1000 / 頼む操作に従う |

中身は [local-control.request](#local-controlrequest) に従う。終了コードは 0 が成功、1 が失敗、2 が引数の誤り。`--json` の失敗は `{"ok":false,"error":{"code","message"}}`。

| 入力・状況 | 期待結果 |
|---|---|
| `status` | 1 秒以内に終わり、0 |
| ビルドのある `restart` | 単位の行が順に出て、最後に結果 |
| 知らない引数 | 使い方を標準エラーに出し、2 |

切り替え: 今は終わるまで何も出ない。`local-control.request` の版 2 と一緒に変える。
