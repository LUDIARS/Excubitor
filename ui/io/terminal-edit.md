# 接続先を直す (`terminal-edit`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#terminal-edit`。Excubitor 自身の画面でだけ開ける

受け取る値 (`#terminal-edit?名前=値`): `id`

必須パーツ:

- `terminal-form`: サーバーの番地が変わった時に直します。

## 読む

### `terminal.list`

SSH の接続先。段は `read`。使うパーツ: `terminal-form`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/terminal/router.ts) にだけある。 想定する口: `GET /api/v1/terminal/profiles`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `profiles[].auth` | `password` `key` | 必ず |
| `profiles[].host` | 文字 | 必ず |
| `profiles[].hostKey` | 文字 | 必ず |
| `profiles[].id` | 文字 | 必ず |
| `profiles[].network` | `private` `external` | 必ず |
| `profiles[].port` | 整数 | 必ず |
| `profiles[].serverName` | 文字 | 必ず |

1 件も無い時: 「この接続先は見つかりません。」

断り:

- `local_terminal_only`: Excubitor が動いている PC の画面から使ってください。
- `terminal_operation_failed`: できませんでした。接続先の様子を確かめてください。

## 行う

### `terminal.save`

接続先を変える。段は `human`。行う前に確かめる。使うパーツ: `terminal-form`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/terminal/router.ts) にだけある。今の口は profile という組の中に入れて送る。ログイン名、パスワード、鍵も同じ口で受けるが、この画面からは送らない 想定する口: `PUT /api/v1/terminal/profiles/:id`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `serverName` | 文字、100 文字まで | 必須 | 入力欄「名前」 |
| `host` | 文字、253 文字まで | 必須 | 入力欄「ホスト名か IP アドレス」 |
| `port` | 整数 | 必須 | 入力欄「ポート」 |
| `network` | `private` `external` | 必須 | 入力欄「つなぐ範囲」 |
| `auth` | `password` `key` | 必須 | 入力欄「入り方」 |
| `hostKey` | 文字、60 文字まで | 必須 | 入力欄「見比べたホスト鍵」 |
| `id` | 文字、64 文字まで | 必須 | `{id}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `local_terminal_only`: Excubitor が動いている PC の画面から使ってください。
- `terminal_operation_failed`: できませんでした。接続先の様子を確かめてください。
- `invalid_profile`: 接続先の書き方が違います。外のサーバーには、SSH の鍵が要ります。
- `not_lan_or_vpn`: 社内と VPN の中のアドレスではありません。外のサーバーは「外」を選んでください。
- `external_requires_key`: 外のサーバーには、SSH の鍵が要ります。
- `dns_failed`: この名前のサーバーが見つかりません。

## 移る先

`#terminal`、`#terminal-key`、`/#terminal`
