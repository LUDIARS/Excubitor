# 知らせ (`notifications`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#notifications`。Excubitor 自身の画面でだけ開ける

必須パーツ:

- `notify-down`: サービスが止まった時に、気づけるようにします。
- `notify-packages`: 使っている部品の弱点の報告を、別の場所に送ります。

## 読む

### `config.notifications.read`

Discord への知らせの設定。段は `read`。使うパーツ: `notify-down`、`notify-packages`

今の口: `GET /api/v1/config/notifications`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `discord.configured` | 真偽 | 必ず |
| `discord.downtime_threshold_sec` | 整数 | 必ず |
| `discord.enabled` | 真偽 | 必ず |
| `discord.notify_recovery` | 真偽 | 必ず |
| `discord.peer_alerts` | 真偽 | 必ず |
| `discord.source` | `env` `config` `unset` | 必ず |
| `discord.storePath` | 文字 | 必ず |
| `package_audit_discord.configured` | 真偽 | 必ず |
| `package_audit_discord.enabled` | 真偽 | 必ず |
| `package_audit_discord.source` | `env` `config` `unset` | 必ず |
| `package_audit_discord.storePath` | 文字 | 必ず |

送り先の URL は返さない

## 行う

### `config.discord.save`

止まった時の知らせ方を変える。段は `write`。使うパーツ: `notify-down`

今の口: `PUT /api/v1/config/notifications/discord`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `enabled` | 真偽 | 必須 | 入力欄「止まったら知らせる」 |
| `downtime_threshold_sec` | 整数 | 任意 | 入力欄「何秒止まったら知らせるか」 |
| `notify_recovery` | 真偽 | 任意 | 入力欄「直った時も知らせる」 |
| `peer_alerts` | 真偽 | 任意 | 入力欄「本社として、ほかの拠点の事も知らせる」 |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `invalid_body`: 入れた値の形が違います。
- `invalid_discord_webhook`: 送り先が登録されていないので、知らせを始められません。
- `config_save_failed`: 設定のファイルに書けませんでした。

送り先の URL (webhook_url) も受けるが、秘密なので、この画面からは送らない

### `config.discord.test`

止まった時の知らせを試しに送る。段は `human`。行う前に確かめる。使うパーツ: `notify-down`

今の口: `POST /api/v1/config/notifications/discord/test`

渡す物は無い。

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `notifications_disabled`: 知らせを止めているので、送れません。
- `webhook_test_failed`: Discord に送れませんでした。送り先を確かめてください。

### `config.package-audit.save`

部品の更新と弱点の報告を送るかを変える。段は `write`。使うパーツ: `notify-packages`

今の口: `PUT /api/v1/config/notifications/package-audit/discord`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `enabled` | 真偽 | 必須 | 入力欄「毎日の報告を送る」 |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `invalid_body`: 入れた値の形が違います。
- `invalid_discord_webhook`: 送り先が登録されていないので、知らせを始められません。
- `config_save_failed`: 設定のファイルに書けませんでした。

送り先の URL (webhook_url) も受けるが、秘密なので、この画面からは送らない

### `config.package-audit.test`

部品の報告を試しに送る。段は `human`。行う前に確かめる。使うパーツ: `notify-packages`

今の口: `POST /api/v1/config/notifications/package-audit/discord/test`

渡す物は無い。

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `notifications_disabled`: 知らせを止めているので、送れません。
- `webhook_test_failed`: Discord に送れませんでした。送り先を確かめてください。

## 移る先

`/#config`
