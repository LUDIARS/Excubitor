---
title: Colab の計算 の API
type: interface
service: excubitor
domain: compute
status: draft
---

# Colab の計算 の API

拠点の Colab の仕事を、本社から依頼し、照会し、止め、成果を受け取る。拠点の側の画面の口も含む。
業務の意味、導入、本人の同席の決まりは [colab-site-runner.md](../feature/colab-site-runner.md) に置く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f (2026-12-25、コードを読んだだけで、動かしていない)

## この文書で共通のこと

- 口の頭は `/api/v1/colab`。`site` の口はこの Excubitor の仕事、`peers/:site` の口は、設定した一つの拠点への依頼である。
- 認証と認可: 共通に加えて、この PC からの接続だけを受ける。転送の header が一つでもあれば拒否する
  ([aws-compute.md](aws-compute.md#この文書で共通のこと) と同じ条件)。
- 本文は 4096 バイトまで (共通の 64 MiB より小さい)。
- `GET` のほかは、本文が要らない口でも `content-type: application/json` が要る。無ければ 415 `json_required`。
- [サービス間の接続](service-link.md)では、`concordia` だけが `compute:control` で頼める。`peers` の口のチェーンはそこだけにあり、C++ 版だけにある。
  拠点へは今までの口で聞くので、拠点の側が古くてもよい。
- 拠点どうしの口 `/api/v1/federation/colab/jobs*` は、拠点間の専用の listener が Cernere の許可を確かめて受ける。ここでは、呼ぶ相手としてだけ扱う。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 403 | `colab_loopback_required` | 0 | この PC からの接続でない | この PC から呼ぶ |
| 413 | `colab_request_too_large` | 0 | 本文が 4096 バイトを超える | 短くする |

### 仕事の受領書 (Receipt)

時刻は epoch ミリ秒。ほかの項目は無い。

| 項目 | 型 | 内容 |
|---|---|---|
| `id` | UUID | 拠点の仕事の番号 |
| `programId`、`sourceRevision`、`gpu` | 文字列 | 依頼と同じ |
| `phase` | `accepted`、`allocating`、`executing`、`collecting`、`releasing`、`release_unknown`、`released` | `released` で終わり |
| `outcome` | `completed`、`failed`、`unknown`、`cancelled`、`deadline`、`interrupted`、`null` | 実行の結果 |
| `stopReason` | `cancelled`、`deadline`、`interrupted`、`null` | |
| `createdAt`、`deadlineAt` | 整数 | `deadlineAt` は、依頼と拠点の上限の早い方 |
| `files` | `{name, bytes, sha256}` の配列。最大 9 件 | 回収した成果。`cc-result.json` は 128 KiB、ほかは 16 MiB まで |
| `events` | `{at, phase}` の配列。最大 10 件 | |

仕事の状態。**終わりは `phase` が `released` かどうかだけで判定する。** `outcome` は先に入る。

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| Ø | 依頼。拠点が空いていて、CLI が使える | 台帳に書き、裏で始める | `accepted` | 受付 | 同じ `idempotencyKey` と同じ内容は、今の Receipt を返す |
| `accepted`〜`collecting` | 停止、期限、拠点の再起動 | 実行を止める | `releasing` | - | 始め直さない |
| `releasing` | 停止の後の一覧から割当が消えた | 無し | `released` | - | - |
| `releasing` | 消えたことを確かめられない | 無し | `release_unknown` | - | 拠点が 15 秒ごとに確かめ直す。その間は次の仕事を受けない |

### 拠点へ一回聞く API の木

`colab.peer.job.read`、`colab.peer.job.cancel`、`colab.peer.job.collect` は同じ形のチェーンにする。

```text
<API の名前>
├─ peer-check                   登録した拠点かを確かめる
└─ site-call  after peer-check  拠点の Excubitor に聞く
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 (再試行) | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `peer-check` | - | 必須 | なし。通ったことだけを示す | なし。断るときは受付の前に拒否する | 自分 | すぐ |
| `site-call` | `peer-check` | 必須 | なし。根の `data` に入れる | `site-unverified` (可)。拠点が断れば、その符号から `colab_` を除きハイフンに直したもの (`job-missing` など。不可)。知らない符号は `refused` | 拠点の `excubitor` | 上限 30 秒 |

- 深さは 2、単位の数は 3。並列の兄弟は無い。
- 共通の値: 版 1、`waitMs` 1000、`timeoutMs` 35000 (拠点への呼び出しの上限 30 秒に、手元の 5 秒 (案) を足した)、
  `retainMs` 3600000、`cancel` は `none`、同時に進める数は拠点ごとに 4。
- 根の失敗は `child-failed`。固有の状態は「仕事の状態」の表だけ。受付、読み直し、期限は
  [ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作) に従う。

要求の拒否。`colab.peer.job.submit` でも同じ。

| 番号 | 理由 | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| `0x0d03` | - | 0 | 要求の項目が定義と違う | 要求を直す |
| `0x0d04` | - | 0 | `concordia` でない、`compute:control` が無い | 登録を確かめる |
| `0x0d05` | - | 1 | 一回聞く API の、同時に進める数の上限 | 時間を置く |
| `0x0d07` | `colab_site_not_registered` | 0 | `site` が設定の拠点でない、登録が無い、止めてある | 登録を確かめる |
| `0x0d07` | `colab_job_missing` | 0 | `id` が UUID でない。形が正しくて仕事が無いときは、拠点が断る | `id` を確かめる |

今の HTTP では、拠点の答えを次のように返す。拠点の `error` は `colab_` で始まるものだけを通す。

| HTTP | `error` | `retryable` | 条件 |
|---|---|---|---|
| 拠点と同じ | 拠点の符号 | 0 | 拠点が断った。例: 403 `colab_peer_forbidden`、404 `colab_job_missing` |
| 拠点と同じ | `colab_site_rejected` | 0 | 拠点が、`colab_` で始まらない理由で断った |
| 502 | `colab_site_response_unverified` | 読むだけなら 1、ほかは不明 | つながらない、時間切れ、応答の形か指紋が違う、拠点間の鍵の設定が無い。どれも同じ答えになる |

共通の受け入れケース:

| 入力・状況 | 期待結果 |
|---|---|
| 拠点が 1 秒以内に答える | `succeeded` の応答一つ。push は無い |
| 拠点が 5 秒で答える | 1 秒で `pending`、終わったら push |
| 拠点につながらない | `site-call` は `failed` (`site-unverified`)、根は `failed`。`cancel` では `effect` は `unknown` |

共通の切り替え: 今は拠点が答えるまで待つ。相手は Concordia (TS の `src/cloud-work/colab-site-excubitor.ts`。35 秒で切る。
C++ の側にはまだ無い)。変わることは、1 秒で答えることと、つながらないことと断られたことを見分けられること。Concordia の C++ の側が移るまで残す。

## colab.site.read

| 項目 | 内容 |
|---|---|
| 目的 | 拠点の所有者が、拠点の状態と、今の仕事を見る |
| 口 | `GET /api/v1/colab/site` |
| 副作用 | なし |
| 使う相手 | `browser` (3 秒ごと) |

要求: 無し。成功の `data`: `enabled` (真偽)、`ready` (真偽。最後に確かめたときの結果)、`job` (解放の済んでいない仕事の Receipt か `null`)。
固有のエラーは無い (共通の表)。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 設定の無い Excubitor | 200。`{"enabled":false,"ready":false,"job":null}` |
| 接続を一度も確かめていない | 200。`ready` は `false` |

## colab.site.check

| 項目 | 内容 |
|---|---|
| 目的 | 拠点の所有者が、Colab の CLI にログインできているかを確かめる |
| 口 | `POST /api/v1/colab/site/readiness`。チェーン (未実装) |
| 版 | 1 |
| 認証と認可 | この文書で共通のこと |
| 副作用 | なし。最後に確かめた結果をメモリに持つだけ |
| 使う相手 | `browser` |
| `waitMs` | 1000 |
| `timeoutMs` | 20000。CLI の 1 回の上限 15 秒に、手元の 5 秒 (案) を足した |
| `retainMs` | 3600000 |
| `durable` | `false`。副作用が無いので、やり直せる |
| `cancel` | `none` |
| 同時に進める数 | 1。確かめている間の要求は、断らずに同じ結果を受け取る |

要求: 無し (本文は読まない)

```text
colab-site-check
└─ cli-usage      CLI に、ログイン済みの利用量を聞く
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 (再試行) | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `cli-usage` | - | 必須 | `ready:真偽` | なし。使えないことは `ready:false` で返す | 自分の子プロセス (`colab`) | 上限 15 秒 |

深さは 2、単位の数は 2。並列の兄弟は無い。残る副作用は無い。

成功の `data`: `ready` (真偽)。**使えなくても `succeeded` である。** 理由 (無効、安全モード、置き場所、CLI の失敗) は返さない。
要求を拒否する `code` は共通の表だけ。根の失敗は `child-failed`。固有の状態は無く、受付、読み直し、期限は
[ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作) に従う。

| 入力・状況 | 期待結果 |
|---|---|
| 拠点の設定が無い | すぐに `succeeded`、`ready` は `false` |
| CLI が 5 秒かかる | 1 秒で `pending`、終わったら push |
| CLI が 15 秒で終わらない | `succeeded`、`ready` は `false`。`cli-usage` の子プロセスは止める |
| CLI を起動できず、確かめる処理そのものが壊れる | `cli-usage` は `failed`、根は `failed` |

切り替え: 今の口は `POST /api/v1/colab/site/readiness` で、確かめ終わるまで答えない。相手は拠点の画面 (`frontend/src/pages/ColabSite.tsx`。20 秒で切る)。
変わることは、1 秒で答えること。画面が移るまで残す。

## colab.site.job.cancel

| 項目 | 内容 |
|---|---|
| 目的 | 拠点の所有者が、自分の PC で動く仕事を止める |
| 口 | `POST /api/v1/colab/site/jobs/:id/cancel` |
| 副作用 | あり。停止を台帳に書き、動いている処理に伝える |
| 使う相手 | `browser` |

停止を記録して答えるだけなので `単発` とする。止まって解放されたことは `colab.site.read` の `phase` で確かめる。

要求: path の `id` (UUID)。本文は読まないが、`content-type: application/json` が要る。成功の `data`: Receipt。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `colab_job_missing` | 0 | 仕事が無い、`id` が UUID でない | `id` を確かめる |
| 415 | `json_required` | 0 | `content-type` が無い | 付けて出し直す |

状態は「仕事の状態」の表。もう一度出してよい。

| 入力・状況 | 期待結果 |
|---|---|
| 動いている仕事 | 200。`stopReason` は `cancelled` |
| 解放の済んだ仕事 | 200。変わらない |
| `release_unknown` の仕事 | 200。解放の確かめ直しがすぐ始まる |

## colab.peer.job.submit

| 項目 | 内容 |
|---|---|
| 目的 | Concordia が、本人が始めた仕事を拠点に 1 回だけ依頼し、解放まで見届ける |
| 口 | チェーンは[サービス間の接続](service-link.md)の `0x0d0c`。`POST /api/v1/colab/peers/:site/jobs` は「切り替え」の表のまま |
| 版 | 1。項目の追加は互換でない (拠点は知らない項目を断る) |
| 認証と認可 | この文書で共通のこと。拠点の側で、本社の許可、`ownerId`、登録したプログラムを確かめる |
| 副作用 | あり。Google の計算資源を割り当て、プログラムを実行する |
| 使う相手 | `concordia` |
| `waitMs` | 1000 |
| `timeoutMs` | 43290000。拠点の実行の上限 (設定の最大 12 時間 = 43200000) に、拠点への依頼の 30 秒と、解放の 60 秒を足した |
| `retainMs` | 3600000 |
| `durable` | `true`。拠点の台帳には今も残る。本社の Excubitor には今は残らない |
| `cancel` | `cooperative`。`CancelChain` で、拠点の仕事を止めて、解放まで進める |
| 同時に進める数 | 拠点ごとに 1 (解放が済むまで)。超えたら `accept` を `site-busy` で終える |

要求。`0x0d0c` では、`ctx`、`site`、次の項目を持つ map の `job` を渡す。ほかの項目は拒否する:

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `idempotencyKey` | 文字列 | 必須 | 英数字で始まる 80 文字以内 (英数字、`.`、`_`、`-`)。試行ごとに一つ |
| `ownerId`、`programId` | 文字列 | 必須 | 同じ形。拠点の設定にあるもの |
| `ownerStart` | `true` | 必須 | 本人が始めたこと |
| `sourceRevision` | 文字列 | 必須 | 小文字の 16 進 40 文字 |
| `programSha256` | 文字列 | 必須 | 小文字の 16 進 64 文字 |
| `gpu` | 文字列 | 必須 | `T4`、`L4`、`G4`、`H100`、`A100` |
| `deadlineAt` | 整数 | 必須 | epoch ミリ秒。未来 |
| `code`、`data` | 文字列 | 必須 | `public`、`non_confidential` だけ |

```text
colab-peer-job
├─ peer-check                      登録した拠点かを確かめる
└─ site-job    after peer-check    拠点の Excubitor に依頼する
   ├─ accept                       拠点が条件を確かめ、台帳に書く
   └─ session  after accept        割当から解放まで
      ├─ allocate                  専用の実行環境を割り当てる
      ├─ execute  after allocate   プログラムを実行する
      └─ collect  after execute    成果を取り出して確かめる
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 (再試行) | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `peer-check` | - | 必須 | なし。通ったことだけを示す | なし。断るときは受付の前に拒否する | 自分 | すぐ |
| `site-job` | `peer-check` | 必須 | なし | `child-failed` | 拠点の `excubitor` | 上限 12 時間と 90 秒 |
| `accept` | - | 必須 | `id:Id, deadlineAt:整数` | `start-not-allowed`、`program-mismatch`、`deadline-elapsed`、`idempotency-conflict` (どれも不可)、`site-busy`、`not-ready` (可)、`site-unverified` (可。結果は不明)、`refused` (ほかの理由で断った。不可) | 拠点の `excubitor` | 上限 15 秒 (CLI の確認) |
| `session` | `accept` | 必須 | `outcome:文字列, released:真偽` | `child-failed`、`release-unknown` (不可) | 拠点の `excubitor` | 期限まで。解放の確認は上限 60 秒 |
| `allocate` | - | 必須 | なし。割当の名前は拠点の外に出さない | `allocation-failed` (不可。割り当てられたかは不明) | `google-colab` (CLI) | 上限 90 秒と、一覧の照合 30 秒 |
| `execute` | `allocate` | 必須 | なし。出力は拠点の外に出さない | `program-failed` (不可) | `google-colab` (CLI) | 仕事の期限まで |
| `collect` | `execute` | 必須 | `files:{name, bytes, sha256}[]` | `artifact-invalid` (不可) | `google-colab` (CLI) | 1 件 45 秒まで、最大 9 件。仕事の期限まで |

- 深さは 4、単位の数は最大 8。並列の兄弟は無い。
- 拠点の側に木は無い。本社の Excubitor が 5 秒ごとに Receipt を聞き、`events` に出た段で単位を進める。拠点が答えない間は待ち、答えたときに追い付く。
- 期限、停止、拠点の再起動で終わったときは、動いていた単位が `deadline-elapsed`、`cancelled`、`interrupted` で失敗する。このチェーンの取消で止まったときは `cancelled` で終わる。
- **解放は `session` 自身の仕事とする。** 子が終わったら、失敗でも取消でも必ず行う。子の単位にすると、取消で `skipped` になる。
- 残る副作用: 割当を頼む前の失敗は `none`。解放を確かめたら `committed` (使った分だけが残る)。確かめられなければ `unknown` で、課金が続くことがある。
- 途中の結果は案である。`collect` の `files` は、根が `succeeded` になってから成果として使う。

成功の `data`: 最後の Receipt。`pending` の間は入れない。終了コードが 0 でなければ `outcome` は `failed` で、根は `succeeded` のままとする。

| `code` | `retryable` | 条件 | 復旧 |
|---|---|---|---|
| `colab_invalid_submit` | 0 | 要求の表に合わない | 要求を直す |
| 上の「要求を拒否する `code`」 | 同じ | `colab_job_missing` を除く | 同じ |

根の失敗は `child-failed`。状態は「仕事の状態」の表。`idempotencyKey` は、チェーンの識別と別に、いつまでも重なりを見分ける。

| 入力・状況 | 期待結果 |
|---|---|
| 拠点が 1 秒以内に断る (`site-busy`) | `accept` は `failed`、`failed` の応答一つ。何も割り当てていない |
| ふつうの仕事 | 1 秒で `pending`。`accept`、`allocate`、`collect` の結果と終わりが push で届く |
| 割当に失敗 | `allocate` は `failed`、`execute` と `collect` は `skipped`。`session` は解放を試みてから `failed` |
| 依頼の答えを失う | `accept` は `failed` (`site-unverified`)、`effect` は `unknown`。同じ `idempotencyKey` で出し直し、今の Receipt を得る |
| 実行の途中で取消 | 拠点が止めて解放する。確かめたら `cancelled` |
| 途中で本社の Excubitor が再起動 | 拠点の仕事は続き、チェーンは `interrupted`。同じ `idempotencyKey` を新しい `chain` で出すと、今の段まで進んだ木で続きが見える |

切り替え:

| 項目 | 内容 |
|---|---|
| 今の口 | `POST /api/v1/colab/peers/:site/jobs`。拠点が受け付けたら 202 と Receipt、同じ内容の出し直しは 200。その後は問い合わせで読む。拠点の拒否は 400 `colab_program_mismatch`・`colab_deadline_elapsed`、403 `colab_start_not_allowed`・`colab_peer_forbidden`、409 `colab_site_busy`・`colab_idempotency_conflict`、503 `colab_not_ready` |
| 今の相手 | Concordia (TS の `src/cloud-work/colab-site-excubitor.ts`。35 秒で切る)。C++ の側にはまだ無い |
| 変わること | 進みと終わりが push で届く。本社の Excubitor も仕事を覚える |
| 並べて動かす間 | Concordia の C++ の側が移るまで残す。拠点の Excubitor が古い間も残す |

## colab.peer.job.read

| 項目 | 内容 |
|---|---|
| 目的 | Concordia が、拠点の仕事の今の状態を読む |
| 口 | `GET /api/v1/colab/peers/:site/jobs/:id`。チェーンは `0x0d0d` |
| 認証と認可 | この文書で共通のこと。拠点の側で、本社の許可を確かめる |
| 副作用 | なし |
| 使う相手 | `concordia`。無い `id` を聞いて、拠点までの経路の確認にも使う |
| `durable` | `false` |

要求: `site` と `id` (HTTP では path)。ほかの値、木、エラー、切り替えは「拠点へ一回聞く API の木」に従う。
成功の `data`: Receipt。読取だけで、仕事の状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 仕事が無い `id` | `site-call` は `refused`。今の HTTP では 404 `colab_job_missing` |

## colab.peer.job.cancel

| 項目 | 内容 |
|---|---|
| 目的 | Concordia が、拠点の仕事を止める。依頼のチェーンが終わったか、別の人が始めた仕事にも使える |
| 口 | `POST /api/v1/colab/peers/:site/jobs/:id/cancel`。チェーンは `0x0d0e` |
| 認証と認可 | この文書で共通のこと。拠点の側で、本社の許可を確かめる |
| 副作用 | あり。拠点の台帳に停止を書き、動いている処理に伝える |
| 使う相手 | `concordia` |
| `durable` | `true` |

要求: `site` と `id` (HTTP では path)。ほかの値、木、エラー、切り替えは「拠点へ一回聞く API の木」に従う。
成功の `data`: 停止を記録した後の Receipt。解放の終わりは待たない。もう一度出してよい。

| 入力・状況 | 期待結果 |
|---|---|
| 答えを失う | `effect` は `unknown`。`colab.peer.job.read` の `stopReason` で確かめるか、出し直す |

## colab.peer.job.collect

| 項目 | 内容 |
|---|---|
| 目的 | Concordia が、成果の一覧か、ファイルを一つ受け取る |
| 口 | `POST /api/v1/colab/peers/:site/jobs/:id/collect`。チェーンは `0x0d0f` |
| 認証と認可 | この文書で共通のこと。拠点の側で、本社の許可を確かめる |
| 副作用 | なし。拠点に写しが残る |
| 使う相手 | `concordia` |
| `durable` | `false` |

要求: `site` と `id` (HTTP では path)。本文は `name` (任意、120 文字以内のファイル名) だけ。
ほかの値、木、共通のエラー、切り替えは「拠点へ一回聞く API の木」に従う。

成功の `data`:

| 要求 | 内容 |
|---|---|
| `name` を省く | `files` に `{name, bytes, sha256}` の配列 (1〜9 件) |
| `name` を書く | 今は、ファイルの中身を `application/octet-stream` で返す。`content-length`、`x-artifact-sha256`、`content-disposition` が付く |

チェーンでは、中身を封筒に入れない。`name`、`bytes`、`sha256` と、中身を取りに行く名前の `ref` を返し、
受け取る側が [`site.file.read`](service-link.md#sitefileread) で順に読む。`ref` で読めるのは、頼んだ相手だけ。

| 固有の失敗 (今の HTTP) | `retryable` | 条件 | 復旧 |
|---|---|---|---|
| 400 `colab_invalid_collect` | 0 | 要求の形が違う | 要求を直す |
| 409 `colab_artifacts_unavailable` | 1 | まだ回収していない、または回収に失敗した | Receipt の `files` を確かめる |
| 404 `colab_artifact_missing` | 0 | その名前の成果が無い | 一覧を読む |
| 503 `colab_artifact_unavailable` | 0 | 拠点の写しが無いか、指紋が違う | 人が拠点を確かめる |

読取だけで、仕事の状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 途中で中身が変わった | 502 `colab_site_response_unverified`。壊れた中身を渡さない |
| 解放の後 | 受け取れる |
