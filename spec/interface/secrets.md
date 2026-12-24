---
title: 秘密の受け渡し の API
type: interface
service: excubitor
domain: secrets
status: draft
---

# 秘密の受け渡し の API

サービスが、自分に紐付いた Vault の値を受け取る口。値を平文で返す口は、ここと、`shared` だけを返す [vault.md](vault.md) に限る。
意味と設計の理由は [secret-agent](../feature/secret-agent.md)、token の分け方は [ローカル秘密の保護](../feature/local-secret-hardening.md) に置く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f (2026-12-25、コードを読んだだけで、動かしていない)。相手は Actio c08e3ff、Ostiarius 930b682。

## 値を記録に残さない決まり

- **値、token、`authorization` の中身を、ログ、エラー文、`trace`、診断、通知、画面に書かない。** 両側とも同じとする。
- 記録してよいのは、サービスのコード、件数、結果の種類、出どころ (手元、本社、控え) だけとする。
  値の無い名前は、本体の中のエラーには残るが、応答に入れない。
- 呼ぶ側は、値をプロセスのメモリにだけ置く。環境変数、ファイル、一時ファイルに書かない。
- 呼ぶ側は、失敗の応答の本文をログに写さない。使うのは status と `error` だけとする。
- チェーンにした後は、値を根の `data` にだけ入れる。単位の `result` には入れず、`data` をディスクに保存しない。

## secrets.resolve

### 基本

| 項目 | 内容 |
|---|---|
| 目的 | サービスが、起動時か更新時に、自分に紐付いた秘密を受け取る |
| 口 | `POST /api/v1/secrets/resolve`。チェーン (運び方は未確定) |
| 版 | 共通。応答への項目の追加は互換 |
| 認証と認可 | 共通に加えて `authorization: Bearer <token>`。下の表 |
| 副作用 | あり。本社に聞いたとき、控えを書き換えるか捨てる。控えの使用と失効は Discord に知らせる |
| 使う相手 | `actio`、`ostiarius` (道具の名前 `ostiarius-acme`)。feature には Tirocinium もあるが、手元に無く未確認 |
| `waitMs` | 1000 |
| `timeoutMs` | 16000。本社への認可の問い合わせの上限 5 秒、値の取得の上限 10 秒に、結果をまとめる 1 秒 (案) を足した |
| `retainMs` | 60000。値を長く持たないため、既定より短くする。接続を張り直して読み直す分だけ残す |
| `durable` | `true`。保存するのは単位の状態と件数だけで、`data` は保存しない。再起動したら `interrupted` で終える |
| `cancel` | `none` |
| 同時に進める数 | サービスごとに 2 (案。今は制限が無い)。超えたら `CHAIN_BUSY` |

| token | 受け取れる値 | 拒否 |
|---|---|---|
| サービスの token (`exsa1.<code>.<mac>`) | その `code` に紐付いた値だけ | 要求の `service` が違えば拒否 |
| 旧い共有 token | どのサービスの値も、名前を言えば渡る。環境変数 `EXCUBITOR_SECRET_AGENT_LEGACY_TOKEN=reject` で止める | サービスごとに一度、警告をログに残す |

### 要求

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `service` | 文字列 | 必須 | 1 文字以上。Vault に紐付けた名前。カタログにあるかは確かめない |
| `keys` | 文字列の配列 | 任意 | 紐付いた変数の名前。省くか空なら全部。件数の上限は無い |

### チェーンの形

```text
secret-resolve
├─ vault-read                         手元の Vault を見る
└─ source-fetch   after vault-read    本社から受け取る (手元に紐付けが無く、取得元があるときだけ足す)
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `vault-read` | - | 必須 | `bound:真偽, source:"local"か"head-office"か"none"` | `value-not-set` (紐付けた値が無い。再試行不可)、`vault-unreadable` (再試行不可)。`effect` は `none` | 自分 | 未測定。上限はコードに無い |
| `source-fetch` | `vault-read` | 必須 | `origin:"head-office"か"cache", count:整数` | `source-unavailable` (届かず、使える控えも無い。再試行可)、`source-revoked` (本社が拒んだ。控えを捨てる。再試行不可)、`source-rejected` (応答の形が違うか、ほかの 4xx。再試行不可)、`source-peer-unavailable` (取得元のピアが未登録か無効。控えは使わない。再試行不可)、`value-not-set` (再試行不可)。`effect` は、控えを捨てたら `committed`、ほかは `none` | 本社の `excubitor` の `POST /api/v1/federation/vault/env` | 未測定、上限 15 秒 |

- 深さは 2、単位は 3 まで。並列の兄弟は無い。
- 本社に届かず、控えの使用を許したサービスなら、`source-fetch` は `origin:"cache"` で成功する。
- 本社が「紐付けが無い」と答えたら、拠点の上書きの値だけで続ける。
- 途中の結果は、待っている理由の表示にだけ使う。値は根が成功するまで渡さない。

### 応答とエラー

成功の `data`。`pending` の間は入れない。

| 項目 | 型 | 内容 |
|---|---|---|
| `secrets` | object | 名前から値 (文字列) への対応。`keys` を渡したら、その名前だけ |
| `project_id` | null | 常に null。旧い相手のために残す |
| `environment` | null | 常に null。同上 |
| `source` | 文字列 | 常に `vault` |

| `code` | 今の HTTP と `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| `unauthorized` | 401 `unauthorized` | 0 | token が無い、合わない、主鍵を読めない | token を配り直す (Excubitor から起動し直す) |
| `invalid_body` | 400 `invalid_body` | 0 | 要求の表に合わない。`detail` は値を含まない | 要求を直す |
| `service_mismatch` | 403 `service_mismatch` | 0 | token と `service` が違う | 正しい token を使う |
| `CHAIN_BUSY` | 無し | 1 | 同時に進める数の上限 | 時間を置いて出し直す |

根の失敗の `error.kind`:

| `error.kind` | 今の HTTP と `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| `no-mapping` | 404 `no_mapping` | 不可 | 渡す値が一つも無い | Vault で紐付ける |
| `keys-not-bound` | 403 `keys_not_bound` | 不可 | `keys` に、紐付いていない名前が一つでもある。部分的には渡さない | 名前か紐付けを直す |
| `child-failed` | 502 `fetch_failed` | 単位の表に従う | 単位が失敗した | 単位の `error.kind` を見る |

### 状態と受け入れケース

紐付けは変わらない。固有の状態は、拠点の控えだけとする。受付、読み直し、期限は
[ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md) に従う。

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| 控え: 任意 | 本社が値を返す | 控えを書き換える。控えを禁じたサービスでは消す | 控え: 新しい値、または無し | 成功 | 可 |
| 控え: あり | 本社に届かない。控えを許している | 控えを使い、Discord に知らせる | 変更なし | 成功 (`origin` は `cache`) | 可 |
| 控え: 任意 | 本社が 401 か 403 | 控えを捨て、Discord に知らせる | 控え: 無し | `source-revoked` | 本社で許可し直す |

| 入力・状況 | 期待結果 |
|---|---|
| 手元に紐付けがある | `succeeded` の応答一つ。`source-fetch` は作らない。push は無い |
| 拠点で、本社の応答に 4 秒かかる | 1 秒で `pending`。その後の push で `succeeded` と `data` |
| 拠点で、本社が 15 秒答えず、控えがある | 1 秒で `pending`。15 秒の後に、控えの値で `succeeded` |
| 紐付けた値の一つが未登録 | `vault-read` か `source-fetch` が `failed` (`value-not-set`)、根は `failed`。値は一つも渡さない |
| `keys` の一つが紐付いていない | 根は `failed` (`keys-not-bound`)。ほかの値も渡さない |
| 別のサービスの token | `service_mismatch`。その名前に値があるかは示さない |

### 相手との照合

今の HTTP の形で、両側を一項目ずつ照らした。

| 項目 | Excubitor | Actio | Ostiarius | 判定 |
|---|---|---|---|---|
| method と path | `POST /api/v1/secrets/resolve` | 同じ | 同じ | 合う |
| 宛先 | 127.0.0.1 だけで待つ | `EXCUBITOR_URL` をそのまま使う。loopback かは確かめない | loopback だけを許し、`localhost` は 127.0.0.1 に読み替える | Actio は確認が足りない |
| `content-type` | `application/json` が必須 | 付ける | 付ける | 合う |
| `service` | token の `code` と一致が必要 | `actio` | `ostiarius-acme`。サービスのコード `ostiarius` とは違う | Ostiarius は、起動時に渡る token だと 403 |
| `keys` | 上限無し。一つでも紐付きが無ければ全部を拒否 | 1〜64 件の大文字の名前。足りない名前は警告して続ける作り | `CLIENT_SECRET` の 1 件 | Actio の「足りない」分岐には来ない |
| token の渡し方 | `Bearer` (大文字と小文字を問わない)。前後の空白を除く | `Bearer` | `Bearer` | 合う |
| token の出どころ | 起動するサービスの `EXCUBITOR_AGENT_TOKEN` に渡す。旧い token は設定フォルダの `secret-agent.token` | 環境変数、`EXCUBITOR_AGENT_TOKEN_PATH`、`APPDATA`、`HOME/.config` の順 | 環境変数、同じ `_PATH`、`APPDATA`、`XDG_CONFIG_HOME`、ホームの `.config` の順 | Actio は `XDG_CONFIG_HOME` を見ない |
| 成功の形 | `secrets`、`source` ほか | `secrets` が object、`source` が `vault`、値が文字列、頼んだ名前だけ、を確かめる | `source` が `vault` で、値が空でないこと。前後の空白を除く | 合う |
| 応答の大きさ | 上限無し (値は一つ 64KiB まで) | 16MiB まで読む | 16MiB まで読む | 合う (64 件なら 4MiB) |
| 時間 | 最長で約 15 秒かかる (拠点) | 10 秒で諦める | 10 秒で諦める | **逆転している** |
| error | `error` は文字列、`message` は決まった文 | status だけを見る。401、403、404、502 を分けない | status だけを文に入れる | 合うが、直せる失敗か分からない |
| 再試行 | しない | しない。起動時は起動を止め、`/api/secrets/refresh` では 500 系で返す見込み (未確認) | しない。コマンドが終わる | 合う |
| 二重実行 | 読み直しと控えの更新だけで、何度でもよい | - | - | 合う |

### サービス間 transport へ移すときに要ること

サービスとサービスの間の口なので、HTTP ではなく
[サービス間 transport](https://github.com/LUDIARS/AIFormat/blob/main/protocol/service-transport.md) に載せる候補になる。次は**未確定**で、ここでは決めない。

- 操作の番号と、値を運ぶことを許すかどうか。transport は TLS 1.3 の相互認証なので、loopback の平文の HTTP より経路の保護は強くなる。
- `serviceAuth` との対応。今の `exsa1` の token は、Excubitor の主鍵から作る固定の値で、期限も宛先も無い。Cernere の service token に替えるか、
  `serviceAuth` に `exsa1` を入れるか。Cernere に替えるなら、Cernere を起動する値をどう渡すか (Cernere 自身の起動が先になる)。
- `service` の項目を残すか。`serviceAuth` で相手が決まれば要らない。残すなら、`ostiarius-acme` のような道具の名前を誰の資格で許すか。
- 旧い共有 token をやめる時期。共有 token のままでは、transport の「呼び出し元のサービス」が決まらない。
- `ReadChain` で値を読み直せる時間 (`retainMs`) と、`durable` でも `data` を保存しない扱い。チェーンの仕様には、値を保存しない印が無い。
- Excubitor の外で動く道具 (Ostiarius の証明書のコマンド) に、鍵をどう配るか。

### 切り替え

| 項目 | 内容 |
|---|---|
| 今の口 | `POST /api/v1/secrets/resolve`。値が揃うか失敗するまで答えない |
| 今の相手 | Actio は `cpp/areas/platform/settings_source.cpp` (TS 版は `src/config/excubitor/`)、Ostiarius は `native/src/acme/excubitor_token.cpp` (TS 版は `server/acme/excubitor-token.ts`) |
| 変わること | 拠点で本社を待つ間も、1 秒で答える。失敗の種類が分かれる |
| 並べて動かす間 | 二つの相手と、未確認の Tirocinium を替えるまで今の口を残す。呼び出しが無くなったのをログの件数で確かめてから消す |
