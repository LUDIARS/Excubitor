---
title: サービス別の Vault 管理と公開設定
type: feature
service: excubitor
status: draft
---

# 起動設定の管理

Linux 専用の候補。既定は無効。既存の supervisor、backend、Vault、監査 DB を使う。
自動移行、鍵作成、外部向けのポート追加は行わない。旧版の書き込み処理との併用は禁止。

## 拠点ごとの管理画面

| 拠点 | 入り口 |
|---|---|
| Linux、`EXCUBITOR_SETTINGS=1` | `/ui/vault` と `/api/v1/settings`。本人の Cernere サインインが要る |
| Linux、それ以外の値か未設定 | なし。設定し忘れても、サインインの要らない画面は開かない |
| Linux 以外 (本社PC の Windows など) | これまでの設定ページと保管庫ページだけ (`/api/v1/config*`、`/api/v1/vault*`) |
| Linux 以外で `EXCUBITOR_SETTINGS=1` | なし。頼まれた入り口が Linux 用にしか無いため |

決める所は `native/src/secrets/settings_entrance.hpp` の 1 か所。安全モードと、監督が起動していない本体では、どれも開かない。

以下は管理画面の条件。HQ 由来の拠点で既存の非公開上書きを更新する場合は
[本人専用のローカル操作](#本人専用のローカル操作) を使う。管理画面の書き込み対象は増えない。

## 有効化条件

- supervisor の環境で EXCUBITOR_SETTINGS=1 を明示する。既存の Vault と DEK が必要。
  書き込みは単一管理元の root に限定する。拠点や対象サービスに project がある場合は参照のみ。
- 暗号化済み config のトップレベルに settingsPolicy を用意する。対象のコードごとに
  subjects の許可リスト、public の許可値、secrets の本人編集対象を定義する。
  例は試験用。実際のサービス設定や認可を自動で追加しない。

```json
{"settingsSite":"lab","settingsPolicy":{"demo":{
  "subjects":{"owner":["vault:manage"],"concordia":["settings:write"]},
  "allow":{"owner":{"describe":true,"set-secret":["DATABASE_URL","WEBAUTHN_RP_ID"],"set-public":["APP_ENV"]},
           "concordia":{"set-public":["DISPLAY_LABEL"]}},
  "public":{"DISPLAY_LABEL":["Demo","Demo 2"],"APP_ENV":["production","staging"],"PUBLIC_URL":["https://demo.example.invalid"]},
  "secrets":["DATABASE_URL","WEBAUTHN_RP_ID"]
}}}
```

- 署名検証は既存の runtimeIssuer を使う。失効情報の残存期限は最大 300 秒。
  Cr の v4.public で iss=cernere, kind=settings, aud=excubitor, service=対象コード、
  site=settingsSite、sub と単一 scope、iat、exp（最大 300 秒）、一意の jti が必要。
  Cc は action=set-public、run、step、key、valueSha256（UTF-8 入力値の SHA-256 小文字 hex）を付ける。
  Cc の jti はハッシュを監査記録で照合する。保存結果不明時は再送しない。
  本人用は管理下の backend からのみ受け付ける。有効期間中も操作ごとに再検証する。

## 入口

既存管理画面の /ui/vault から本人がマスク入力する。サービスごとに不足、登録、
復号可否を表示する。秘密値は表示、再読出し、共有への切替を提供しない。
POST /api/v1/settings は loopback 限定、application/json、Authorization の Bearer を必須とする。
ブラウザは同一オリジンに限定し、転送元の自己申告を拒否する。

| op | sub | 追加項目 |
|---|---|---|
| describe | owner | service |
| set-secret | owner | service、name、value、revision（未登録は 0、更新時は表示した更新番号） |
| set-public | owner または concordia | service、name、value |

Cc の CLI は excubitorctl settings set-public --stdin。パイプから service、name、value、
token を含む JSON 1 行を入力する。秘密の CLI 登録は提供しない。
応答・監査に入力値やトークンは含めない。失敗は拒否または結果未確認として扱い、再読込する。

## 次回起動時

非秘密の値でも、操作権限や通信先が変わる項目は本人のみ扱える。Cc と dots の自律更新は
対象拠点・サービス・主体・操作・キーの許可が一致し、catalog に宣言した DISPLAY_LABEL に限る。
候補値は public の明示列挙が必要。旧 secret:false や visibility:shared に書き込み権限はない。
CONCORDIA_OWNER_DISCORD_IDS は本人限定で、Cc の起動時の runtimeEnv 上書きも拒否する。
ホスト、環境、URL やポートなどの変更は本人の個別許可が必要。環境名、ループバック、catalog の単一予約ポート、
認証情報・パスのない HTTPS オリジンに制限する。公開設定を既存 Vault 文書内の
public_settings[service] に保持し、再検証後に同名の catalog 既定値へ優先する。未登録なら catalog を使う。
起動中のプロセスは変更しない。旧 writer は追加フィールドを破棄し得る。

秘密設定は宣言済み必須名かつ本人編集許可がある場合だけ root の既存形式で暗号化し、
既存の当該サービス専用 binding を使う。通常保存で binding の追加、区分変更、再起動は行わない。他サービスとの共有、未紐付けの既存値、復号不能、更新競合は拒否する。
WebAuthn、鍵、接続設定は AI 更新対象外。実行ごとの資格は保存しない。
通常の runtimeEnv 優先と Cr の Vault 専用制約は [起動時の設定](runtime-env.md) に従う。


## 保存状態と起動への反映

本人用 describe の registered は保存済み、bound は紐付け、effective は起動時の解決見込みを示す。
同名の project binding は local より優先し、不足なら missing に残す。peer は照会せず未確認とし、
ローカル上書きのあるキーだけ個別に確認する。秘密値とピアの識別情報は返さない。
applied は表示ラベルを渡した管理下プロセスの PID と起動時の値が一致したときだけ true。
保存後に差があれば false、監督プロセス再起動後や秘密値の反映を判断できない場合は null。
これは起動環境への引渡しを示す。アプリ内での再読込を保証しない。
監査の trace で要求と結果を照合する。入力値や認可本文は含めない。

## 停止中の親 Concordia の初回モード登録

Linux のローカル管理画面と同じ `POST /api/v1/settings` を使う。サーバーが受け付ける本文は次の2項目だけ。

```json
{"service":"concordia","op":"bind-concordia-mode"}
```

- `EXCUBITOR_SETTINGS=1`、起動済みの監督下の backend、停止中の native `concordia` が必要。
  起動中、起動予約、起動希望、同じサービスの処理中は拒否する。起動失敗後も起動希望が残る場合は
  正規の停止操作で解消してから行う。旧 writer は併用しない。
- 暗号化設定の既存 `settingsPolicy.concordia` に `subjects.owner` の `vault:manage` と
  `allow.owner["bind-concordia-mode"]` の `["CONCORDIA_MODE"]` が必要。
  `public` は対象なしなら空オブジェクト、`secrets` は対象なしなら空配列を指定する。
  確認用の `describe` には別の本人用認可と `allow.owner.describe=true` が必要。
- 現在の Cr の署名・有効期限・失効検査を通る本人の短命 Bearer を Authorization ヘッダーで渡す。
  `sub=owner`、`scope=["vault:manage"]`、`service=concordia`、`site=settingsSite と同じ拠点`、
  `action=bind-concordia-mode`、`key=CONCORDIA_MODE`、`valueSha256` は改行なし UTF-8 の
  `org` の SHA-256 小文字 hex。監査に要求を残した jti の再使用を拒否する。
  専用認可を通常の管理操作に流用できない。dots、Cc、CLI からの初回書き込みは許可しない。
- 固定値 `org` は非機密だが運用上は本人限定。表示区分は authority、保存形式は旧共有 API からの
  変更を避けるため visibility=secret の既存暗号化形式とする。汎用保存や runtimeEnv で上書きできない。
  catalog でのモードの競合や同名の短命資格指定は拒否する。
- 既存の親 binding・override（空配列を含む）、project の紐付け、同名 entry、他サービスの同名参照を
  拒否する。Vault の既存鍵は本人所有の 0600 ファイルを使う。排他中に対象・認可・鍵・文書を再照合し、
  0600 一時ファイルの fsync、同じディレクトリ内の原子置換、ディレクトリの fsync を行う。
  HQ の取得元、キャッシュ、Cr と他サービスの登録は保持する。
- 成功応答は `{"status":200,"result":{"saved":true,"bound":true}}`。失敗や通信途絶時は再送せず、
  監査の trace と本人の describe の source、bound、effective を照合する。自動起動は行わない。

ローカル binding ができると既存の解決規則により **親サービス全体がローカル優先になり、HQ の値と合成されない**。
他に必要な HQ 項目がある場合は事前に確認し、未解決のまま起動しない。
Cc の管理資格・保存鍵・実行用秘密をこの操作で発行、登録、転送しない。

## 親 Concordia の初回登録を許可する本人操作（Linux）

既存の本人管理 API で、停止中の親に対して `bind-concordia-mode` 一操作だけを許可する。
環境変数 `EXCUBITOR_SETTINGS=1`、監督下のループバック専用 backend、既存のブラウザー検査、
対象の排他、起動予約・起動希望なし、暗号化設定用の既存 master が前提。
Cc の親子間認証には使わない。通常のサービス実行、dots、CLI からの委任や自己申告は受け付けない。

1. 本人が対象 Ex の正規の OS 配備管理経路で、対象拠点の Cr 署名公開鍵を独立に照合する。
   supervisor の保護された起動環境に `EXCUBITOR_CONCORDIA_POLICY_PIN` を固定する。
   値は `site`（小文字英数字・ハイフン、最大96文字）、`kid`、`public_key`（Ed25519 公開鍵32バイトの標準 Base64）
   の3フィールドだけを持つ JSON。秘密鍵、サービスリンクの接続鍵、URL は渡さない。
   管理 API、個別サービスの環境変数、任意の公開鍵応答にはこのピンを設定する権限がない。
   信頼できる照合元と本人の配備認可がなければ未設定のまま停止する。既存のアクセス制限を解除しない。
2. Cr で本人の在席確認と操作承認を行う。Cr が発行する専用 PASETO v4.public を Authorization の Bearer として
   `POST /api/v1/settings` に1回だけ渡す。本文は以下の2項目だけ。

```json
{"service":"concordia","op":"authorize-concordia-mode"}
```

3. 署名対象は `iss=cernere`、`aud=excubitor`、`kind=settings`、`sub=owner`、
   `scope=["vault:manage"]`、`service=concordia`、固定の `site` と `kid`、
   `action=authorize-concordia-mode`、`key=CONCORDIA_MODE`、`valueSha256`（上記 org と同じ）、
   一意な `jti`、`iat`、`exp` と次の `runtimeIssuer`。時刻は ISO 8601、発行から最大300秒。
   `runtimeIssuer` のフィールドは `keys`（ピンに一致する kid と public_key だけの1要素配列）、
   `validUntil`（現在より後かつ exp 以内）、`revoked`（失効した jti の配列、最大128件）だけ。
   署名をピンで検証してからこの情報を照合する。Cr の通常の service や user_for_service、公開鍵一覧、
   署名されていない失効情報は使えない。Cr 側の専用発行機能は別途必要。
4. 成功時は `{"status":200,"result":{"authorized":true}}`。暗号化 config の `settingsSite`、
   `settingsPolicy.concordia`、`serviceRuntimeConfigs.excubitor.runtimeIssuer` を限定的に登録する。
   owner の vault:manage と bind-concordia-mode の CONCORDIA_MODE だけを許し、public と secrets は空。
   `purpose=bind-concordia-mode` の発行元は execution、describe、通常保存、他サービスの認可には使えない。
   この段階で Vault、binding、起動状態は変わらない。専用ポリシーでは describe の許可も増やさない。
5. 同じピンで Cr が新たに発行した別の `action=bind-concordia-mode` 本人認可を前節の登録に渡す。
   こちらにも同じ `kid` が必要。`runtimeIssuer` は含めない。期限切れ時は新たな本人承認を得て
   手順2から同じ操作で更新する。新しい発行時刻、同一鍵、失効集合の維持、有効期限の非後退が必要。
   既存の汎用発行元、他の拠点、既存の Cc ポリシー、鍵交換、失効解除は変更対象外。
   失効情報は署名済みスナップショットの範囲で有効。即時の自動同期はない。期限後は拒否する。

既存の設定が復号不能、旧鍵のみで復号可能、権限不整合、リンク、他の writer と競合、
または過去の登録成功後に設定を失った場合は自動再作成を拒否する。旧 writer は併用しない。
設定ディレクトリのロック中に対象カタログ、認可、親の停止状態、設定、鍵、ディレクトリを再照合する。
既存の scrypt と AES-256-GCM 形式で全体を再暗号化し、0600 の一時ファイルを fsync して原子置換し、
ディレクトリも fsync する。既存の別項目を保持する。監査は操作、trace、結果、使用済み認可の照合値に限定し、
トークンや設定値は返さない。通信途絶時は再送せず、管理者が監査を照合する。

## 本人専用のローカル操作

Linux の `excubitorctl settings replace-private` で、HQ を参照する拠点の既存の非公開値を 1 件だけ更新する。
対象は、同じ native サービスのローカル binding と override に 1 回ずつ指定された暗号化済みの項目に限る。
新規登録、分類や binding の変更、値の表示、サービス再起動はできない。HTTP、MCP、SFPC、Cc には操作を追加しない。

### 利用前の条件

- 既定は無効。正規の OS 配備管理者が supervisor で `EXCUBITOR_RESTRICTED=1` と
  `EXCUBITOR_SETTINGS=1` を選び、独立に確認した Cr の署名公開鍵と対象の許可リストを
  `EXCUBITOR_PRIVATE_OVERRIDE_PIN` に設定する。稼働中の管理経路が変わるため、本番での有効化は別途承認を要する。
  下記は構造だけを示す。実際の公開鍵は Ed25519 の 32 バイトを標準 Base64 にしたもの。
  `source` は既存の `source_peer_id`、`owner` と `org` は本人と組織の固定 ID。
  ワイルドカードは使えない。

```json
{"site":"lab","source":"hq","owner":"operator","org":"lab-org","kid":"test","public_key":"<base64>",
 "allow":{"example":{"EXAMPLE_IMAGE":"image-id"},"demo":{"DEMO_PASSWORD":"secret"}}}
```

- managed backend と supervisor が正常稼働し、同じパッケージの ctl が同じ UID で既存の Unix ソケットを使えること。
  `/proc` で相互に実行ファイルを確認する。既存の config.enc と Vault、鍵が本人所有で復号可能なこと。
  ファイルの権限は 0600。古い writer との併用不可。設定済みの settingsSite や署名鍵との不一致、一般 issuer の期限切れ、
  失効済み ID は拒否する。Concordia 専用の issuer はこの操作への許可を与えない。
- 既存の `settingsPolicy.<service>` がある場合は `subjects.owner` に `vault:manage`、
  `secrets` と `allow.owner["replace-private"]` の両方にそのキーが必要。
  `public` または `allow.owner["set-secret"]` に含むキーは使えない。
  policy がないサービスでも、配備時の明示的な許可と署名付き本人証明の両方が必須。
- `image-id` は `_IMAGE` で終わる名前で、値は `sha256:` に小文字の 16 進数 64 桁を続けた固定 ID のみ。
  `secret` はカタログで必須と宣言した他の非公開項目に限る。カタログの固定値、公開設定、共有項目、
  他サービスからの参照、対象の project binding、短命資格、主体や権限の変更は拒否する。

### 本人証明の発行契約

Cr が本人の WebAuthn ユーザー検証と mTLS を確認した後に、非 Web の本人専用経路で 1 操作ごとに発行する。
**現行の Concordia 承認画面やその発行 API はこの操作を発行できない。**
正規の専用発行元が利用できるまで本番では無効を維持する。自己発行、既存の汎用 Bearer の転用は禁止。
認可前に本人が対象・現行の更新番号・入力値を照合する。発行元には値を渡さず、本人端末で計算したダイジェストを束縛する。

署名形式は PASETO v4.public。既存の `iss=cernere`、`aud=excubitor`、`kind=settings`、
`sub=owner`、`scope=["vault:manage"]` に次の条件を加える。

- `action=replace-private`、`amr=["webauthn-uv","mtls"]`、pin と一致する `site/source/owner/org/kid`
- `service`、`key`、正の整数 `revision`（現行 updated_at）、`valueSha256`（改行なし UTF-8 の SHA-256 小文字 hex）
- 一意な `jti`、ISO 8601 の `iat/exp`（最大 90 秒）、署名対象の `runtimeIssuer`
  （pin と一致する 1 件の keys、revoked、exp と同じ validUntil）。一般の設定操作はこの snapshot 付き証明を拒否する。
  発行後の失効はローカルの失効一覧に反映されるか有効期限が来るまでに遅延し得る。

### 操作

記録・画面共有・自動入力のない本人専用の対話端末で、承認済みのサービス名、キー名、更新番号だけを引数にする。

```sh
excubitorctl settings replace-private example EXAMPLE_IMAGE 7
```

本人証明、次に新しい値を非表示のプロンプトで 1 行ずつ入力する。いずれも最大 4096 バイト。
パイプ、ファイル、引数、環境変数で値や証明を渡さない。CLI は既存 supervisor を自動起動しない。
成功時は保存の確認だけを表示する。新しい値の適用には別途承認された次回起動が必要。
監査には操作、対象、結果、追跡 ID と再利用防止用の jti ハッシュを記録する。書き込み直前に認可と
スナップショットを再検査し、ファイルとディレクトリを同期して原子的に置換する。
通信断や同期エラーで結果不明の場合は、監査と更新番号を照合するまで再試行しない。
