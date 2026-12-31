---
title: 起動前の一括検査の口
type: interface
service: excubitor
domain: startup-preflight
status: draft
---

# 起動前の一括検査の口

何を調べるかは [起動前の一括検査](../feature/startup-preflight.md) に定める。CLI と API は同じ検査を行い、同じ JSON を返す。

| 名前 | 口 | 答え方 | `waitMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| `preflight.run` | CLI `excubitorctl preflight`、HTTP `GET /api/v1/preflight` | 単発 | 10000 | なし | `cli`、同じ PC の `browser` |

外への照会を付けないときは、手元のファイルと待ち受けの一覧だけを読む。`waitMs` を 10000 にするのは、値の復号と、
照会を付けたときの待ちを含むため。照会は全体で 8 秒までに打ち切り、残りは `unknown` にする。

## CLI

```text
excubitorctl preflight [<code>...] [--external] [--root=<dir>] [--json]
```

| 引数 | 意味 |
|---|---|
| `<code>...` | 調べるサービス。依存先も調べる。`excubitor` は Excubitor 自身。省くと、Excubitor 自身と、無効でない全部のサービス |
| `--external` | 外 (Cloudflare) への読み取りの照会もする |
| `--root=<dir>` | Excubitor のフォルダ。省くと現在のフォルダ |
| `--json` | 標準出力に JSON を 1 行だけ出す |

監督役と本体が止まっていても使える。監督役へ接続せず、起動も求めない。
引数を付けない `excubitorctl` の使い方の表示には出ない (Node 版と同じ出力を保つため)。`excubitorctl preflight --help` など、
分からない引数を付けると、この口の使い方を出して 2 で終わる。

| 終了コード | 意味 |
|---|---|
| 0 | `pass`。`warn` があっても 0 |
| 1 | `fail`。不足がある |
| 2 | 引数の誤り |
| 3 | `unknown`。不足は見つからないが、確認できなかった項目がある |

`--json` を付けないときは、対象ごとに `ok` 以外の項目を並べる。

## API

`GET /api/v1/preflight?codes=<code>,<code>&external=true`

| 項目 | 内容 |
|---|---|
| 認証と認可 | 同じ PC のループバックからの直接の要求だけ。転送された要求、別のサイトからの要求は断る |
| `codes` | カンマ区切り。64 件まで、1 件は 128 文字まで。省くと CLI と同じ |
| `external` | `true` か `false`。省くと `false` |
| 同時に進める数 | 1 |
| 成功 | 200。`fail` や `unknown` があっても、検査ができたら 200 とし、本文の `result` で見分ける |

| HTTP | `error` | 発生条件 | `retryable` |
|---|---|---|---|
| 400 | `INVALID_PREFLIGHT_QUERY` | 知らない項目、重複、範囲外の値 | いいえ |
| 403 | `forbidden` ほか、既存のループバック検査の値 | 許可の無い接続元 | いいえ |
| 409 | `PREFLIGHT_BUSY` | 別の検査が進行中 | はい |
| 503 | `PREFLIGHT_UNAVAILABLE` | 検査そのものを続けられない | はい |

`/health` の経路には足さない。画面が使う `POST /api/v1/launch/preflight` とは別の口で、その形は変えない。

## JSON

```json
{
  "schema": "excubitor.preflight/1",
  "result": "fail",
  "ok": false,
  "checked_at": "2026-01-01T00:00:00.000Z",
  "environment": "caller",
  "external": false,
  "summary": {"targets": 1, "ok": 7, "warn": 0, "unknown": 0, "fail": 2},
  "targets": [
    {
      "kind": "service",
      "code": "demo",
      "runtime": "native",
      "requested": true,
      "result": "fail",
      "checks": [
        {"id": "env.required", "status": "fail", "subject": "DATABASE_URL", "message": "必須の環境変数が Vault に紐付いていない"},
        {"id": "port.in_use", "status": "ok", "subject": "service:8080", "message": "空き"}
      ]
    }
  ]
}
```

| 項目 | 内容 |
|---|---|
| `schema` | 形の版。項目の追加では変えず、意味の変更や削除で数字を上げる。知らない項目は読み飛ばす |
| `ok` | `result` が `pass` のときだけ `true` |
| `environment` | `caller` (CLI の環境変数) か `backend` (本体の環境変数) |
| `summary` | `targets` は対象の数。残りは、頼まれた対象の項目を状態ごとに数えたもの |
| `kind` | `excubitor` か `service` |
| `requested` | 頼まれた対象なら `true`、依存先として足したものは `false` |
| `id` | 機械が見分ける名前。[検査の一覧](../feature/startup-preflight.md#サービスの検査)のとおり |
| `subject` | 何についての結果か (環境変数の名前、パス、`役割:port` など)。無ければ空文字 |
| `message` | 人が読む文。文面は契約に含めない |

秘密の値、復号した内容、外からの応答の本文は、どの項目にも入れない。
