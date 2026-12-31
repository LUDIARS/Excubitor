---
title: AWS の計算 の API
type: interface
service: excubitor
domain: compute
status: draft
---

# AWS の計算 の API

登録した EC2 と ECS Fargate の実行先に、計算の仕事を投入し、照会し、止める。
業務の意味、AWS 側の準備、資源の後始末は [aws-compute.md](../feature/aws-compute.md) に置く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f (2026-12-25、コードを読んだだけで、動かしていない)

## この文書で共通のこと

- 口の頭は `/api/v1/aws-compute`。
- 認証と認可: 共通に加えて、この PC からの接続だけを受ける。転送の header (`forwarded`、`x-forwarded-for`、`x-forwarded-host`、
  `cf-connecting-ip`、`cf-access-jwt-assertion`) が一つでもあれば拒否する。
- 本文は 128 KiB まで (共通の 64 MiB より小さい)。
- `GET` のほかは、本文が要らない口でも `content-type: application/json` が要る。無ければ 415 `json_required`。
- [サービス間の接続](service-link.md)では、`concordia` だけが `compute:control` で頼める。`params` の知らない項目は断る。C++ 版だけにある。
- **どの口も AWS を呼ばない。** 台帳 (SQLite) に書いて答え、裏の loop が 1 秒ごとに 1 件ずつ進める。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 403 | `loopback_required` | 0 | この PC からの接続でない | この PC から呼ぶ |
| 413 | `payload_too_large` | 0 | 本文が 128 KiB を超える | 短くする |
| 500 | `aws_compute_internal_error` | 1 | 台帳か Vault を読み書きできない | 投入では、結果が不明とみなして `aws.job.list` で確かめる |

### 仕事の受領書 (Receipt)

時刻は ISO 8601。`null` はまだ無いことを示す。

| 項目 | 型 | 内容 |
|---|---|---|
| `operation_id` | UUID | Excubitor の番号。照会と停止に使う |
| `job_id` | 文字列 | 呼ぶ側が付けた番号 |
| `target_id`、`runner`、`kind` | 文字列 | `kind` は `ec2` か `fargate` |
| `submission` | `queued`、`submitting`、`unknown`、`accepted`、`rejected`、`discarded` | 投入の進み |
| `release` | `pending`、`requested`、`confirmed`、`not_allocated` | 資源の解放。`confirmed` か `not_allocated` で仕事は終わり |
| `resource_id`、`provider_state` | 文字列か `null` | AWS の資源と、AWS が言う状態 |
| `containers` | `{name, exit_code}` の配列 | Fargate だけ。EC2 の終了コードは分からない |
| `issue` | 文字列か `null` | `credentials_unavailable`、`deadline_elapsed`、`cancelled_before_submit`、`launch_rejected`、`launch_unconfirmed`、`resource_not_visible`、`resource_mismatch`、`observation_failed`、`release_failed`、`invalid_runner_configuration` |
| `created_at`、`deadline` | 時刻 | `deadline` は、要求した時刻と実行先の上限の早い方 |
| `submitted_at`、`observed_at`、`provider_created_at`、`started_at`、`stopped_at`、`stop_requested_at`、`released_at` | 時刻か `null` | |

仕事の状態。終わりは `release` だけで判定する。

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| Ø | 投入。実行先が空いている | 台帳に予約する | `queued` / `pending` | 受付 | 同じ `job_id` と同じ内容は、今の Receipt を返す |
| `queued` | 起動する。資格情報と runner が使える | 送る前に記録し、AWS に 1 回だけ頼む | `accepted` / `pending`。答えを失えば `unknown` / `pending` | - | `unknown` は token と tag で照合を続ける。頼み直さない |
| `queued` | 停止、期限切れ、準備の失敗 | AWS を呼ばない | `discarded` か `rejected` / `not_allocated` | - | 新しい `job_id` で出す |
| `accepted` / `pending` | 停止の要求か `deadline` | 停止を記録し、AWS に頼む | `requested` | - | 終わるまで約 15 秒ごとに見る |
| `pending` か `requested` | AWS が終端の状態を返す | 観測を記録する | `confirmed` | - | - |

## aws.target.list

| 項目 | 内容 |
|---|---|
| 目的 | 運用者と Concordia が、使える実行先と準備の状態を見る |
| 口 | `GET /api/v1/aws-compute/targets`。サービス間の接続では `0x0d0b`。要求に項目は無い |
| 副作用 | なし |
| 使う相手 | `browser`、`concordia` |

要求: 無し。成功の `data`:

| 項目 | 型 | 内容 |
|---|---|---|
| `targets` | 実行先の配列。`id` の順、最大 24 件 | 形は `aws.target.save` |
| `owner` | 文字列 | この拠点の資源に付ける所有者。初めて読むときに作る |
| `credentials` | `{configured}` | Vault に値があり、形が正しいか。権限は確かめていない |

固有のエラーは無い (共通の表)。読取だけで、仕事の状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 資格情報を登録していない | 200。`configured` は `false` |

## aws.target.save

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、実行先を登録するか直す |
| 口 | `PUT /api/v1/aws-compute/targets/:id` |
| 副作用 | あり。台帳に書く。AWS は変えない |
| 使う相手 | `browser` |

要求。ほかの項目は拒否する:

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `id` | 文字列 | 必須 | 英数字で始まる 64 文字以内 (英数字、`_`、`-`)。path と同じ |
| `name` | 文字列 | 必須 | 1〜100 文字 |
| `kind` | 文字列 | 必須 | `ec2` か `fargate` |
| `region` | 文字列 | 必須 | 商用のリージョンの形 |
| `maxRuntimeSeconds` | 整数 | 必須 | 60〜604800 |
| `orphanPolicy` | 文字列 | 任意 | `report` (既定) か `terminate` |
| `runners` | 配列 | 必須 | 1〜12 件。`id` は重ならない。`inputKeys` は大文字で始まる名前を 16 件まで |
| `image`、`instanceType`、`subnet`、`securityGroup`、`instanceProfile` | - | `ec2` だけ。`instanceProfile` は任意 | AWS の ID の形。runner は `executable` (絶対パス) と `args` (12 件まで) |
| `cluster`、`taskDefinition`、`subnets`、`securityGroups`、`assignPublicIp` | - | `fargate` だけ | ARN は `region` と同じ account のもの。runner は `container` と `command` (任意、1〜12 件) |

成功の `data`: `target` に、既定値を入れた形。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_target`。`fields` に、合わない項目の path の配列 | 0 | 値域に合わない | `fields` を直す |
| 400 | `target_id_mismatch` | 0 | path と `id` が違う | 揃える |
| 409 | `target_busy` | 1 | 解放の済んでいない仕事がある | 終わるのを待つ |
| 409 | `target_limit` | 0 | 24 件を超える | 要らないものを消す |

同じ要求を何度出しても同じになる。

| 入力・状況 | 期待結果 |
|---|---|
| 仕事の途中で設定を直す | 409 `target_busy`。変わらない |

## aws.target.remove

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、使わない実行先を消す |
| 口 | `DELETE /api/v1/aws-compute/targets/:id` |
| 副作用 | あり。台帳から消す。前の仕事の記録と AWS の資源は残る |
| 使う相手 | `browser` |

要求: path の `id`。成功: 204。本文は無い。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `target_not_found` | 0 | 実行先が無い。二度目の削除も同じ | 消えているので、そのままでよい |
| 409 | `target_busy` | 1 | 解放の済んでいない仕事がある | 終わるのを待つ |

| 入力・状況 | 期待結果 |
|---|---|
| 仕事の終わった実行先 | 204。仕事の一覧には記録が残る |

## aws.orphan.read

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、期限を過ぎて残った資源と、その扱いを見る |
| 口 | `GET /api/v1/aws-compute/orphans` |
| 副作用 | なし。棚卸しは裏の loop が、前の回の終わりから 5 分後に始める |
| 使う相手 | `browser` |

要求: 無し。成功の `data`: `sweep` は、一度も終わっていないか実行先が無ければ `null`。あれば次の形。

| 項目 | 型 | 内容 |
|---|---|---|
| `completed_at` | 時刻 | 最後に終わった棚卸し |
| `errors`、`expired` | 整数 | `errors` が 0 でなければ、見ていない所がある |
| `resources` | `{resource_id, target_id, expires_at, action}` の配列。最大 100 件 | `action` は `reported`、`stop_requested`、`stop_failed` |

固有のエラーは無い (共通の表)。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 起動の直後 | 200。`sweep` は `null` |

## aws.job.submit

| 項目 | 内容 |
|---|---|
| 目的 | Concordia か AI が、登録した runner を 1 回だけ起動する |
| 口 | チェーンは[サービス間の接続](service-link.md)の `0x0d08`。`POST /api/v1/aws-compute/jobs` は「切り替え」の表のまま |
| 版 | 1。項目の追加は互換 |
| 認証と認可 | この文書で共通のこと。安全モードでは受けない |
| 副作用 | あり。AWS に課金される資源を作る |
| 使う相手 | `concordia`、`mcp` (`excubitor_aws_compute_submit`) |
| `waitMs` | 1000 |
| `timeoutMs` | 60000。loop の間隔 1 秒、起動までの AWS の呼び出し 3 回 (STS、タスク定義、起動。1 回 8 秒) で 24 秒、次に見るまで 15 秒、照合の 2 回で 16 秒、残りは余裕。loop は一度に 1 件しか進めないので、ほかの仕事が多いと超えることがある |
| `retainMs` | 3600000 |
| `durable` | `true`。今も台帳に残る |
| `cancel` | `none`。止めるには `aws.job.cancel` を使う。チェーンが終わった後も止められる必要があるため |
| 同時に進める数 | 実行先ごとに 1。超えたら `target_busy` |

**このチェーンは、起動を確かめた所で終わる。** 仕事の長さは 7 日まであり、チェーンの `Ms` の上限 (24 時間) に収まらない。
その後の観測と終わりは `aws.job.read` で読む。

要求。`0x0d08` では、`ctx` と、次の項目を持つ map の `job` を渡す。ほかの項目は拒否する:

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `target_id`、`runner` | 文字列 | 必須 | 英数字で始まる 64 文字以内 |
| `job_id` | 文字列 | 必須 | 英数字で始まる 128 文字以内 (英数字、`_`、`.`、`:`、`-`)。仕事ごとに一つ |
| `inputs` | 名前と文字列の map | 任意 | 16 件まで。名前は runner の `inputKeys` にあるもの。値は 512 文字以内。秘密を入れない |
| `deadline` | 時刻 | 必須 | 時差付きの ISO 8601。過去は不可 |

```text
aws-job-submit
├─ reserve                 台帳に予約する
└─ launch   after reserve  AWS に起動を頼み、資源の番号を得る
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 (再試行) | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `reserve` | - | 必須 | `operationId:Id, deadline:Time` | `target-busy` (可)、`target-not-found`、`runner-not-found`、`invalid-inputs`、`deadline-elapsed`、`credentials-unavailable`、`job-conflict` (不可)、`journal-unavailable` (可。`unknown`) | 自分 | すぐ |
| `launch` | `reserve` | 必須 | `resourceId:文字列, kind:文字列` | `launch-rejected`、`invalid-runner-configuration`、`credentials-unavailable`、`cancelled-before-submit`、`deadline-elapsed` (どれも、同じ `job_id` では再試行不可) | `aws` | 上限 59 秒 |

- 深さは 2、単位の数は 3。並列の兄弟は無い。
- `reserve` の `operationId` は、`pending` の間から照会と停止に使ってよい。
- 予約できない理由は、拒否ではなく `reserve` の失敗で答える。予約するのは、チェーンを台帳に残した後にする。
- 残る副作用: `launch` の `failed` は `none` (AWS が確かに断ったか、呼ぶ前)。`timed_out` は `unknown` で、資源があるかもしれない。
  Excubitor は照合を続ける。呼ぶ側は `aws.job.read` で確かめ、別の `job_id` で出し直さない。

成功の `data`: Receipt。`pending` の間は入れない。

| 番号 | 理由 | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| `0x0d03` | - | 0 | 要求の表に合わない | 要求を直す |
| `0x0d04` | - | 0 | `concordia` でない、`compute:control` が無い | 登録を確かめる |
| `0x0d07` | `launch_disabled` | 0 | 安全モード | 安全モードを解く |

`reserve` の失敗の復旧は、`target-busy` なら終わるのを待つ。`credentials-unavailable` なら登録する。`job-conflict` なら前の仕事を確かめ、新しい仕事なら
`job_id` を変える。ほかは一覧か要求を直す。

根の失敗は `child-failed`。固有の状態は「仕事の状態」の表。`job_id` はチェーンの識別と別に、いつまでも重なりを見分ける。

| 入力・状況 | 期待結果 |
|---|---|
| 起動が 1 秒以内に済む | `succeeded` の応答一つ。push は無い |
| 起動に 5 秒かかる | 1 秒で `pending`。`reserve` の `operationId` が入っている。残りは push |
| AWS が容量の不足で断る | `launch` は `failed` (`launch-rejected`)、根は `failed`。資源は無い |
| 起動の答えを失い、照合でも見えない | 60 秒で `timed_out`、`effect` は `unknown`。`aws.job.read` の `submission` は `unknown` |
| 同じ `job_id` と同じ内容を、新しい `chain` で出す | 新しく起動しない。今の仕事の `launch` の結果で答える |
| 途中で Excubitor が再起動 | 仕事は続き、チェーンは `interrupted`。同じ `job_id` を新しい `chain` で出すと、今の仕事で答える |

切り替え:

| 項目 | 内容 |
|---|---|
| 今の口 | `POST /api/v1/aws-compute/jobs`。予約して 202 と Receipt。同じ内容の出し直しは 200。拒否は 400、404、409、503 と `{"error": 符号}` |
| 今の相手 | Concordia (TS の `src/cloud-work/aws-excubitor.ts`。1 回 10 秒、全体 20 秒で切る。C++ の側にはまだ無い)、MCP (10 秒) |
| 変わること | 口が `0x0d08` になる。起動したことと断られたことが push で届く。問い合わせを繰り返すのは、起動の後だけになる |
| 並べて動かす間 | Concordia の C++ の側と MCP が移るまで残す |

## aws.job.list

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が履歴を見る。Concordia が、答えを失った投入を `job_id` で探す |
| 口 | `GET /api/v1/aws-compute/jobs` |
| 副作用 | なし |
| 使う相手 | `browser`、`concordia`、`mcp` (`excubitor_aws_compute_list`) |

要求 (query): `active` (`true` か `false`。既定 `false` で全部)、`limit` (1〜100、既定 50)、`offset` (0〜1000000、既定 0)。
成功の `data`: `jobs` に、新しい順の Receipt の配列。全体の件数は返さない。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_query` | 0 | 値域に合わない | 要求を直す |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 頁をめくる間に仕事が増える | 前の頁の仕事がもう一度出ることがある。`operation_id` で重なりを除く |

## aws.job.read

| 項目 | 内容 |
|---|---|
| 目的 | 投入した側が、仕事の進み、終了コード、解放を読む |
| 口 | `GET /api/v1/aws-compute/jobs/:id`。サービス間の接続では `0x0d09` |
| 副作用 | なし。AWS へは聞かず、最後の観測を返す |
| 使う相手 | `concordia`、`mcp` (`excubitor_aws_compute_status`) |

要求: path の `id` (`operation_id`)。成功の `data`: Receipt。いつの観測かは `observed_at` で分かる。
`0x0d09` では `operationId` か `jobId` のどちらか一つを渡す。成功は `job` に Receipt、無ければ `0x0d07` (`job_not_found`)。
答えを失った投入は `jobId` で探せるので、一覧をめくらなくてよい。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `job_not_found` | 0 | 台帳に無い | `operation_id` を確かめる |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| コンテナが 1 で終わり、タスクが止まった | `release` は `confirmed`、`containers` の `exit_code` は 1 |
| AWS に聞けない | 200。`issue` は `observation_failed`、ほかは前の観測のまま |

## aws.job.cancel

| 項目 | 内容 |
|---|---|
| 目的 | 運用者か Concordia が、仕事を期限より早く止める |
| 口 | `POST /api/v1/aws-compute/jobs/:id/cancel`。サービス間の接続では `0x0d0a` |
| 副作用 | あり。停止の要求を台帳に書く。AWS へ頼むのは裏の loop |
| 使う相手 | `browser`、`concordia`、`mcp` (`excubitor_aws_compute_cancel`) |

台帳に書くだけで答えるので `単発` とする。止まったことは `aws.job.read` の `release` で確かめる。

要求: path の `id`。本文は読まないが、`content-type: application/json` が要る。
成功: まだ終わっていなければ 202、もう終わっていれば 200。`data` は Receipt。`0x0d0a` では `operationId` を渡し、`job` に Receipt が返る。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `job_not_found` | 0 | 台帳に無い | `operation_id` を確かめる |
| 415 | `json_required` | 0 | `content-type` が無い | 付けて出し直す |

状態は「仕事の状態」の表。もう一度出しても、最初の停止の時刻は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 起動の前 | 202。次の loop で `discarded` / `not_allocated` になる |
| 動いている仕事 | 202。`release` は `requested`。AWS の終端を見てから `confirmed` |
| 終わった仕事 | 200。変わらない |
