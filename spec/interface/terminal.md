---
title: 端末の接続 の API
type: interface
service: excubitor
domain: terminal-connections
status: draft
---

# 端末の接続 の API

登録した SSH の接続先の管理と、非対話のコマンド 1 回の実行を扱う。
業務の意味と、資格情報・接続先の決まりは [terminal-connections.md](../feature/terminal-connections.md) に置く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f に、枝 `native/api-1`〜`native/api-12` の直しを足したもの (2026-12-25、コードを読んだだけで、動かしていない)

## この文書で共通のこと

- 認証と認可: 共通に加えて、`x-excubitor-terminal: 1` が要る。`Host` は `localhost`、`127.0.0.1`、`[::1]` のどれか、
  `Origin` は無いか、`Host` と同じ origin。合わなければ 403。公開 host からは、Cloudflare Access の JWT があっても使えない。
- 本文は 300000 バイトまで (共通の 64 MiB より小さい)。
- 拒否の本文は `{"error": 符号}`。詳しい理由は返さない。
- `GET` のほかは、本文が要らない口でも `content-type: application/json` が要る。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 403 | `local_terminal_only` | 0 | 上の決まりに合わない | この PC の管理画面か stdio の MCP から使う |
| 404 | `profile_not_found` | 0 | `:id` の接続先が無い | 一覧を読み直す |
| 400 | `terminal_operation_failed` | 0 | 本文が JSON でない、置き場所を読み書きできない | 要求か置き場所を直す |
| 413 | `payload_too_large` | 0 | 本文が 300000 バイトを超える | 短くする |

接続先 (Profile) の形。知らない項目は受け付けない。

| 項目 | 型 | 値域 |
|---|---|---|
| `id` | UUID | path の `:id` と同じ |
| `serverName` | 文字列 | 前後の空白を除いて 1〜100 文字 |
| `host` | 文字列 | IP か名前。253 文字以内 |
| `port` | 整数 | 1〜65535 |
| `network` | 文字列 | `private` か `external` |
| `auth` | 文字列 | `password` か `key`。`external` では `key` だけ |
| `hostKey` | 文字列 | `SHA256:` と base64 の 43 文字 |

`network`、`auth`、接続先のアドレスが合わないときは、次の符号で 400 になる。`profile.save`、`host-key.inspect`、`command.run` で共通。

| `error` | 条件 | 復旧 |
|---|---|---|
| `external_requires_key` | パスワードで、LAN・VPN の外へつなごうとした | 鍵を使う |
| `dns_failed` | 名前を引けない | 名前を確かめる |
| `not_lan_or_vpn` | `private` なのに、LAN・VPN でないアドレスが一つでもある | `network` を直す |

## terminal.profile.list

| 項目 | 内容 |
|---|---|
| 目的 | 運用者か AI が、登録済みの接続先を選ぶ |
| 口 | `GET /api/v1/terminal/profiles` |
| 副作用 | なし |
| 使う相手 | `browser`、`mcp` (`excubitor_terminal_connections`) |

要求: 無し。成功の `data`: `profiles` に Profile の配列。資格情報は、有無も値も返さない。
固有のエラーは無い (共通の表)。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 登録が無い | 200。空の配列 |
| `x-excubitor-terminal` が無い | 403 |

## terminal.profile.save

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、接続先と資格情報を登録するか直す |
| 口 | `PUT /api/v1/terminal/profiles/:id` |
| 副作用 | あり。専用の Vault に資格情報、控えのファイルに接続先を書く |
| 使う相手 | `browser` |

要求: `profile` (Profile、必須)、`credentials` (任意)。ほかの項目があれば拒否する。

| `credentials` の項目 | 型 | 値域 |
|---|---|---|
| `username` | 文字列 | 1〜256 文字 |
| `password`、`privateKey` | 文字列 | 1〜65536 文字 |
| `passphrase` | 文字列 | 65536 文字以内。空文字で消す |

省いた項目は、前の値を残す。成功の `data`: `ok` (`true`)。接続を確かめることはしない。
接続先が名前のときは DNS を待つ。待ちの上限はコードに無い。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_profile` | 0 | 形が違う、`id` が path と違う | 要求を直す |
| 400 | `external_requires_key`、`dns_failed`、`not_lan_or_vpn` | 0 | 共通の表 | 同じ |

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| Ø か登録済み | 形とアドレスが合う | 資格情報、接続先の順に書く | 登録済み | 200 | 同じ要求を何度出しても同じ |
| Ø か登録済み | 接続先を書けない | 資格情報だけが新しくなる | 変更なし | 400 `terminal_operation_failed` | 直して、もう一度出す |

| 入力・状況 | 期待結果 |
|---|---|
| `credentials` を省いて名前だけ直す | 200。資格情報は残る |
| `external` と `password` | 400 `invalid_profile` |

## terminal.profile.remove

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、接続先と資格情報を消す |
| 口 | `DELETE /api/v1/terminal/profiles/:id` |
| 副作用 | あり。資格情報、接続先の順に消す。環境変数の Vault にある古い値は消さない |
| 使う相手 | `browser` |

要求: path の `id`。成功の `data`: `ok` (`true`)。固有のエラーは無い (共通の表)。

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| 登録済み | 削除 | 資格情報と接続先を消す | Ø | 200 | 二度目は 404。消えているので成功とみなしてよい |

| 入力・状況 | 期待結果 |
|---|---|
| 無い `id` | 404 `profile_not_found` |

## terminal.profile.import-credentials

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、環境変数の Vault にある古い資格情報を、専用の Vault へ写す |
| 口 | `POST /api/v1/terminal/profiles/:id/import-vault` |
| 副作用 | あり。専用の Vault に、無い項目だけを足す。元の値は残す |
| 使う相手 | `browser` |

要求: path の `id`。本文は読まない。成功の `data`: `imported` (写した数)、`preserved` (既にあって残した数)。
固有のエラーは無い (共通の表)。もう一度出しても、あるものは上書きしない。

| 入力・状況 | 期待結果 |
|---|---|
| 古い値が無い | 200。どちらも 0 |

## terminal.host-key.inspect

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、登録する前に、接続先が示すホスト鍵を確かめる |
| 口 | `POST /api/v1/terminal/inspect`。チェーン (運び方は未確定) |
| 版 | 1。項目の追加は互換 |
| 認証と認可 | この文書で共通のこと |
| 副作用 | なし。資格情報を送らない |
| 使う相手 | `browser` |
| `waitMs` | 1000 |
| `timeoutMs` | 20000。接続と鍵の交換の 15 秒 (コードの上限) に、名前解決の 5 秒を足した。名前解決の上限はコードに無く、5 秒は案 |
| `retainMs` | 3600000 |
| `durable` | `false`。副作用が無いので、やり直せる |
| `cancel` | `cooperative`。接続を閉じる |
| 同時に進める数 | `terminal.command.run` と合わせて 4。超えたら `terminal_busy` |

要求: `host`、`port` (任意、既定 22)、`network`、`auth`。値域は Profile と同じ。ほかの項目は拒否する。

```text
terminal-inspect
├─ resolve                 名前を引き、許す範囲かを確かめる
└─ probe   after resolve   つないで、ホスト鍵を読む
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 (再試行) | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `resolve` | - | 必須 | `address:文字列` | `dns-failed` (可)、`not-lan-or-vpn` (不可)、`external-requires-key` (不可) | 自分 (OS の名前解決) | 上限 5 秒 (案) |
| `probe` | `resolve` | 必須 | `hostKey:文字列` | `host-key-probe-failed` (可) | 接続先 (SSH) | 上限 15 秒 |

- 深さは 2、単位の数は 3。並列の兄弟は無い。残る副作用は `none`。
- `hostKey` は、つないだ相手が名乗った鍵である。正しい相手かどうかは、人が確かめる。

成功の `data`: `address`、`hostKey` (`SHA256:…`)。`pending` の間は入れない。

| `code` | `retryable` | 条件 | 復旧 |
|---|---|---|---|
| `local_terminal_only` | 0 | 共通の表 | 同じ |
| `invalid_target` | 0 | 要求の形が違う | 要求を直す |
| `terminal_busy` | 1 | 同時に進める数の上限 | 前の仕事を待つ |

根の失敗は `child-failed`。固有の状態は無い。受付、読み直し、取消、期限は
[ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作) に従う。

| 入力・状況 | 期待結果 |
|---|---|
| LAN の中のサーバー | 1 秒以内に `succeeded`。push は無い |
| 応答の遅いサーバー | 1 秒で `pending`。`resolve` の `address` が入っている。鍵は push で届く |
| port が閉じている | `probe` は `failed` (`host-key-probe-failed`)、根は `failed` |

切り替え:

| 項目 | 内容 |
|---|---|
| 今の口 | `POST /api/v1/terminal/inspect`。鍵を読むまで答えない。失敗は 400 (`host_key_probe_failed` など)、同時の上限は 429 |
| 今の相手 | 画面の接続の登録 (`frontend/src/terminal`)。期限を付けていない |
| 変わること | 1 秒で答える。名前解決の失敗と接続の失敗が、別の単位で見える |
| 並べて動かす間 | 画面が移るまで残す |

## terminal.command.run

| 項目 | 内容 |
|---|---|
| 目的 | 運用者か AI が、登録した接続先でコマンドを 1 回だけ実行する |
| 口 | `POST /api/v1/terminal/profiles/:id/exec`。チェーン (運び方は未確定) |
| 版 | 1。項目の追加は互換 |
| 認証と認可 | この文書で共通のこと |
| 副作用 | あり。接続先でコマンドが動く。何が変わるかはコマンドによる |
| 使う相手 | `browser`、`mcp` (`excubitor_terminal_exec`) |
| `waitMs` | 1000 |
| `timeoutMs` | 125000。要求の `timeoutMs` の上限 120 秒 (接続とコマンドの合計) に、名前解決の 5 秒 (案) を足した |
| `retainMs` | 3600000 |
| `durable` | [`status-only`](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#呼ばれた側が再起動したとき)。コマンド、出力、終了コードは保存しない。再起動したら、途中のものは `interrupted` で終え、終わったものは `CHAIN_GONE` を返す |
| `cancel` | `cooperative`。接続を閉じる。接続先のコマンドが止まったことは確かめられない |
| 同時に進める数 | `terminal.host-key.inspect` と合わせて 4。超えたら `terminal_busy` |

要求。ほかの項目は拒否する:

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `command` | 文字列 | 必須 | 1〜16384 文字。NUL は不可 |
| `timeoutMs` | 整数 | 任意 | 1000〜120000。既定 30000。接続の時間を含む。チェーンの `timeoutMs` とは別のもの |

```text
terminal-exec
├─ resolve                  名前を引き、許す範囲かを確かめ、資格情報を読む
├─ connect  after resolve   つないで、ホスト鍵を照らし、認証する
└─ command  after connect   コマンドを実行し、終わりを待つ
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 (再試行) | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `resolve` | - | 必須 | `address:文字列` | `dns-failed` (可)、`not-lan-or-vpn`、`external-requires-key`、`username-missing`、`password-missing`、`private-key-missing` (どれも不可) | 自分 | 上限 5 秒 (案) |
| `connect` | `resolve` | 必須 | なし。つながったことだけを示す | `ssh-connection-failed` (可)、`host-key-changed` (不可)、`command-timeout` (可。`timeoutMs` が接続の上限より短いとき) | 接続先 (SSH) | 上限 15 秒と `timeoutMs` の短い方 |
| `command` | `connect` | 必須 | `stdout:文字列, stderr:文字列, exitCode:整数, signal:文字列` (どちらか一方は省く) | `command-timeout`、`output-limit`、`connection-closed`、`exit-status-missing`、`exec-failed` (どれも不可) | 接続先 (SSH) | `timeoutMs` の残り |

- 深さは 2、単位の数は 4。並列の兄弟は無い。
- 残る副作用: `resolve` と `connect` は `none`。`command` が始まった後の失敗、取消、時間切れは `unknown`。
  **自動でやり直さない。** 接続先の状態を確かめてから、新しい `chain` で出す。
- 出力は `stdout` と `stderr` の合計で 256 KiB まで。超えたら接続を閉じ、途中の出力は返さない。
- 終了コードが 0 でなくても `succeeded` である。`exitCode` を見て判断する。

成功の `data`: `operationId` (記録と照らすための UUID)、`stdout`、`stderr`、`exitCode` (整数か `null`)、`signal` (`SIGTERM` の形か `null`)。
`pending` の間は入れない。

| `code` | `retryable` | 条件 | 復旧 |
|---|---|---|---|
| `local_terminal_only`、`profile_not_found` | 0 | 共通の表 | 同じ |
| `invalid_command` | 0 | 要求の形が違う | 要求を直す |
| `terminal_busy` | 1 | 同時に進める数の上限。何も始めていない | 前の仕事を待つ |

根の失敗は `child-failed`。受付、読み直し、取消、期限は
[ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作) に従う。固有の行:

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| `command` が `running` | 取消 | 接続を閉じる | 確かめられないので、期限で `timed_out`。`effect` は `unknown` | push | 接続先を確かめる |
| `command` が `running` | Excubitor の再起動 | 接続が切れる | `failed` (`interrupted`)。`effect` は `unknown` | `ReadChain` で読む | 接続先を確かめる |

| 入力・状況 | 期待結果 |
|---|---|
| 短いコマンド | 1 秒以内に `succeeded`。push は無い |
| 30 秒かかるコマンドに `timeoutMs` 60000 | 1 秒で `pending`。結果は push で届く |
| 登録と違うホスト鍵 | `connect` は `failed` (`host-key-changed`)、`command` は `skipped`。資格情報は送っていない |
| `timeoutMs` で終わらない | `command` は `failed` (`command-timeout`)、`effect` は `unknown` |

切り替え:

| 項目 | 内容 |
|---|---|
| 今の口 | `POST /api/v1/terminal/profiles/:id/exec`。コマンドが終わるまで答えない。失敗は、接続の失敗も時間切れも 400、同時の上限は 429。呼ぶ側が切ると、接続を閉じて `aborted` で終える |
| 今の相手 | 画面 (期限なし、`timeoutMs` は既定)、stdio と HTTP の MCP (130 秒で切り、「結果は不明」と返す) |
| 変わること | 1 秒で答える。**呼ぶ側が切っても止まらない。** 止めるには取消を送る。始める前の失敗と、始めた後の不明を見分けられる |
| 並べて動かす間 | 画面と MCP が移るまで残す |
