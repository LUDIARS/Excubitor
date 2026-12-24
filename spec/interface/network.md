---
title: 通信監視と DNS フィルタ の API
type: interface
service: excubitor
domain: network-watch
status: draft
---

# 通信監視と DNS フィルタ の API

通信先の観測、ファイアウォールの遮断、DNS フィルタの状態と規則を扱う。
業務の意味は [network-watch.md](../feature/network-watch.md) と [dns-filter.md](../feature/dns-filter.md) に置く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f (2026-12-25、コードを読んだだけで、動かしていない)

## この文書で共通のこと

- 全部が `単発`。自分のメモリと、1 MiB までの小さいファイルだけを使う。tshark、上流の DNS、ファイアウォールを待つ API は無い。
- 時刻は ISO 8601 (UTC) の文字列。`null` は「まだ無い」を示す。
- 拒否の本文は `{"error": 文}`。`error` は日本語か英語の文で、機械が読む符号ではない。
- `limit` に合わない値 (整数でない、範囲の外) は、丸めずに 400 で拒否する。
- 登録者は `x-excubitor-actor` の先頭 100 文字。

登録したもの (遮断、規則) は次の形で返す。以下では Entry と書く。

| 項目 | 型 | 内容 |
|---|---|---|
| `id` | UUID | 登録ごとに作る |
| `kind` | `address` か `program` | 遮断だけ |
| `value` / `domain` | 文字列 | 遮断は `value`、規則は `domain`。正規化した後の値 |
| `reason` | 文字列 | 1〜200 文字 |
| `created_by` | 文字列 | 登録者 |
| `created_at` | 時刻 | |
| `expires_at` | 時刻か `null` | `null` は期限なし。規則だけ |

登録と解除の失敗は、遮断と規則で共通である。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `JSON の本文が要る` | 0 | 本文が JSON でない | 要求を直す |
| 400 | `<項目>: <理由>` を `; ` でつないだ文 | 0 | 型、必須、長さに合わない。知らない項目がある | 要求を直す |
| 400 | `ttl_minutes は 1〜<上限> の整数` | 0 | 期限が設定の上限を超える | 短くする |
| 400 | `id は UUID` | 0 | `:id` が小文字の UUID でない | 一覧の `id` を使う |
| 404 | `その遮断は無い` / `その規則は無い` | 0 | 解除の対象が無い。期限切れで外れた後も同じ | 一覧を読み直す |
| 409 | `同じ…が期限内にある`。`existing` に今の Entry | 0 | 同じ値が登録済み。期限は延びない | `existing` を使う |
| 409 | `遮断は <上限> 件まで` / `規則は <上限> 件まで` | 0 | 件数の上限 | 要らないものを解除する |
| 503 | 理由の文 | 0。書けなかったときだけ 1 | 機能が無効、設定が不正、置き場所のファイルを読めないか書けない | 理由を直す。書けなかった変更は残らない |

登録と解除の状態は次のとおり。Ø は登録が無いことを示す。

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| Ø | 登録。入力と件数が合う | 一時ファイルに書いて差し替える | 登録済み | 201 | 応答を失ったら同じ要求を出す。409 の `existing` で確かめる |
| 登録済み | 同じ値の登録 | 無し | 変更なし | 409 | 不要 |
| 登録済み | 解除 | ファイルから消す | Ø | 200 で、消した Entry | 二度目は 404。消えているので成功とみなしてよい |
| 登録済み | `expires_at` を過ぎる | 遮断は 30 秒、規則は 5 秒ごとの確認で消す | Ø | - | 出し直す |

## netwatch.status.read

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、通信監視が動いているかと、観測の件数を見る |
| 口 | `GET /api/v1/netwatch/status` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない |

要求: 無し

成功の `data`:

| 項目 | 型 | 内容 |
|---|---|---|
| `state` | `disabled`、`starting`、`running`、`backoff`、`failed` | キャプチャの状態 |
| `reason` | 文字列か `null` | 止まっている理由 |
| `pid`、`started_at` | 整数、時刻。どちらも `null` があり得る | tshark の番号と開始時刻 |
| `stderr_tail` | 文字列の配列 | tshark の標準エラーの末尾 |
| `home_country` | 文字列か `null` | 設定を一度読むまで `null` |
| `public_observed`、`public_without_country`、`unparsed_lines` | 整数 | 起動からの累計 |
| `destinations` | `foreign`、`domestic`、`unknown`、`local` の件数 | 今覚えている通信先 |
| `suspicious`、`service_destinations` | 整数 | 怪しい通信先の数、サービスだけが使う通信先の数 |
| `attribution` | `state` (`off`、`running`、`failed`、`unsupported`)、`reason`、`last_refresh_at`、`attributed`、`expired`、`pending` | 送信元プロセスの突き合わせ |

固有のエラーは無い。監視が止まっていても 200 で答える。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 監視を設定していない拠点 | 200。`state` は `disabled`、`reason` に理由 |
| tshark が落ちた直後 | 200。`state` は `backoff` |

## netwatch.destination.list

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、通信先と送信元を新しい順に見る |
| 口 | `GET /api/v1/netwatch/destinations` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない |

要求 (query):

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `locality` | 文字列 | 任意 | `foreign`、`domestic`、`unknown`、`local` |
| `limit` | 整数 | 任意 | 1〜5000。既定 200 |
| `suspicious` | 真偽 | 任意 | `true` か `false`。`true` で怪しいものだけ |
| `include_services` | 真偽 | 任意 | 既定は `false`。`false` ではサービスだけの通信を外す |

成功の `data`: `total` は条件に合う全件数で、`limit` を超えることがある。`destinations` の 1 件は次の形。

| 項目 | 型 | 内容 |
|---|---|---|
| `remote`、`scope`、`country`、`locality` | 文字列。`country` は `null` があり得る | 相手のアドレスと分類。`scope` は `public`、`private`、`loopback`、`link-local`、`multicast`、`unspecified` |
| `domains`、`ports`、`kinds` | 配列。新しい順 | `kinds` は `dns`、`tls`、`quic`、`http`、`syn` |
| `first_seen_at`、`last_seen_at`、`packets` | 時刻、時刻、整数 | |
| `owners` | `{pid, name, service}` の配列 | `name` と `service` は `null` があり得る |
| `services` | 文字列の配列 | サービスだけが使っているときの、そのコード |
| `suspicious_reasons` | `direct-ip`、`unusual-port` の配列 | 空なら怪しくない |

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `locality must be one of …`、`limit must be an integer between 1 and 5000`、`<項目> must be true or false` | 0 | query が値域に合わない | 要求を直す |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| `limit=1` で 10 件ある | `total` は 10、`destinations` は 1 件 |
| `locality=` (空) | 400 |

## netwatch.block.list

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、遮断の一覧と、ファイアウォールへの反映を見る |
| 口 | `GET /api/v1/netwatch/blocks` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない |

要求: 無し

成功の `data`:

| 項目 | 型 | 内容 |
|---|---|---|
| `state` | `ok`、`disabled`、`failed` | `disabled` は使えない拠点、`failed` は遮断ファイルを読めない |
| `reason` | 文字列か `null` | |
| `sync` | `{state, reason, synced_at}` か `null` | 同期タスクの状態。`ok`、`missing`、`stale` (3 分より古い)、`error` |
| `blocks` | Entry の配列 | `enforcement` (`pending`、`applied`、`rejected`) と `enforcement_reason` が付く。期限切れは出さない |

固有のエラーは無い。使えない拠点でも 200 で `disabled` を返す。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 登録した直後 | その遮断の `enforcement` は `pending` |
| 同期タスクが入っていない | `sync.state` は `missing` |

## netwatch.block.add

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、外向きの通信をアドレスかプログラムで止める |
| 口 | `POST /api/v1/netwatch/blocks` |
| 認証と認可 | 共通 |
| 副作用 | あり。遮断ファイルに書く。ファイアウォールへの反映は、別の同期タスクが後で行う |
| 使う相手 | 見つからない |

要求。知らない項目は 400:

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `kind` | 文字列 | 必須 | `address` か `program` |
| `value` | 文字列 | 必須 | 1〜512 文字。`address` は IP か CIDR (IPv4 は /8 以上、IPv6 は /32 以上)。`program` はドライブ文字で始まる 260 文字以内の絶対パスで、`.exe` で終わる |
| `reason` | 文字列 | 必須 | 前後の空白を除いて 1〜200 文字 |
| `ttl_minutes` | 整数 | 任意 | 1〜設定 `max_ttl_min` (既定 10080)。省くと `default_ttl_min` (既定 60) |

成功: 201。`block` に Entry (反映の状態は付かない)。件数の上限は設定 `max_entries` (既定 256)。

固有のエラー (ほかは共通の表):

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | 理由の文 | 0 | アドレスかパスとして読めない、範囲が広すぎる、守る範囲・守るプログラム・Excubitor 自身のプログラムに当たる | 対象を直す |

状態は、共通の表に従う。201 は「登録した」ことだけを示す。止まったことは `netwatch.block.list` の `enforcement` で確かめる。

| 入力・状況 | 期待結果 |
|---|---|
| `kind=address`、LAN の範囲 | 400。登録されない |
| 同じアドレスをもう一度 | 409。`existing` に今の遮断 |
| Windows 以外の拠点 | 503 |

## netwatch.block.remove

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、遮断を期限より早く外す |
| 口 | `DELETE /api/v1/netwatch/blocks/:id` |
| 認証と認可 | 共通。DELETE でも `content-type: application/json` が要る |
| 副作用 | あり。遮断ファイルから消す。ルールが消えるのは次の同期 |
| 使う相手 | 見つからない |

要求: path の `id` (小文字の UUID)。本文は読まない。
成功の `data`: `block` に、消した Entry。

固有のエラーは無い (共通の表)。状態は、共通の表に従う。

| 入力・状況 | 期待結果 |
|---|---|
| 登録済みの `id` | 200。一覧から消える |
| 二度目の解除 | 404 |

## dns-filter.status.read

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、PC の DNS を切り替える前に待ち受けを確かめ、件数を見る |
| 口 | `GET /api/v1/dns-filter/status` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない (切り替えの手順では人が読む) |

要求: 無し

成功の `data`:

| 項目 | 型 | 内容 |
|---|---|---|
| `state` | `off`、`starting`、`running`、`failed` | 待ち受けの状態 |
| `reason`、`config_error` | 文字列か `null` | `config_error` は、動いたまま新しい設定が不正なとき |
| `listen` | 文字列の配列 | 待ち受けるアドレスと port |
| `upstream` | 文字列か `null` | 上流 |
| `counters` | `total`、`allowed`、`blocked`、`failed`、`refused`、`malformed` | 起動からの累計 |
| `in_flight` | 整数 | 中継中の数 |
| `rules` | `api`、`config`、`doh`、`allowed` の件数 | |

固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 待ち受けの port がほかで使われている | 200。`state` は `failed`、`reason` に理由 |
| 動いたまま設定を壊した | 200。`state` は `running` のまま、`config_error` に理由 |

## dns-filter.query.list

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、直近の問い合わせと判定を見る |
| 口 | `GET /api/v1/dns-filter/queries` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない |

要求 (query): `limit` (整数、任意、1〜1000、既定 100)、`action` (任意、`allowed`、`blocked`、`failed`)、
`name` (任意、部分一致。小文字にして比べる)。

成功の `data`: `queries` に、新しい順の配列。履歴はメモリにだけあり、再起動で消える。

| 項目 | 型 | 内容 |
|---|---|---|
| `at`、`client`、`transport` | 時刻、文字列、`udp` か `tcp` | |
| `name`、`type` | 文字列 | 問い合わせた名前と型 |
| `action` | `allowed`、`blocked`、`failed` | |
| `rule`、`source` | 文字列か `null` | 当たった規則と、その出所 (`allowlist`、`api`、`config`、`doh`) |
| `rcode`、`detail`、`elapsed_ms` | 整数、文字列か `null`、整数 | `detail` は失敗の理由 |

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `limit は 1〜1000`、`action は allowed / blocked / failed` | 0 | query が値域に合わない | 要求を直す |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| `action=blocked&limit=10` | 止めた問い合わせだけを、最大 10 件 |
| 許した範囲の外からの問い合わせ | 一覧に出ない。`counters.refused` にだけ数える |

## dns-filter.rule.list

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、API で足した拒否の規則を見る |
| 口 | `GET /api/v1/dns-filter/rules` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない |

要求: 無し
成功の `data`: `state` (`ok`、`disabled`、`failed`)、`reason` (文字列か `null`)、`rules` (Entry の配列)。
設定ファイルの規則と、既知の DoH の規則は含まない。

固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 規則ファイルが壊れている | 200。`state` は `failed`、`rules` は空 |

## dns-filter.rule.add

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、ドメインとその配下の名前解決を止める |
| 口 | `POST /api/v1/dns-filter/rules` |
| 認証と認可 | 共通 |
| 副作用 | あり。規則ファイルに書く。次の問い合わせから効く |
| 使う相手 | 見つからない |

要求。知らない項目は 400:

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `domain` | 文字列 | 必須 | 1〜260 文字。小文字にし、先頭の `*.` と末尾の `.` を除いて、253 文字以内。英数字、`-`、`_` のラベル (63 文字以内) を `.` でつなぐ |
| `reason` | 文字列 | 必須 | 前後の空白を除いて 1〜200 文字 |
| `ttl_minutes` | 整数 | 任意 | 1〜設定 `max_ttl_min` (既定 525600)。省くと期限なし |

成功: 201。`rule` に Entry。件数の上限は設定 `max_rules` (既定 1000)。

固有のエラー (ほかは共通の表):

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | 理由の文 | 0 | ドメインとして読めない | `xn--` の形などに直す |
| 409 | `許可の一覧 (dns_filter.allowed_domains) の … に当たるので効かない` | 0 | 許可の一覧が優先する。`existing` は付かない | 許可の一覧を直す |

状態は、共通の表に従う。

| 入力・状況 | 期待結果 |
|---|---|
| `*.Example.com.` | 201。`domain` は `example.com` |
| 許可の一覧にある名前の配下 | 409。登録されない |

## dns-filter.rule.remove

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、規則を外して名前解決を戻す |
| 口 | `DELETE /api/v1/dns-filter/rules/:id` |
| 認証と認可 | 共通。DELETE でも `content-type: application/json` が要る |
| 副作用 | あり。規則ファイルから消す。次の問い合わせから効く |
| 使う相手 | 見つからない |

要求: path の `id` (小文字の UUID)。本文は読まない。
成功の `data`: `rule` に、消した Entry。

固有のエラーは無い (共通の表)。状態は、共通の表に従う。

| 入力・状況 | 期待結果 |
|---|---|
| 登録済みの `id` | 200。その名前は、ほかの規則に当たらなければ中継される |
| 無い `id` | 404 |
