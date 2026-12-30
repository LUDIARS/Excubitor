---
title: 親 Concordia の初回設定を本人画面から受け付ける
type: feature
service: excubitor
status: draft
---

# 本人による親 Concordia の初回設定

Linux の監督下 backend に限り、[Cr の本人画面](https://github.com/LUDIARS/Cernere/blob/e910b34bdd93f2fcf61a54c1cf1d08a44281edb7/frontend/CONCORDIA_APPROVAL.md)
が送る [2種類の短命認可](https://github.com/LUDIARS/Cernere/blob/8c59a4a173f704fe207228815c737bcd2ccddee7/native/deploy/CONCORDIA_BIND.md)
を受け付ける。既定は無効。既存の [supervisor の本人検査](service-settings.md) を経て、
停止中の native concordia に初回の CONCORDIA_MODE=org だけを登録する。自動起動しない。
通常の管理 HTTP、describe、MCP、サービスの権限や Cc 親子の認証は変更しない。

## 有効化の前提

- 本人端末の 127.0.0.1 は本人端末自身を指す。AWS のループバックとは異なる。
  本人ブラウザーが信頼する専用 origin `https://127.0.0.1:<port>` から、AWS の
  Ex と同じ実効 UID で接続する私有 Unix ソケットまで、既に承認済みの本人専用経路が必要。
  この経路は TLS バイト列をそのまま運ぶ。Ex が TLS 1.3 で相互認証し、クライアント証明書の
  チェーンと葉の DER SHA-256 を毎回照合する。Ex に TCP 待受を追加しない。
  経路や証明書を自動作成しない。TLS の途中終端、HTTP 転送、Origin 書換え、証明書警告の無視は禁止。
  専用ブラウザープロファイルを使い、同じ origin に他のページやサービスワーカーを置かない。
  信頼経路、本人用証明書、信頼されたサーバー証明書、既存の制限モードのいずれかが未確認なら無効のままにする。
- 本人が既存 Cr の site、kid、公開鍵を独立に照合し、Ex と Cr に同じ pin を固定する。
  既存 Cr の本人・組織・WebAuthn の条件、時刻同期、暗号化設定と master の整合、親停止、
  競合する issuer、policy、binding 等が無いことを事前に確認する。ローカル設定優先への変更で
  必要な HQ 項目が欠ける場合は中止する。設定を消去して再試行しない。
- 監督下のループバック限定 backend が通常モードで、EXCUBITOR_SETTINGS=1、
  EXCUBITOR_RESTRICTED=1、EXCUBITOR_CONCORDIA_POLICY_PIN が検証済みであること。
  この操作のために稼働中の一般管理 API を制限モードへ無断で切り替えない。
- EXCUBITOR_OWNER_RECEIVER_DIR に Ex 所有の絶対パス（0700）を指定する。各ファイルは
  Ex 所有の通常ファイル（0600）、リンク不可。親ディレクトリも信頼できる所有者・権限に限る。
  `receiver.json` は次の3項目だけ。port は本人端末側の専用ポートを表す。
  `server.pem` は 127.0.0.1 の IP SAN を含む証明書チェーン、`server.key` は対応する保護済み
  PEM 鍵、`client-ca.pem` は本人証明書専用 CA。本人の秘密鍵は端末から出さない。
  鍵の失効や信頼変更時は受領を停止し、正規の運用手続で再確認する。

| 項目 | 条件 |
| --- | --- |
| port | 整数 1024～65535。Cr の VITE_CONCORDIA_OWNER_ORIGIN と完全一致する専用 HTTPS origin |
| crOrigin | 認証済み Cr の固定 HTTPS origin。小文字 DNS 名、既定ポート省略、パスや末尾スラッシュなし |
| clientSha256 | 本人用クライアント証明書の DER SHA-256 を小文字16進64桁で固定 |

不備があれば受け手を無効のままにする。既存の approval.sock は上書きしない。正常終了時のみ
自分が作成したソケットを除去する。異常終了後は管理者が所有者と使用状態を確認する。
Cr の VITE_CONCORDIA_OWNER_SITE も Ex の pin に合わせる。いずれも本番での設定は別途承認を要する。

## 本人の操作

1. 専用ブラウザーで直接 `https://127.0.0.1:<port>/approval` を開き、拠点と Cr を確認。
   「本人確認を始める」で固定された Cr の /settings/concordia-approval が別画面で開く。
   必要なら本人として正規ログインする。
2. 宛先と拠点を確認し「パスキーで初回設定を許可」を選択する。200 と authorized=true
   の確認後だけ保存に進む。この段階では制限された発行元と専用 policy を登録する。
3. 期限内に別のパスキー確認で「パスキーで org を保存」を選択する。200、saved=true、
   bound=true が必要。監査で結果を確認し、一時的な受領経路と発行を正式手順で無効化する。
   親の起動は別操作。失敗、応答不明、時間切れでは再送せず監査と現状を確認する。

## 信頼境界と試験

Cr は別 origin。開いたウィンドウ本人、固定 origin、site、接続 ID と単一 MessagePort を確認し、
操作ごとに別 ID を使う。Cr が直前の active を確認して渡す。本人画面だけが同一 origin の
POST /approval に Authorization ヘッダーで送る。要求本文は op、site、flow、id のみ。
Host、Origin、Fetch Metadata、順序、署名付きの期間（最長120秒、保存は事前認可期間内）を検査する。
一度に1手続。認可はメモリ上の一時 IPC に限り、記録や応答に含めない。監査は supervisor の
settings.access を使う。TLS や入口での拒否は supervisor 到達前に終了する。
Cr の取消しは Ex の既存スナップショットに即時反映されない。取消し時は手続きを止め、
期限切れまたは新しい事前認可での反映を確認する。受領経路を閉じても既発行認可は失効しない。

隔離 Linux で上記固定 Cr 画面を site=lab、origin=https://127.0.0.1:24567 でビルドする。
Python cryptography、Playwright、/usr/bin/chromium、保護された一時ディレクトリが必要。
EXCUBITOR_SFPC_TESTS と EXCUBITOR_SETTINGS_TESTS を有効にし EXCUBITOR_CR_APPROVAL_DIST に
この使い捨て dist を指定すると excubitor.native.owner_receiver が追加される。単独実行も可能。

```sh
python3 -B native/tests/owner_receiver.py "$EX_BIN_DIR" "$EXCUBITOR_CR_APPROVAL_DIST"
```

テストは合成 Cr HTTPS API、仮想認証器、実 Cr 画面、使い捨て TLS 経路、実 Ex を使用する。
本番の経路や Cr の実 DB、パスキー登録、失効通知の検収は含まない。
