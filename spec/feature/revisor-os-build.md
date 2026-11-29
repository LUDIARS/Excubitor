---
id: SPEC-REVISOR-OS-BUILD
type: feature
title: Revisor の OS 別ビルド依頼
service: excubitor
domain: federation
status: implemented
related:
  - ./federation-mesh.md
  - ./security-mesh-cr-auth.md
actio: actio:aff8e41f-8eef-481a-bef3-01059dbe8479
---

# Revisor の OS 別ビルド依頼

## 本社での操作

Revisor の `cloud-build request --exchange <dir>` で作った依頼を使う。Excubitor に `EXCUBITOR_REVISOR_BUILD_EXCHANGE` として同じ交換ディレクトリの絶対パスを設定し、`EXCUBITOR_REVISOR_BUILD_MACOS_PEER` に macOS 拠点の登録済みピア ID を設定する。送受信側とも catalog の `revisor.cwd` に、外部ビルド交換と登録テスト機能を備えた Revisor が必要。

- 本体の loopback に `POST /api/v1/revisor-builds/<requestId>/dispatch` を送ると、保存済みの依頼と outbox の明細に一致する入力を送る。受付は HTTP 202 と `operationId` で確認する。
- `POST /api/v1/revisor-builds/<requestId>/reconcile` は既に送信を開始した依頼だけを照会する。結果が揃えば `cloud-build ingest` を呼び出し、応答の `verdict.classification` を返す。ビルドが失敗した場合も実行結果とログが揃えば Revisor に渡す。
- `pending` は拠点の待機・実行中、`unknown` は受付や結果を確定できない状態を表す。送信前に依頼の正規化 SHA-256 と宛先を `dispatch/` に排他的に記録する。応答を失った場合や Excubitor を再起動した場合も、同じ依頼への操作は記録済みの拠点を照会する。未送信で期限切れの場合は `request_expired`、送信済みで期限までに結果を確定できない場合は `expired_result_unknown` を返す。期限内に完了した結果は期限後も照合できる。
- Linux は `codex_cloud_transport_unavailable` を返す。Officina と Concordia の hosted delegation を調べた。既存経路はエージェントへの指示と Git・成果物の返送に対応しているが、指定 OS で稼働する Revisor への依頼ファイル投入と結果回収の両方を担う契約を確認できなかった。Windows は `unsupported_os` を返す。

## macOS 拠点の設定

`EXCUBITOR_REVISOR_BUILD_STATE` に専用の非公開ディレクトリの絶対パス、`EXCUBITOR_REVISOR_BUILD_SITE_CONFIG` に運用者が管理する JSON の絶対パスを設定する。この機能を許可した本社ピアに Cr の `operation:revisor-build` / `service:revisor` と、対象拠点の `monitor` grant が必要。拠点の実行アカウントには許可したリポジトリのビルドに必要な権限だけを割り当てる。

```json
{
  "environment": { "os": "macos", "arch": "arm64", "toolchain": { "name": "clang", "version": "17" } },
  "repositories": {
    "LUDIARS/Example": [
      { "name": "native-build", "cwd": ".", "command": "/usr/bin/make", "args": ["build"], "timeoutMs": 600000 }
    ]
  }
}
```

拠点の OS と CPU は起動中のプロセスから判定し、ツールチェーンの実測値は設定に記録する。コマンド・引数は拠点の設定からだけ取得する。依頼は実行対象のリポジトリ・テスト名と入力のみを指定する。Revisor は作業ディレクトリに展開した入力を使い、許可されたテストをシェルなしで実行する。実行時の環境変数は PATH、ロケール、一時ディレクトリ、SDK 選択に限定する。

## メッシュと照合

`POST /api/v1/federation/operations/revisor-build` は既存のメッシュ認証、実行キュー、待ち行列の再認可を使う。依頼 ID に対応する operation ID を起点に、受信側で依頼元と digest の一致を確認する。同じ依頼は既存 operation を返す。受信側は入力のサイズと SHA-256 を個別に確認し、総入力を 64 MiB までに制限する。依頼本文の転送と実行は明示操作で始まる。

`GET /api/v1/federation/operations/revisor-build/<operationId>` で依頼元ピアだけが受付と結果を取得できる。フルログは 16 MiB まで保持し、本社は依頼 ID・head・shard・nonce・digest の一致を確認してから Revisor の既存照合に渡す。環境・結果内容・ログ・重複・期限の最終判定は Revisor が行う。入力と作業中の生成物は実行終了後に削除し、受付記録と回収用ファイルは保持する。

## 検証

Augur の計画に従い、メッシュ受付から Revisor の照合入口までの往復、依頼元の分離、重複受付、送信応答喪失、期限切れ、Linux と拠点不在、入力と結果の不一致を Vitest に記述した。実機 macOS と Codex Cloud への投入・回収は未実施。
