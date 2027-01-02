# ポート (`ports`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#ports`

必須パーツ:

- `port-list`: どのサービスがどのポートを使うかを調べます。
- `port-conflicts`: 取り合いになっているポートを見つけます。

## 読む

### `port.report`

ポートの割り当てと、使っているプロセス。段は `read`。使うパーツ: `port-conflicts`、`port-list`

今の口: `GET /api/v1/ports`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `declaredConflicts` | 並び | 必ず |
| `declaredConflicts[].codes` | 文字の並び | 必ず |
| `declaredConflicts[].port` | 整数 | 必ず |
| `listeners[].pids` | 整数の並び | 必ず |
| `listeners[].port` | 整数 | 必ず |
| `listeners[].processNames` | 文字の並び | 必ず |
| `services[].code` | 文字 | 必ず |
| `services[].conflict` | 真偽 | 必ず |
| `services[].listening` | 真偽 | 必ず |
| `services[].name` | 文字 | 必ず |
| `services[].pids` | 整数の並び | 必ず |
| `services[].port` | 整数 | 必ず |
| `services[].processNames` | 文字の並び | 必ず |
| `services[].role` | 文字 | 必ず |
| `services[].state` | 文字 | 必ず |

1 件も無い時: 「ポートの取り合いはありません。」、「ポートを持つサービスはありません。」、「ありません。」
