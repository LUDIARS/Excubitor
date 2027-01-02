# AWS の計算 (`aws-jobs`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#aws-jobs`

必須パーツ:

- `aws-job-list`: 動きっぱなしのジョブがないかを見ます。
- `aws-sweep`: お金がかかり続ける、片付いていない機械を見つけます。

## 読む

### `aws.job.list`

AWS の計算ジョブ。段は `read`。使うパーツ: `aws-job-list`

今の口: `GET /api/v1/aws-compute/jobs`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `active` | `true` `false` | 任意 | `{$state.active}` |
| `limit` | 整数 | 任意 | `100` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `jobs[].deadline` | ISO 8601 の時刻 | 必ず |
| `jobs[].issue` | 文字 (空あり) | 必ず |
| `jobs[].job_id` | 文字 | 必ず |
| `jobs[].operation_id` | 文字 | 必ず |
| `jobs[].provider_state` | 文字 (空あり) | 必ず |
| `jobs[].release` | `pending` `requested` `confirmed` `not_allocated` | 必ず |
| `jobs[].submission` | 文字 | 必ず |
| `jobs[].target_id` | 文字 | 必ず |

1 件も無い時: 「ジョブはありません。」

断り:

- `loopback_required`: Excubitor が動いている PC で開いてください。
- `invalid_query`: 探し方の値が違います。
- `aws_compute_internal_error`: 計算の記録を読めませんでした。

limit は 100 まで

### `aws.orphans`

片付いていない AWS の機械の見回り。段は `read`。使うパーツ: `aws-sweep`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/aws-compute/router.ts) にだけある。C++ 版の口 (native/src/backend/local_registry.hpp) は、隔離した試験の環境でだけ働き、ふだんは 503 を返す 想定する口: `GET /api/v1/aws-compute/orphans`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `sweep` | 組 (空あり) | 必ず |
| `sweep.completed_at` | ISO 8601 の時刻 | 無い時がある |
| `sweep.errors` | 整数 | 無い時がある |
| `sweep.expired` | 整数 | 無い時がある |
| `sweep.resources` | 並び | 無い時がある |
| `sweep.resources[].action` | 文字 | 無い時がある |
| `sweep.resources[].expires_at` | ISO 8601 の時刻 | 無い時がある |
| `sweep.resources[].resource_id` | 文字 | 無い時がある |
| `sweep.resources[].target_id` | 文字 | 無い時がある |

断り:

- `loopback_required`: Excubitor が動いている PC で開いてください。
- `registry_unavailable`: 実行先の登録を、今は読めません。

## 移る先

`#aws-job`、`#aws-targets`
