---
title: サービス別の Vault 管理と公開設定
type: feature
service: excubitor
status: draft
---

# 起動設定の管理

Linux 専用の候補。既定は無効。既存の supervisor、backend、Vault、監査 DB を使う。
自動移行、鍵作成、外部向けのポート追加は行わない。旧版の書き込み処理との併用は禁止。

## 有効化条件

- supervisor の環境で EXCUBITOR_SETTINGS=1 を明示する。既存の Vault と DEK が必要。
  単一管理元の root に限定し、拠点用上書きや同じサービスの project がある場合は拒否する。
- 暗号化済み config のトップレベルに settingsPolicy を用意する。対象のコードごとに
  subjects の許可リスト、public の許可値、secrets の本人編集対象を定義する。
  例は試験用。実際のサービス設定や認可を自動で追加しない。

```json
{"settingsPolicy":{"demo":{
  "subjects":{"owner":["vault:manage"],"concordia":["settings:write"]},
  "public":{"APP_ENV":["production","staging"],"PUBLIC_URL":["https://demo.example.invalid"]},
  "secrets":["DATABASE_URL","WEBAUTHN_RP_ID"]
}}}
```

- 署名検証は既存の runtimeIssuer を使う。失効情報の残存期限は最大 300 秒。
  Cr の v4.public で iss=cernere, kind=settings, aud=excubitor, service=対象コード、
  sub と単一 scope、iat、exp（最大 300 秒）、一意の jti が必要。
  Cc は run、step、key、valueSha256（UTF-8 入力値の SHA-256 小文字 hex）を付ける。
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

公開値はサービス別に明示許可した列挙値のみ。環境名、ループバック、catalog の単一予約ポート、
認証情報・パスのない HTTPS オリジンに制限する。公開設定を既存 Vault 文書内の
public_settings[service] に保持し、再検証後に同名の catalog 既定値へ優先する。未登録なら catalog を使う。
起動中のプロセスは変更しない。旧 writer は追加フィールドを破棄し得る。

秘密設定は宣言済み必須名かつ本人編集許可がある場合だけ root の既存形式で暗号化し、
当該サービスに紐付ける。他サービスとの共有、未紐付けの既存値、復号不能、更新競合は拒否する。
WebAuthn、鍵、接続設定は AI 更新対象外。実行ごとの資格は保存しない。
通常の runtimeEnv 優先と Cr の Vault 専用制約は [起動時の設定](runtime-env.md) に従う。
