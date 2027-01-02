# 外に公開している道 (`tunnel`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#tunnel`。Excubitor 自身の画面でだけ開ける

受け取る値 (`#tunnel?名前=値`): `tunnel`

必須パーツ:

- `tunnel-routes`: 外から開ける物を全部見て、要らない公開をやめます。

## 読む

### `tunnel.routes`

Cloudflare Tunnel の公開ルート。段は `read`。使うパーツ: `tunnel-routes`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/cf-tunnel/router.ts) にだけある。道を見分ける id を足す。行き先 (service) は同じ物が並び、hostname は空のことがあるので、どれも目印にならない 想定する口: `GET /api/v1/cf-tunnel/routes`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `tunnel` | 文字、128 文字まで | 任意 | `{$props.tunnel}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `allowed_hostnames` | 文字の並び | 必ず |
| `routes[].access_required` | 真偽 | 必ず |
| `routes[].hostname` | 文字 (空あり) | 必ず |
| `routes[].id` | 文字 | 必ず |
| `routes[].mutable` | 真偽 | 必ず |
| `routes[].path` | 文字 (空あり) | 必ず |
| `routes[].service` | 文字 | 必ず |
| `tunnel.id` | 文字 | 必ず |
| `tunnel.name` | 文字 | 必ず |

1 件も無い時: 「公開している道はありません。」

断り:

- `cf_tunnel_list_failed`: Cloudflare から道を読めませんでした。鍵と Tunnel の名前を確かめてください。

## 行う

### `tunnel.route.delete`

公開ルートを 1 つ消す。段は `human`。行う前に確かめる。使うパーツ: `tunnel-routes`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/cf-tunnel/router.ts) にだけある。 想定する口: `POST /api/v1/cf-tunnel/routes/remove`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `tunnel` | 文字、128 文字まで | 任意 | `{$reads.all.tunnel.id}` |
| `hostname` | 文字、253 文字まで | 必須 | `{hostname}` |
| `path` | 文字、300 文字まで | 任意 | `{path}` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `bad_request`: ホスト名か Tunnel が足りません。
- `cf_tunnel_remove_failed`: 公開の道を消せませんでした。変えてよいホスト名に入っているかを確かめてください。

### `tunnel.dns.delete`

Tunnel を向いた DNS の記録を消す。段は `human`。行う前に確かめる。使うパーツ: `tunnel-routes`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/cf-tunnel/removal-router.ts) にだけある。 想定する口: `POST /api/v1/cf-tunnel/dns/remove`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `tunnel` | 文字、128 文字まで | 任意 | `{$reads.all.tunnel.id}` |
| `hostname` | 文字、253 文字まで | 必須 | `{hostname}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `removed` | 真偽 | 必ず |

断り:

- `bad_request`: ホスト名か Tunnel が足りません。
- `cf_tunnel_dns_remove_failed`: DNS の記録を消せませんでした。変えてよいホスト名に入っているかを確かめてください。

### `tunnel.access.delete`

公開ホスト名の、ログインの守りを消す。段は `human`。行う前に確かめる。使うパーツ: `tunnel-routes`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/cf-tunnel/access-router.ts) にだけある。 想定する口: `POST /api/v1/cf-access/apps/remove`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `service` | 文字、128 文字まで | 任意 | 入力欄「守りの設定も外すサービスのコード」 |
| `hostname` | 文字、253 文字まで | 必須 | `{hostname}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `removed.name` | 文字 | 必ず |

断り:

- `bad_request`: ホスト名か Tunnel が足りません。
- `cf_access_app_remove_failed`: ログインの守りを消せませんでした。このホスト名の守りが無いのかもしれません。

### `tunnel.delete`

Tunnel を消す。段は `human`。行う前に確かめる。使うパーツ: `tunnel-routes`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/cf-tunnel/removal-router.ts) にだけある。 想定する口: `POST /api/v1/cf-tunnel/tunnels/remove`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `confirm` | 文字、128 文字まで | 必須 | 入力欄「確かめのため、Tunnel の名前「{$reads.all.tunnel.name}」を入れる」 |
| `tunnel` | 文字、128 文字まで | 必須 | `{$reads.all.tunnel.id}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `tunnel.name` | 文字 | 必ず |

断り:

- `bad_request`: ホスト名か Tunnel が足りません。
- `cf_tunnel_remove_tunnel_failed`: Tunnel を消せませんでした。名前が違うか、道かつなぎ先が残っています。

## 移る先

`#domains`、`#tunnel`
