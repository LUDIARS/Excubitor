# 毎朝の更新 (`daily-update`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#daily-update`。Excubitor 自身の画面でだけ開ける

必須パーツ:

- `daily-runs`: ゆうべの更新がうまくいったかを見ます。
- `daily-settings`: する時刻を決めるか、止めます。

## 読む

### `daily.read`

毎朝の更新の設定と履歴。段は `read`。使うパーツ: `daily-runs`、`daily-settings`

今の口: `GET /api/v1/daily-update`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `runs[].events[].detail` | 文字 | 必ず |
| `runs[].events[].repository` | 文字 | 必ず |
| `runs[].events[].status` | 文字 | 必ず |
| `runs[].id` | 文字 | 必ず |
| `runs[].notification` | 文字 (空あり) | 必ず |
| `runs[].recoveryPending` | 真偽 | 必ず |
| `runs[].startedAt` | ISO 8601 の時刻 | 必ず |
| `runs[].status` | `running` `succeeded` `failed` | 必ず |
| `settings.enabled` | 真偽 | 必ず |
| `settings.time` | 文字 | 必ず |
| `settings.timezone` | 文字 | 必ず |

1 件も無い時: 「まだ一度も動いていません。」、「記録はありません。」

断り:

- `observation_unavailable`: 記録を読めませんでした。

## 行う

### `daily.recover`

失敗した更新を、前の版に戻し直す。段は `human`。行う前に確かめる。使うパーツ: `daily-runs`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/update/daily/router.ts) にだけある。C++ 版には処理 (daily_save.cpp) があるが、口が無い 想定する口: `POST /api/v1/daily-update/runs/:id/recover`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、128 文字まで | 必須 | `{id}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `recovery_unavailable_or_busy`: 今は戻し直せません。ほかの操作が終わってから、もう一度試してください。

### `daily.save`

毎朝の更新の設定を変える。段は `human`。行う前に確かめる。使うパーツ: `daily-settings`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/update/daily/router.ts) にだけある。C++ 版にあるのは、HTML を返すフォームの口 (POST /ui/daily/save、web_ui.hpp) だけ 想定する口: `PUT /api/v1/daily-update`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `enabled` | 真偽 | 必須 | 入力欄「毎朝の更新をする」 |
| `time` | 文字、5 文字まで | 必須 | 入力欄「始める時刻」 |
| `timezone` | 文字、100 文字まで | 必須 | 入力欄「時間帯」 |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `invalid_settings`: 時刻か時間帯の書き方が違います。
- `recovery_requires_attention`: 前に失敗したサービスを直すまで、毎朝の更新は始められません。

## 移る先

`#notifications`
