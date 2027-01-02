# Colab の計算 (`colab`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#colab`。Excubitor 自身の画面でだけ開ける

必須パーツ:

- `colab-state`: 借りた GPU が動きっぱなしになっていないかを見て、止めます。

## 読む

### `colab.read`

Colab の拠点の状態と、動いているジョブ。段は `read`。使うパーツ: `colab-state`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/colab/local-routes.ts) にだけある。C++ 版の口 (native/src/backend/local_colab.hpp) は、隔離した試験の環境でだけ働き、ふだんは 503 を返す 想定する口: `GET /api/v1/colab/site`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `enabled` | 真偽 | 必ず |
| `job` | 組 (空あり) | 必ず |
| `job.deadlineAt` | 時刻 (ミリ秒) | 無い時がある |
| `job.gpu` | 文字 | 無い時がある |
| `job.id` | 文字 | 無い時がある |
| `job.phase` | `accepted` `allocating` `executing` `collecting` `releasing` `release_unknown` `released` | 無い時がある |
| `job.programId` | 文字 | 無い時がある |
| `job.stopReason` | `cancelled` `deadline` `interrupted` (空あり) | 無い時がある |
| `ready` | 真偽 | 必ず |

断り:

- `colab_loopback_required`: Excubitor が動いている PC で開いてください。
- `colab_unavailable`: Colab の仕組みを、今は使えません。

## 行う

### `colab.check`

Colab につながるかを確かめる。段は `write`。使うパーツ: `colab-state`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/colab/local-routes.ts) にだけある。C++ 版の口 (native/src/backend/local_colab.hpp) は、隔離した試験の環境でだけ働き、ふだんは 503 を返す 想定する口: `POST /api/v1/colab/site/readiness`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `ready` | 真偽 | 必ず |

断り:

- `colab_loopback_required`: Excubitor が動いている PC で開いてください。
- `colab_unavailable`: Colab の仕組みを、今は使えません。

### `colab.job.cancel`

Colab のジョブを止める。段は `human`。行う前に確かめる。使うパーツ: `colab-state`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/colab/local-routes.ts) にだけある。C++ 版の口 (native/src/backend/local_colab.hpp) は、隔離した試験の環境でだけ働き、ふだんは 503 を返す 想定する口: `POST /api/v1/colab/site/jobs/:id/cancel`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、64 文字まで | 必須 | `{$reads.site.job.id}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `colab_loopback_required`: Excubitor が動いている PC で開いてください。
- `colab_job_missing`: このジョブは、もうありません。
- `colab_unavailable`: Colab の仕組みを、今は使えません。
