# ドメインと公開ホスト名 (`domains`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#domains`。Excubitor 自身の画面でだけ開ける

必須パーツ:

- `domain-root`: サービスの番地の後ろに付くドメインを決めます。
- `tunnel-allow`: 外に公開する道のうち、変えてよい物を限ります。

## 読む

### `config.read`

ドメインの基準と、変えてよい公開ホスト名。段は `read`。使うパーツ: `domain-root`、`tunnel-allow`

今の口: `GET /api/v1/config`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `cf_tunnel.allowed_hostnames` | 文字の並び | 必ず |
| `cf_tunnel.allowed_hostnames_source` | `env` `config` `unset` | 必ず |
| `cf_tunnel.direct_env_credentials` | 真偽 | 必ず |
| `cf_tunnel.storePath` | 文字 | 必ず |
| `cf_tunnel.stored.allowed_hostnames` | 文字の並び | 必ず |
| `domain_root.source` | `env` `config` `unset` | 必ず |
| `domain_root.storePath` | 文字 | 必ず |
| `domain_root.value` | 文字 | 必ず |

## 行う

### `config.domain-root.save`

ドメインの基準を変える。段は `human`。行う前に確かめる。使うパーツ: `domain-root`

今の口: `PUT /api/v1/config/domain-root`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `domain_root` | 文字 | 必須 | 入力欄「ドメイン」 |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `message` | 文字 | 無い時がある |
| `warning` | 文字 | 無い時がある |

断り:

- `invalid_body`: 入れた値の形が違います。
- `invalid_domain_root`: ドメインの書き方が違います。
- `config_save_failed`: 設定のファイルに書けませんでした。

### `config.cf-tunnel.save`

変えてよい公開ホスト名を置き換える。段は `human`。行う前に確かめる。使うパーツ: `tunnel-allow`

今の口: `PUT /api/v1/config/cf-tunnel`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `allowed_hostnames` | 文字の並び | 任意 | 入力欄「変えてよいホスト名」 |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `invalid_body`: 入れた値の形が違います。
- `invalid_cf_tunnel_settings`: ホスト名の書き方が違います。https:// や / は付けません。
- `config_save_failed`: 設定のファイルに書けませんでした。

### `config.cf-tunnel.add`

変えてよい公開ホスト名を 1 つ足す。段は `human`。行う前に確かめる。使うパーツ: `tunnel-allow`

**Excubitor (C++) に、まだ口が無い。** 今の口は全部の並びを置き換える形で、画面のフォームは新しい名前を並びに足せない 想定する口: `POST /api/v1/config/cf-tunnel/hostnames`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `hostname` | 文字、253 文字まで | 必須 | 入力欄「ホスト名」 |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `invalid_body`: 入れた値の形が違います。
- `invalid_cf_tunnel_settings`: ホスト名の書き方が違います。https:// や / は付けません。
- `config_save_failed`: 設定のファイルに書けませんでした。

## 移る先

`#tunnel`、`#vault`
