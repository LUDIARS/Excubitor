# まとめて起動 (`launch`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

よく使うサービスを組にして、いっぺんに起動し、止めます。

開く所: `#launch`、メニューにある。Excubitor 自身の画面でだけ開ける

必須パーツ:

- `launch-run`: 保存してある組を起動し、止めます。
- `launch-set-form`: 組に入れるサービスを選びます。
- `launch-plan-list`: 選んだ物が起動できるか、もう動いているかを見ます。

## 読む

### `launch.plan`

まとめて起動する組と、起動できるサービス。段は `read`。使うパーツ: `launch-plan-list`、`launch-run`、`launch-set-form`

今の口: `GET /api/v1/launch/plan`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `profile.auto_launch` | 真偽 | 必ず |
| `profile.selection` | 文字の並び | 必ず |
| `profile.updated_at` | 時刻 (ミリ秒) (空あり) | 必ず |
| `projects[].project_code` | 文字 | 必ず |
| `projects[].services[].code` | 文字 | 必ず |
| `projects[].services[].depends_on` | 文字の並び | 必ず |
| `projects[].services[].disabled` | 真偽 | 必ず |
| `projects[].services[].name` | 文字 (空あり) | 必ず |
| `projects[].services[].runtime` | 文字 | 必ず |
| `projects[].services[].selected` | 真偽 | 必ず |
| `projects[].services[].startable` | 真偽 | 必ず |
| `projects[].services[].state` | 文字 | 必ず |

1 件も無い時: 「サービスは登録していません。」、「組に入れた物はありません。」

### `service.list`

この PC のサービスの一覧。段は `read`。使うパーツ: `launch-set-form`

今の口: `GET /api/v1/services`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `services` | 並び | 必ず |
| `services[].code` | 文字 | 必ず |
| `services[].name` | 文字 | 必ず |

## 行う

### `launch.start`

組のサービスを、順にまとめて起動する。段は `human`。行う前に確かめる。使うパーツ: `launch-run`

今の口: `POST /api/v1/launch/start`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `results[].code` | 文字 | 必ず |
| `results[].message` | 文字 | 必ず |
| `results[].ok` | 真偽 | 必ず |
| `results[].skipped` | 真偽 | 必ず |

断り:

- `invalid_body`: 入れた値の形が違います。

codes が無ければ、保存した組を使う。1 つが失敗しても 200 で、results に訳が入る

### `launch.stop`

組のサービスを、まとめて止める。段は `human`。行う前に確かめる。使うパーツ: `launch-run`

今の口: `POST /api/v1/launch/stop`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `results[].code` | 文字 | 必ず |
| `results[].message` | 文字 | 必ず |
| `results[].ok` | 真偽 | 必ず |
| `results[].skipped` | 真偽 | 必ず |

断り:

- `invalid_body`: 入れた値の形が違います。

codes が無ければ、保存した組を使う

### `launch.save`

まとめて起動する組を保存する。段は `write`。使うパーツ: `launch-set-form`

今の口: `PUT /api/v1/launch/profile`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `selection` | 文字の並び | 必須 | 入力欄「まとめて起動するサービス」 |
| `auto_launch` | 真偽 | 任意 | 入力欄「PC の起動と一緒に起動する」 |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `profile.selection` | 文字の並び | 必ず |

断り:

- `invalid_body`: 入れた値の形が違います。

## 移る先

`#service-unit`
