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

確かめた版: e31a69f に、枝 `native/api-1`〜`native/api-11` の直しを足したもの (2026-12-25、コードを読んだだけで、動かしていない)。相手は Actio c08e3ff、Ostiarius 930b682。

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
| 口 | `POST /api/v1/secrets/resolve`。`ctx` があればチェーン、無ければ[今の形](#切り替え)。サービス間の接続では [`0x0d01`](#サービス間の接続での形) |
| 版 | 共通。応答への項目の追加は互換 |
| 認証と認可 | 共通に加えて `authorization: Bearer <token>`。下の表 |
| 副作用 | あり。本社に聞いたとき、控えを書き換えるか捨てる。控えの使用と失効は Discord に知らせる |
| 使う相手 | `actio`、`ostiarius` (道具の名前 `ostiarius-acme`)。feature には Tirocinium もあるが、手元に無く未確認 |
| `waitMs` | 1000 |
| `timeoutMs` | 9000。本社への認可の問い合わせと値の取得を合わせた上限 8 秒に、結果をまとめる 1 秒 (案) を足した。待つ側 (Actio、Ostiarius) の 10 秒より短い |
| `retainMs` | 60000。値を長く持たないため、既定より短くする。接続を張り直して読み直す分だけ残す |
| `durable` | [`status-only`](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#呼ばれた側が再起動したとき)。値は保存しない。再起動したら、途中のものは `interrupted` で終え、終わったものは `CHAIN_GONE` を返す |
| 続きの読み方 | HTTPS では、同じ `ctx` の同じ要求を、同じ token で出し直す。`GET /api/chains/…` では読めない (`CHAIN_NOT_FOUND`)。値を、token を示さない相手へ渡さないため |
| `cancel` | `none` |
| 同時に進める数 | サービスごとに 2。超えたら `CHAIN_BUSY` |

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
| `source-fetch` | `vault-read` | 必須 | `origin:"head-office"か"cache", count:整数` | `source-unavailable` (届かず、使える控えも無い。再試行可)、`source-revoked` (本社が拒んだ。控えを捨てる。再試行不可)、`source-rejected` (応答の形が違うか、ほかの 4xx。再試行不可)、`source-peer-unavailable` (取得元のピアが未登録か無効。控えは使わない。再試行不可)、`value-not-set` (再試行不可)。`effect` は、控えを捨てたら `committed`、ほかは `none` | 本社の `excubitor` の `POST /api/v1/federation/vault/env` | 未測定、上限 8 秒 |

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
| `CHAIN_BUSY` | 429 (チェーンだけ) | 1 | 同時に進める数の上限 | 時間を置いて出し直す |

根の失敗の `error.kind`:

| `error.kind` | 今の HTTP と `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| `values-too-large` | 無し | 不可 | 値の合計が封筒の上限を超える | `keys` で分けて受け取る |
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
| 拠点で、本社が 8 秒答えず、控えがある | 1 秒で `pending`。8 秒の後に、控えの値で `succeeded` |
| 紐付けた値の一つが未登録 | `vault-read` か `source-fetch` が `failed` (`value-not-set`)、根は `failed`。値は一つも渡さない |
| `keys` の一つが紐付いていない | 根は `failed` (`keys-not-bound`)。ほかの値も渡さない |
| 別のサービスの token | `service_mismatch`。その名前に値があるかは示さない |

### 今の HTTP での相手

| 項目 | Excubitor | 呼ぶ側 (Actio、Ostiarius) |
|---|---|---|
| 要求 | `content-type: application/json` と `Bearer` の token。token の `code` と `service` が一致すること | 起動の時に渡された `EXCUBITOR_AGENT_TOKEN` を使う |
| `keys` | 一つでも紐付きが無ければ全部を拒否する | 欠けた名前を許す作りにしない |
| 応答の大きさ | 値は一つ 64KiB まで | 16MiB まで読めること |
| 再試行 | 読み直しと控えの更新だけなので、何度でもよい | - |

### サービス間の接続での形

[サービス間 transport](https://github.com/LUDIARS/AIFormat/blob/main/protocol/service-transport.md) では、契約 `0x0d` の `0x0d01` で受ける。
番号、error、共通の決まりは [service-link.md](service-link.md) に書く。

| 項目 | 内容 |
|---|---|
| 要求 | `ctx` と、任意の `keys`。`service` は無い。値は、接続の相手の、Cernere に登録した名前に紐付いたものだけを渡す |
| 認証と認可 | `exsa1` の token は使わない。Cernere の資格と、登録の `service_scopes` の `secret:read` が要る。無ければ `EXCUBITOR_FORBIDDEN` |
| 経路 | 同じ PC の相手だけ。別の PC からの要求は `EXCUBITOR_UNAUTHENTICATED` |
| チェーンの形、時間、結果 | HTTPS と同じ。続きは push で届き、切れたら `ReadChain` で読む |
| 同時に進める数の上限 | `EXCUBITOR_BUSY` |

次は HTTPS のまま残る。

- 登録の名前と Vault の名前が違うもの (`ostiarius-acme` のような道具) と、Excubitor の外で動く道具。
- Cernere 自身と、Cernere より先に起動するサービス。資格を出す相手がまだ居ない。
- 旧い共有 token の相手。

### 切り替え

| 項目 | 内容 |
|---|---|
| 今の口 | `POST /api/v1/secrets/resolve`。値が揃うか失敗するまで答えない |
| 今の相手 | Actio は `cpp/areas/platform/settings_source.cpp` (TS 版は `src/config/excubitor/`)、Ostiarius は `native/src/acme/excubitor_token.cpp` (TS 版は `server/acme/excubitor-token.ts`) |
| 違うこと | 今の口は本社を待つ間、最長 8 秒答えない。チェーンは 1 秒で答え、失敗の種類が分かれる |
| 並べて動かす間 | 二つの相手と、未確認の Tirocinium を替えるまで今の口を残す。呼び出しが無くなったのをログの件数で確かめてから消す |
