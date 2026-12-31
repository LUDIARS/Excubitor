---
title: Vault の API
type: interface
service: excubitor
domain: secrets
status: draft
---

# Vault の API

環境変数の Vault を管理する `/api/v1/vault/*`。区分、共有とプロジェクトの重ね方、拠点の上書きと控えの意味は [Vault](../feature/vault.md) に置く。
サービスが自分の値を受け取る口は [secrets.md](secrets.md) にある。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f (2026-12-25、コードを読んだだけで、動かしていない)

## この文書で共通のこと

- **`secret` の値は、入れるだけで、この文書のどの応答にも出さない。** 値を読めるのは `shared` だけとする。
- 値をログ、エラー文、画面の URL に入れない。ログに残すのは、名前、区分、操作だけとする。
- `name` は `[A-Za-z_][A-Za-z0-9_]*`、128 文字まで。`__proto__` は使えない。
- `code` は英数字で始まり、英数字、`_`、`.`、`-` の 128 文字まで。カタログにあるかは確かめない。
- 「`?project=` 可」の口は、`project` に登録済みのプロジェクトの ID を渡すと、そのプロジェクトの Vault を対象にする。省くと共有の Vault。
- 変更は全体の置き換えで、同じ要求は何度送ってもよい。`vault.json` は 64MiB までしか読めない。
- 成功の `data` は、書いていなければ `ok:true` だけ。
- `DELETE` も、本文が無くても `content-type: application/json` が要る。無ければ共通の 415 になる。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_body` | 不可 | 本文が合わない。詳しい説明は返さない | 要求を直す |
| 400 | `invalid_name` | 不可 | `name` の形が違う | 名前を直す |
| 400 | `invalid_project` | 不可 | 登録していない `project` | `vault.read` で確かめる |
| 500 | `internal_server_error` | 条件による | `vault.json` か鍵を読めない、別のプロセスの書き込みと 10 回続けて重なった | 重なりなら送り直す |

## vault.read

| 項目 | 内容 |
|---|---|
| 目的 | 環境変数の画面が、名前、区分、紐付け、取得元を読む。値は含まない |
| 口 | `GET /api/v1/vault` |
| 副作用 | なし |
| 使う相手 | `browser` |

要求: 無し。成功の `data`:

| 項目 | 型 | 内容 |
|---|---|---|
| `keystore` | 文字列 | `dpapi` か `file` |
| `source_peer_id` | 文字列か null | 値を受け取る本社のピア。null なら自分が本社 |
| `entries` | 配列 | `{name, updated_at:整数 (ms), used_by:文字列[], visibility:"secret"か"shared"}`。名前の順 |
| `bindings` | object | `code` ごとに `{name, present:真偽}[]` |
| `overrides` | object | `bindings` と同じ形 |
| `cached_services` | 配列 | `{code, fetched_at:整数 (ms)}`。本社から受け取った控え |
| `projects` | 配列 | `{id, name, entries, bindings}`。中の二つは上と同じ形 |

固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 紐付けた名前の値を消した後 | その名前は `present:false` で残る |

## vault.project.update

| 項目 | 内容 |
|---|---|
| 目的 | プロジェクトの Vault を登録するか、表示名を変える |
| 口 | `PUT /api/v1/vault/projects/:id` |
| 副作用 | あり。プロジェクトの一覧に書く |
| 使う相手 | `browser` |

要求: `id` は空白だけでない 128 文字まで。`name:文字列` 必須、前後の空白を除いて 1〜128 文字。
消す口は無い。固有のエラーは無い。

| 入力・状況 | 期待結果 |
|---|---|
| 新しい `id` | 200。空の Vault として使える |
| 同じ `id` と違う `name` | 200。名前だけ変わり、値と紐付けは残る |

## vault.source.update

| 項目 | 内容 |
|---|---|
| 目的 | 拠点が、値を受け取る本社のピアを決める |
| 口 | `PUT /api/v1/vault/source` |
| 副作用 | あり。次の起動と [secrets.resolve](secrets.md#secretsresolve) から、値の出どころが変わる |
| 使う相手 | `browser` |

要求: `peer_id:文字列か null` 必須。文字列なら 1 文字以上の、登録済みのピアの ID。null で本社に戻す。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `unknown_peer` | 不可 | 登録していないピア。`message` は無い | ピアを登録する |

ピアが有効か、本社が値を渡すかは、ここでは確かめない。

| 入力・状況 | 期待結果 |
|---|---|
| `{"peer_id":null}` | 200。控えは消えない |
| `{}` | 400 `invalid_body` |

## vault.entry.update

| 項目 | 内容 |
|---|---|
| 目的 | 機密の値を登録するか差し替える |
| 口 | `PUT /api/v1/vault/entries/:name`。`?project=` 可 |
| 副作用 | あり。値を暗号化して保存する。動いているサービスには、次の起動まで届かない |
| 使う相手 | `browser` |

要求: `value:文字列` 必須。UTF-8 で 64KiB まで、空も可。ほかの key は拒否する。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_value` | 不可 | 64KiB を超える | 値を小さくする |
| 409 | `shared_entry_exists` | 不可 | 同じ名前の `shared` がある | 先に区分を変える |

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| 無し | 登録 | 暗号化して保存 | `secret` | 200 | 可 |
| `secret` | 差し替え | 前の値は残らない | `secret` | 200 | 可 |
| `shared` | この口で登録 | 無し | 変更なし | 409 | 区分を変える |

| 入力・状況 | 期待結果 |
|---|---|
| 正しい名前と値 | 200。応答とログに値は出ない |

## vault.entry.visibility.update

| 項目 | 内容 |
|---|---|
| 目的 | 値の区分を `secret` と `shared` の間で変える |
| 口 | `PUT /api/v1/vault/entries/:name/visibility`。`?project=` 可 |
| 認証と認可 | 共通に加えて、`Origin` が必須で、`Host` と一致すること。`Sec-Fetch-Site` があれば `same-origin` だけ。`https` の `Origin` は許可した一覧にあるものだけ |
| 副作用 | あり。`shared` にすると、値が [vault.shared.read](#vaultsharedread) で読める |
| 使う相手 | `browser` |

要求: `visibility:"secret"か"shared"` 必須。ほかの key は拒否する。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 403 | `local_origin_required` | 不可 | `Origin` が無いか、上の条件に合わない | Excubitor の画面から操作する |
| 404 | `not_found` | 不可 | その名前が無い | 名前を確かめる |

`Origin` の確認はブラウザの要求を分けるもので、同じ PC のプロセスを認証するものではない。変わったときは、名前と前後の区分をログに残す。

| 入力・状況 | 期待結果 |
|---|---|
| CLI から `Origin` 無しで送る | 403。変わらない |
| 今と同じ区分 | 200。何も変えず、ログにも残さない |

## vault.entry.delete

| 項目 | 内容 |
|---|---|
| 目的 | 値を消す。区分は問わない |
| 口 | `DELETE /api/v1/vault/entries/:name`。`?project=` 可 |
| 副作用 | あり。元に戻せない。紐付けは残る |
| 使う相手 | `browser` |

要求: 無し。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `not_found` | 不可 | その名前が無い。名前の形が違うときも同じ | 不要 |

| 入力・状況 | 期待結果 |
|---|---|
| サービスに紐付いた値を消す | 200。そのサービスは、値を入れ直すまで起動できない |
| 二度目の削除 | 404 |

## vault.shared.list

| 項目 | 内容 |
|---|---|
| 目的 | `shared` の値をまとめて読む |
| 口 | `GET /api/v1/vault/shared`。`?project=` 可 |
| 副作用 | なし |
| 使う相手 | `browser`。AI の作業者も使う (呼び出すコードは見つからない) |

要求: 無し。
成功の `data`: `entries:{name:文字列, value:文字列, updated_at:整数 (ms)}[]`。名前の順。`secret` は、あることも示さない。
固有のエラーは無い。読取だけで、状態は変わらない。応答は `Cache-Control: no-store`。

| 入力・状況 | 期待結果 |
|---|---|
| `shared` が無い | 200。`entries` は空 |

## vault.shared.read

| 項目 | 内容 |
|---|---|
| 目的 | `shared` の値を一つ読む |
| 口 | `GET /api/v1/vault/shared/:name`。`?project=` 可 |
| 副作用 | なし |
| 使う相手 | 見つからない (AI の作業者の手作業) |

要求: 無し。成功の `data`: `name`、`value`、`updated_at` (`vault.shared.list` の一件と同じ)。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `not_found` | 不可 | 無い、または `secret`。どちらかは示さない | 名前を確かめる |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| `secret` の名前 | 404 |

## vault.shared.update

| 項目 | 内容 |
|---|---|
| 目的 | `shared` の値を登録するか差し替える |
| 口 | `PUT /api/v1/vault/shared/:name`。`?project=` 可 |
| 副作用 | あり。値を暗号化して保存する |
| 使う相手 | `browser`。AI の作業者も使う (呼び出すコードは見つからない) |

要求: `vault.entry.update` と同じ。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_value` | 不可 | 64KiB を超える | 値を小さくする |
| 409 | `secret_entry_exists` | 不可 | 同じ名前の `secret` がある | 別の名前にするか、画面で区分を変える |

| 入力・状況 | 期待結果 |
|---|---|
| `secret` と同じ名前 | 409。元の値は変わらない |

## vault.shared.delete

| 項目 | 内容 |
|---|---|
| 目的 | `shared` の値だけを消す |
| 口 | `DELETE /api/v1/vault/shared/:name`。`?project=` 可 |
| 副作用 | あり。元に戻せない。紐付けは残る |
| 使う相手 | 見つからない |

要求: 無し。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `not_found` | 不可 | 無い、または `secret` | 不要 |

| 入力・状況 | 期待結果 |
|---|---|
| `secret` の名前 | 404。値は残る |

## vault.bindings.update

| 項目 | 内容 |
|---|---|
| 目的 | サービスが使う環境変数の名前を決める |
| 口 | `PUT /api/v1/vault/bindings/:code`。`?project=` 可 |
| 副作用 | あり。次の起動と `secrets.resolve` で渡る値が変わる |
| 使う相手 | `browser` |

要求: `names:文字列[]` 必須、256 件まで。空で外す。重複は除き、名前の順に並べ替える。値の無い名前も受け付ける。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_service` | 不可 | `code` の形が違う | `code` を直す |
| 400 | `invalid_project` | 不可 | 登録していない `project`、または別のプロジェクトに紐付いている | 先の紐付けを空にする |

| 入力・状況 | 期待結果 |
|---|---|
| 値の無い名前を紐付ける | 200。値を入れるまで、そのサービスは起動できない |
| 二つ目のプロジェクトに紐付ける | 400。どちらも変わらない |

## vault.overrides.update

| 項目 | 内容 |
|---|---|
| 目的 | 拠点が、本社の値より優先する名前を決める |
| 口 | `PUT /api/v1/vault/overrides/:code` |
| 副作用 | あり。次の起動と `secrets.resolve` で渡る値が変わる |
| 使う相手 | `browser` |

要求: `vault.bindings.update` と同じ。`project` を付けても見ない (いつも共有の Vault)。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_service` | 不可 | `code` の形が違う | `code` を直す |

| 入力・状況 | 期待結果 |
|---|---|
| 値の無い名前を入れる | 200。次の起動は、値が無いので止まる |
| 本社 (取得元が null) で設定する | 200。保存するが、使わない |
