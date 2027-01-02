# サーバーへの接続 (`terminal`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#terminal`。Excubitor 自身の画面でだけ開ける

必須パーツ:

- `terminal-run`: 登録したサーバーで、コマンドを 1 回ずつ動かします。
- `terminal-list`: どのサーバーにつなげるかを見ます。

## 読む

### `terminal.list`

SSH の接続先。段は `read`。使うパーツ: `terminal-list`、`terminal-run`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/terminal/router.ts) にだけある。 想定する口: `GET /api/v1/terminal/profiles`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `profiles` | 並び | 必ず |
| `profiles[].auth` | `password` `key` | 必ず |
| `profiles[].host` | 文字 | 必ず |
| `profiles[].id` | 文字 | 必ず |
| `profiles[].network` | `private` `external` | 必ず |
| `profiles[].port` | 整数 | 必ず |
| `profiles[].serverName` | 文字 | 必ず |

1 件も無い時: 「接続先はまだありません。」

断り:

- `local_terminal_only`: Excubitor が動いている PC の画面から使ってください。
- `terminal_operation_failed`: できませんでした。接続先の様子を確かめてください。

## 行う

### `terminal.run`

接続先でコマンドを 1 回動かす。段は `human`。行う前に確かめる。使うパーツ: `terminal-run`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/terminal/router.ts) にだけある。 想定する口: `POST /api/v1/terminal/profiles/:id/exec`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、64 文字まで | 必須 | 入力欄「接続先」 |
| `command` | 文字、16384 文字まで | 必須 | 入力欄「コマンド」 |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `exitCode` | 整数 (空あり) | 必ず |
| `signal` | 文字 (空あり) | 必ず |
| `stderr` | 文字 | 必ず |
| `stdout` | 文字 | 必ず |

断り:

- `local_terminal_only`: Excubitor が動いている PC の画面から使ってください。
- `terminal_operation_failed`: できませんでした。接続先の様子を確かめてください。
- `profile_not_found`: この接続先は、もうありません。
- `invalid_command`: コマンドが空か、長すぎます。
- `terminal_busy`: ほかの接続が 4 つ動いています。終わるまで待ってください。
- `username_missing`: ログイン名が登録されていません。
- `password_missing`: パスワードが登録されていません。
- `private_key_missing`: SSH の鍵が登録されていません。
- `not_lan_or_vpn`: 社内と VPN の中のアドレスではありません。外のサーバーは「外」を選んでください。
- `external_requires_key`: 外のサーバーには、SSH の鍵が要ります。
- `dns_failed`: この名前のサーバーが見つかりません。
- `host_key_changed`: 相手のホスト鍵が、登録した時と違います。なりすましかもしれないので、管理者に確かめてください。
- `ssh_connection_failed`: つなげないか、入れませんでした。登録した情報を確かめてください。
- `command_timeout`: 時間切れでつなぎを切りました。相手では動き続けているかもしれません。もう一度動かす前に確かめてください。
- `output_limit`: 出力が多すぎて、つなぎを切りました。もう一度動かす前に、相手の様子を確かめてください。

### `terminal.delete`

接続先と、そのログインの情報を消す。段は `human`。行う前に確かめる。使うパーツ: `terminal-list`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/terminal/router.ts) にだけある。 想定する口: `DELETE /api/v1/terminal/profiles/:id`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、64 文字まで | 必須 | `{id}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `local_terminal_only`: Excubitor が動いている PC の画面から使ってください。
- `terminal_operation_failed`: できませんでした。接続先の様子を確かめてください。
- `profile_not_found`: この接続先は、もうありません。

### `terminal.import`

前に Vault に入れたログインの情報を取り込む。段は `human`。行う前に確かめる。使うパーツ: `terminal-list`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/terminal/router.ts) にだけある。 想定する口: `POST /api/v1/terminal/profiles/:id/import-vault`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `id` | 文字、64 文字まで | 必須 | `{id}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `imported` | 整数 | 必ず |
| `preserved` | 整数 | 必ず |

断り:

- `local_terminal_only`: Excubitor が動いている PC の画面から使ってください。
- `terminal_operation_failed`: できませんでした。接続先の様子を確かめてください。
- `profile_not_found`: この接続先は、もうありません。

## 移る先

`#terminal-edit`、`/#terminal`
