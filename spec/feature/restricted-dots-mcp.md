---
title: Excubitor の管理制限と dots 用 MCP
type: feature
service: excubitor
status: draft
---

# 制限モード

Linux の supervisor 配下で [サービス設定](service-settings.md) を用意し、
EXCUBITOR_SETTINGS=1 と EXCUBITOR_RESTRICTED=1 の両方を明示する。
本番、既存コネクターや ACL の変更はこの候補には含まない。
制限を有効にすると旧管理画面、サービス操作 API、従来のローカル MCP 読み取りを拒否する。
既存利用者のアクセスが止まるため、運用者が別ホスト上で復旧経路を先に検証する。

- サーバーは既存の 127.0.0.1 のみ。公開ポートは追加しない。
  /ui/vault と /ui/vault.js は静的な認可入力用画面だけを返す。
  /api/v1/settings では本人の認可と Cc の認可を分離する。
- /health は supervisor の起動ごとの識別情報に基づく短命な一回限りの要求と応答の認証を行う。
  識別情報の平文は返さない。既存のローカル管理 IPC と SFPC のスコープは拡張しない。
- /mcp は非ブラウザの POST のみ。ホストとポートの完全一致、転送ヘッダー、Cookie、
  Origin、ブラウザ由来、重複した Authorization、別パス、クエリを検査する。
  外部の TLS 終端は /mcp だけを経路に載せる。転送元の任意の Host や Origin への信頼は禁止。

## 認可

リクエストごとに Cr の settings 用の署名済み短命資格を Authorization: Bearer で渡す。
service は単一サービス、sub は dots、scope 配列は単一操作とする。暗号化設定の
settingsPolicy[対象コード].subjects.dots は許可する権限の配列。初回は settings:read だけを登録する。
未設定、期限切れ、失効済み、失効情報期限切れ、別サービス、権限の混在、ワイルドカードは拒否する。

| 権限 | tools/list で見えるツール | 出力 |
|---|---|---|
| settings:read | excubitor_startup_status(service) | 実行状態、必須設定の不足名、実行時注入が必要な名前 |
| settings:write | excubitor_set_public(service, name, value) | 保存結果のみ |

settingsSite と署名済み site を一致させる。読み取りには action=mcp-status と
allow.dots の mcp-status=true、書き込みには action=mcp-write と mcp-write=["DISPLAY_LABEL"] が必要。
従来の shared 区分、公開 ID、環境、アクセス権、ルーティング、Vault の機密項目を自律更新の根拠にしない。
読み取りは Vault と catalog 上の準備状況を示す。次の実行で Cc が提供する値は予測しない。
書き込みには run、step、key、valueSha256 の一致と未使用の jti が必要。
入力可能な公開値は [サービス設定](service-settings.md) に従う。
任意の URL の取得、任意シェル、秘密の読出し、起動・停止、ログや DB の取得は提供しない。

## 接続前の検収

1. AWS 担当者と本人が制限適用の対象、管理者の復旧経路、既存利用者への影響を確認する。
2. Cr で dots の専用 subject と対象コード、権限、失効情報の更新経路を確認する。
   コネクターが呼出しごとに短命トークンを扱えなければ接続を保留する。固定トークンへの置換は禁止。
3. 既承認の TLS 終端または送信接続経路で Host を固定し、HTTP メソッドと経路を限定する。
   認証・証明書・許可ネットワーク・ヘッダーの検証、リクエスト本文と認可ヘッダーのログ除外を確認する。
   Ex の通常ポート、/health、管理画面を転送しない。
4. 接続先の変更、コネクター追加、ACL 変更は個別承認後に行う。実機で read-only から検収する。
   AWS 操作と秘密鍵の転送はこの試験の対象外。

## 隔離試験

Python の cryptography、playwright、mcp 1.x、Chromium を試験環境だけに用意する。
native/tests/settings_package.py に Linux バイナリのあるディレクトリと画面画像の保存先を渡す。
native/tests/restricted_mcp.py に同じバイナリのディレクトリを渡す。
TLS 終端と Cr 署名は使い捨て試験用。運用の AWS / dots 接続を示す試験ではない。

設定ファイルの雛形は native/config/management.env.example。Linux の監督サービスの EnvironmentFile として
読み込む。既定値はいずれも 0。試験は EXCUBITOR_SFPC_TESTS と EXCUBITOR_SETTINGS_TESTS をともに ON で構成し、
CTest の excubitor.native.settings_package、excubitor.native.settings_scope と excubitor.native.restricted_mcp を実行する。
