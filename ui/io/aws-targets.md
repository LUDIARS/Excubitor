# AWS の実行先 (`aws-targets`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#aws-targets`。Excubitor 自身の画面でだけ開ける

必須パーツ:

- `aws-target-list`: 計算を動かす先と、時間の上限を見ます。

## 読む

### `aws.target.list`

AWS の実行先。段は `read`。使うパーツ: `aws-target-list`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/aws-compute/router.ts) にだけある。C++ 版の口 (native/src/backend/local_registry.hpp) は、隔離した試験の環境でだけ働き、ふだんは 503 を返す 想定する口: `GET /api/v1/aws-compute/targets`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `credentials.configured` | 真偽 | 必ず |
| `targets[].id` | 文字 | 必ず |
| `targets[].kind` | `ec2` `fargate` | 必ず |
| `targets[].maxRuntimeSeconds` | 整数 | 必ず |
| `targets[].name` | 文字 | 必ず |
| `targets[].orphanPolicy` | `report` `terminate` | 必ず |
| `targets[].region` | 文字 | 必ず |

1 件も無い時: 「実行先はまだありません。」

断り:

- `loopback_required`: Excubitor が動いている PC で開いてください。
- `registry_unavailable`: 実行先の登録を、今は読めません。

## 行う

### `aws.target.delete`

実行先の登録を消す。段は `human`。行う前に確かめる。使うパーツ: `aws-target-list`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/aws-compute/router.ts) にだけある。C++ 版の口 (native/src/backend/local_registry.hpp) は、隔離した試験の環境でだけ働き、ふだんは 503 を返す 想定する口: `DELETE /api/v1/aws-compute/targets/:id`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、64 文字まで | 必須 | `{id}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `target_busy`: 動いているジョブがあるので、変えられません。
- `target_not_found`: この実行先は見つかりません。
- `registry_unavailable`: 実行先の登録を、今は読めません。

## 移る先

`#aws-jobs`、`#aws-target`、`#vault`
