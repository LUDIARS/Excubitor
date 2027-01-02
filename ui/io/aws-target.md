# AWS の実行先の設定 (`aws-target`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#aws-target`。Excubitor 自身の画面でだけ開ける

受け取る値 (`#aws-target?名前=値`): `id`、`kind`

必須パーツ:

- `aws-target-form`: 計算を動かす先を足すか、直します。

## 読む

### `aws.target.read-text`

実行先 1 つの設定を、文で読む。段は `read`。使うパーツ: `aws-target-form`

**Excubitor (C++) に、まだ口が無い。** 実行先の設定は種類ごとに違う入れ子の組で、画面のフォームは文字しか送れない。文で読み書きする口が要る。id が無ければ、kind のひな形を返す (ひな形は、今は画面の frontend/src/aws-compute/TargetSettings.tsx が持つ) 想定する口: `GET /api/v1/aws-compute/targets/:id/text`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、64 文字まで | 任意 | `{$props.id}` |
| `kind` | `ec2` `fargate` | 任意 | `{$props.kind}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `name` | 文字 (空あり) | 必ず |
| `text` | 文字 | 必ず |

断り:

- `target_not_found`: この実行先は見つかりません。

## 行う

### `aws.target.save-text`

実行先の設定を、文で保存する。段は `human`。行う前に確かめる。使うパーツ: `aws-target-form`

**Excubitor (C++) に、まだ口が無い。** 上と同じ。今の口は Node 版 (src/aws-compute/router.ts) の PUT /targets/:id で、組のまま受ける。新しく足す時に同じ ID があれば断る事 (target_exists) も、今は画面がしている 想定する口: `PUT /api/v1/aws-compute/targets/:id/text`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `text` | 文字、65536 文字まで | 必須 | 入力欄「設定 (JSON)」 |
| `id` | 文字、64 文字まで | 任意 | `{$props.id}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `target.name` | 文字 | 必ず |

断り:

- `invalid_target`: 実行先の設定の書き方が違います。
- `target_id_mismatch`: 登録済みの実行先の ID は変えられません。
- `target_limit`: 実行先は、これ以上足せません。
- `target_busy`: 動いているジョブがあるので、変えられません。
- `target_exists`: 同じ ID の実行先が、もうあります。

## 移る先

`#aws-targets`
