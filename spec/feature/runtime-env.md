---
title: サービス起動時の設定と短命資格
type: feature
service: excubitor
domain: service-chain
status: draft
---

# サービス起動時の設定と短命資格

Linux の native サービスを対象とする。既存の catalog、Ex Vault、認証済みのローカルサービスリンクを使う。
公開ポートや別の Vault を追加しない。

## 設定元

| 種別 | 取得方法 |
|---|---|
| Web 公開設定 | catalog の `env` に固定する。ホスト、ポート、環境、公開 URL など。Cc からの変更は受けない |
| サービスごとの公開の値 | [Vault が無くても必須を満たす値](#vault-が無くても必須を満たす値)。catalog の `env` か Excubitor が渡す値 |
| サービス固有の必須設定 | 認可済み Cc の `runtimeEnv` があればキーごとに使用。欠落や空白は該当サービスの Ex Vault から取得する。双方に無く、公開の値でも満たせなければ、値を出さずに不足名だけで停止 |
| Cr の起動設定と持続鍵 | 公開設定以外は `cernere` の Ex Vault に個別に紐付ける。Cc の上書き、他サービスの値、親の環境変数、外部拠点の控えに頼らない。鍵の生成・統合・交換は行わない |
| サービス間・Relay の実行資格 | catalog の `ephemeral_env` に名前と宛先・権限を宣言する。実行ごとに Cr が署名し Cc が要求・中継する。Cc 未供給時は停止。Vault、控え、固定環境、親の環境変数からは取得しない |

通常の必須名は `required_env`、従来の `infisical.required_env`、`requires_secret.keys`、起動資格の発行元キーから取る。
Web 公開設定の対象は `HOST`, `PORT`, `LISTEN_HOST`, `LISTEN_PORT`, `APP_ENV`, `NODE_ENV`, `CERNERE_ENV`,
`PUBLIC_URL`, `BASE_URL`, `FRONTEND_URL`, `CERNERE_PUBLIC_URL`, `CERNERE_TRUSTED_PROXIES`。
この名前は catalog の値に固定し、Vault や `runtimeEnv` より優先する。
WebAuthn の RP ID と Origins、DB、署名鍵、暗号鍵、TLS 証明書は Vault の個別キーとして扱う。
必要な名前はサービスの catalog に全て宣言する。Cr で有効にした機能に応じて必要なキーが異なる。

```yaml
# cernere の宣言の一部。運用上の全必須項目は Cr の有効な設定に合わせる。
env:
  LISTEN_HOST: "127.0.0.1"
  LISTEN_PORT: "8086"
  CERNERE_ENV: production
  CERNERE_PUBLIC_URL: "https://cr.example.invalid"
required_env:
  - DATABASE_URL
  - REDIS_URL
  - JWT_SECRET
  - WEBAUTHN_RP_ID
  - WEBAUTHN_ORIGINS
  - CERNERE_SECRET_KEY
  - CERNERE_PASETO_KID
  - CERNERE_PASETO_SECRET_KEY
  - CERNERE_PASETO_PUBLIC_KEY
  - CERNERE_SERVICE_LINK_KEY
```

### Vault が無くても必須を満たす値

Web 公開設定のほかに、次の 2 つが必須を満たす。固定ではなく、`runtimeEnv`、Vault の紐付け、これらの値の順に使う。
Vault に紐付いていて値が無いときは、これらの値で隠さず、これまでどおり停止する。

| 値 | 満たす条件 |
|---|---|
| サービスの catalog の `env` | 名前が `_HOST`、`_PORT`、`_ENV`、`_URL`、`_TIMEOUT_MS`、`_DATA_DIR`、`_REVIEW_ROOT`、`_CHILD_FILE` のどれかで終わり、値が下の形に合う |
| Excubitor が全サービスへ渡す値 (`excubitor.config.yaml` の `global.env`、catalog から作る接続先と `provides`) | 空でない。URL なら下の `_PUBLIC_URL` と同じ形。`@` を含まない |

値の形は次のとおり。合わない値は、公開と言い切れないので必須を満たさない。

- `_HOST`: 英数字と `.-_:[]`。`_PORT`: 1〜65535。`_ENV`: 32 文字までの英数字と `-_`。
- `_PUBLIC_URL`、`_FRONTEND_URL`: http・https・ws・wss で、利用者名・クエリ・フラグメントを含まない。
- そのほかの `_URL`: 上に加えて、パスも無いこと。通知先のように、パスそのものが資格になる URL があるため。
- `_TIMEOUT_MS`: 0〜2147483647 の整数。
- `_DATA_DIR`、`_REVIEW_ROOT`、`_CHILD_FILE`: 場所だと分かるパス。ドライブ (`C:\`、`C:/`)、共有 (`\\`)、`/`、`./`、`../` のどれかで始まり、
  1024 文字まで。空白と日本語は使える。`:` (ドライブを除く)、`@`、`=`、`;`、`$`、`%`、`?`、`*`、`|`、`<`、`>`、`"` と制御文字は使えない。

場所を指す名前は、この 3 つの終わりだけを認める。`_DIR`、`_ROOT`、`_FILE` を丸ごと認めると、鍵や資格情報を置く場所の名前まで通るため。
この 3 つでも、名前に `VAULT`、`CERT`、`PEM`、`AUTH`、`SSH`、`GPG` を含むものは Vault に置く。

どちらの値でも、次の名前は Vault に置く。値が合っていても満たさない。

- 名前に `TOKEN`、`KEY`、`SECRET`、`PASSWORD`、`PASSWD`、`PASSPHRASE`、`PWD`、`CREDENTIAL`、`PRIVATE`、`COOKIE`、`SESSION`、
  `WEBHOOK`、`DSN`、`DATABASE_URL`、`REDIS_URL` を含むもの。`JWT_SECRET` などの持続鍵と WebAuthn の設定。
- サービスが `requires_secret`、`cernere_launch_credentials`、`ephemeral_env` で挙げたもの。
- 短命資格と権限の名前、`NODE_`・`EXCUBITOR_` などの予約した頭の名前、小文字を含む名前。

catalog の `env` と Excubitor の値の両方にあるときは、子に渡るのは catalog の値なので、そちらだけで判定する。
子に渡る値は、この規則の前と変わらない。画面と MCP から変更できる公開設定の範囲も変わらない。
親の環境変数だけにある値は、必須を満たさない。

## Execute の追加項目

[サービス実行](../interface/service-execute.md) の起動・再起動に限り、`runtimeEnv` に文字列の map を付ける。
1〜64 名、名前は 128 bytes まで、JSON 表現で 32 KiB まで。値に NUL を含めない。
`concordia` の鍵に束縛された Ex 宛ての `serviceAuth` と登録上の `service:control`、`service:inject` が必要。
IPC v2 では、稼働中の管理下 backend の PID とカーネルが報告する接続元 PID の一致を要求する。
受け取るキーを必須宣言の範囲に制限する。起動中のプロセスへ新しい資格を送る場合は新しい restart を使う。

```yaml
# Relay を呼ぶサービスの例
ephemeral_env:
  RELAY_TOKEN: "relay/relay:invoke"
```

実行資格は Cr の PASETO v4.public。既存の接続用資格とは別に以下を検証する。

- `iss=cernere`、`kind=execution`、`sub=args.code`、`aud` と単一要素の `scope` 配列が catalog の宣言と一致。
- `run`、`step` は `origin` に一致。`operation` は `chain-` に `concordia\n<ctx.chain>\n<ctx.call>` の SHA-256 小文字 hex を連結した IPC 操作 ID。
- `iat` と `exp` は日時文字列、発行から最大 300 秒。未来発行、期限切れ、開始前、空の `jti`、失効済み・使用済み ID を拒否。
- Ex の暗号化済み設定 `serviceRuntimeConfigs.excubitor.runtimeIssuer` に
  `keys`（Cr 公開鍵の `kid` と標準 base64 の `public_key`）、失効 ID 配列 `revoked`、有効期限 `validUntil` が必要。
  5 分を超える有効期間、未設定、期限切れは拒否。準備時、既存プロセス停止直前、起動直前に読み直す。

`runtimeEnv` は args、入力ハッシュ、再送比較、チェーン記録、監査、応答に含めない。同一操作の再接続では
ReadChain または同一要求の再送で結果だけを取得できる。失敗後の再起動には新しい操作と資格が必要。
実行資格の再利用を避けるため、注入した起動では標準出力・標準エラーのファイル保存と自動再起動を無効化する。
起動操作が終わると Ex は値を保持しない。子はプロセス終了まで自身の環境を保持するため、子のログ・ダンプ管理と、
使用時の失効確認は受け手にも必要。

## 配備前の確認

この拡張は Ex 側の候補。Cr の実行資格発行と失効情報の更新、Cc の中継、Relay の使用時検証を別途照合する。
Ex が Cr の失効情報を自動取得する機能は未接続。期限内の設定更新が無ければ新規起動を拒否する。
`native/tests/sfpc_package.py` は使い捨て鍵で実プロセスの起動・拒否と再送、保存物の検査を行う。

配布版の `excubitorctl` に Vault 管理コマンドはない。C++ の `isolated_vault_status` は試験専用。
[Vault 管理 API](vault.md) の登録と紐付けは既存の認可済み管理元で行う。紐付けと拠点上書きは一覧全体を置換する。
将来 CLI を追加する場合は stdin・端末入力の非表示、対象サービス・キーの限定、既存値の上書き拒否、
秘密の出力禁止を条件とする。

## native の起動診断

起動・再起動に失敗したときは、従来のエラーコードを維持し、excubitorctl の JSON、
サービス制御 API、操作結果と監査 payload に判定できた `startup_stage` を添える。
IPC v1 の失敗時の command は `startup/<分類>` とする。生のコマンド、子の出力、
例外本文は診断に含めない。必須値の不足時は環境変数名だけを示す。

- `env-missing`、`vault-unavailable`、`authorization` は設定、Vault、認可の確認に使う。
- `build`、`executable`、`dependency`、`port-in-use`、`spawn` は起動準備と生成時の分類。
  Linux の dependency は実行可能なファイルに対するローダー欠落の推定。共有ライブラリ欠落等で
  exec 成功後に終了した場合は `early-exit` の可能性がある。
- `interrupted` は中断、`health-unconfirmed` は起動後の正常性を確認できなかったことを示す。
  IPC v1 の手動操作は起動約 300 ms 後に PID と指定された HTTP / TCP のヘルスを確認し、
  異常時は grace_period_sec（既定 10 秒、最大 120 秒）を目安に再試行する。
  未確認でもサービスが動いている場合がある。再実行前に status で確認する。
  自動復旧と SFPC の既存ヘルス確認条件は維持する。

Linux の実プロセス試験は native/tests/sfpc_package.py から startup_diagnostics.py を実行する。
