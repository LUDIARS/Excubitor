# AWS の計算ジョブ (`aws-job`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#aws-job`。Excubitor 自身の画面でだけ開ける

受け取る値 (`#aws-job?名前=値`): `id`

必須パーツ:

- `aws-job-view`: ジョブの様子を見て、止めます。

## 読む

### `aws.job.read`

AWS の計算ジョブ 1 つ。段は `read`。使うパーツ: `aws-job-view`

今の口: `GET /api/v1/aws-compute/jobs/:id`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、64 文字まで | 必須 | `{$props.id}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `containers` | 並び | 必ず |
| `containers[].exit_code` | 整数 (空あり) | 必ず |
| `containers[].name` | 文字 | 必ず |
| `created_at` | ISO 8601 の時刻 | 必ず |
| `deadline` | ISO 8601 の時刻 | 必ず |
| `issue` | 文字 (空あり) | 必ず |
| `job_id` | 文字 | 必ず |
| `kind` | 文字 | 必ず |
| `observed_at` | ISO 8601 の時刻 (空あり) | 必ず |
| `provider_state` | 文字 (空あり) | 必ず |
| `release` | `pending` `requested` `confirmed` `not_allocated` | 必ず |
| `released_at` | ISO 8601 の時刻 (空あり) | 必ず |
| `resource_id` | 文字 (空あり) | 必ず |
| `runner` | 文字 | 必ず |
| `started_at` | ISO 8601 の時刻 (空あり) | 必ず |
| `stopped_at` | ISO 8601 の時刻 (空あり) | 必ず |
| `target_id` | 文字 | 必ず |

断り:

- `loopback_required`: Excubitor が動いている PC で開いてください。
- `job_not_found`: このジョブは見つかりません。
- `aws_compute_internal_error`: 計算の記録を読めませんでした。

## 行う

### `aws.job.cancel`

AWS の計算ジョブを止める。段は `human`。行う前に確かめる。使うパーツ: `aws-job-view`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/aws-compute/router.ts) にだけある。C++ 版の口 (native/src/backend/local_queue.hpp) は、隔離した試験の環境でだけ働き、ふだんは 503 を返す 想定する口: `POST /api/v1/aws-compute/jobs/:id/cancel`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、64 文字まで | 必須 | `{$props.id}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `loopback_required`: Excubitor が動いている PC で開いてください。
- `job_not_found`: このジョブは見つかりません。
- `queue_unavailable`: 計算の順番待ちを、今は使えません。

## 移る先

`#aws-jobs`
