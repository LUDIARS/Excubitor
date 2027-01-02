# ホスト鍵を見比べる (`terminal-key`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#terminal-key`

受け取る値 (`#terminal-key?名前=値`): `id`、`host`、`port` (初めは 22)、`network` (初めは private)

必須パーツ:

- `host-key`: つなぐ相手が本物かを、鍵を見比べて確かめます。
- `host-pick`: 番地を変える前に、新しい番地の鍵も読めるようにします。

## 読む

### `terminal.inspect`

接続先のホスト鍵を読む。段は `read`。使うパーツ: `host-key`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/terminal/router.ts) にだけある。画面の番地から受け取る値は文字なので、port は文字でも受けるようにする。今の口は数だけを受ける 想定する口: `POST /api/v1/terminal/inspect`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `host` | 文字、253 文字まで | 必須 | `{$props.host}` |
| `port` | 文字、5 文字まで | 任意 | `{$props.port}` |
| `network` | `private` `external` | 必須 | `{$props.network}` |
| `auth` | `password` `key` | 必須 | `key` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `hostKey` | 文字 | 必ず |

断り:

- `local_terminal_only`: Excubitor が動いている PC の画面から使ってください。
- `terminal_operation_failed`: できませんでした。接続先の様子を確かめてください。
- `invalid_target`: 実行先の設定の書き方が違います。
- `terminal_busy`: ほかの接続が 4 つ動いています。終わるまで待ってください。
- `not_lan_or_vpn`: 社内と VPN の中のアドレスではありません。外のサーバーは「外」を選んでください。
- `external_requires_key`: 外のサーバーには、SSH の鍵が要ります。
- `host_key_probe_failed`: 相手のホスト鍵を読めませんでした。名前とポートを確かめてください。
- `dns_failed`: この名前のサーバーが見つかりません。

## 移る先

`#terminal-edit`、`#terminal-key`
