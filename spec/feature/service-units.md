# サービスの操作の単位 {#SPEC-EX-SERVICE-UNITS}

サービスの起動、停止、再起動を、監督役が単位ごとに知らせる仕組み。C++ 版 (`native/`) だけにある。
どの単位が何を返し、何で失敗するかは [定義書](../interface/service-control.md#サービスの操作に共通すること) が正本である。
ここには、監督役と本体の間の運び方を書く。使うのは、画面からの[サービスの作業チェーン](service-chain.md)だけ。今の `control` は変わらない。

## 運び方 (IPC の版 2)

監督役の[ローカル制御](../interface/cli.md)と同じ接続、同じ要求で、`protocol_version` を `2` にする。
受けるのは、サービスへの `start`、`stop`、`restart` で、`dispatch` が `execute` のものだけ。ほかは `INVALID_REQUEST` で断る。

監督役は、終わるまで一行ずつ返す。

| 行 | 中身 |
|---|---|
| 途中 | `{"protocol_version":2, "operation_id", "state":"running", "units":[変わった単位]}` |
| 最後 | 版 1 と同じ形で、`state` は `completed` か `failed`。`payload.kind` は `service-operation`、`payload.value` に結論と全部の `units` |

版 2 を知らない監督役は、何もせずに `INVALID_REQUEST` を返す。呼ぶ側は版 1 で頼み直せる。

## 一行の形

| 項目 | 内容 |
|---|---|
| `name` | 定義書の単位の名前 |
| `status` | `accepted`、`running`、`succeeded`、`failed`、`skipped` |
| `started_at`、`finished_at` | UNIX エポックのミリ秒 |
| `effect` | `none`、`committed`、`partial`、`unknown` |
| `result` | 成功した単位の結果 |
| `error` | `kind` と `retryable` |

並びは、動かす順のまま。前の単位が終わると次が始まり、一つ失敗すると残りは `skipped` になる。

## 受け方

- 同じサービスか、同じ checkout のサービスの操作が動いていれば、並ばせずに `SERVICE_BUSY`。毎日の更新の間は `DAILY_UPDATE_ACTIVE`。
  版 1 の操作は、今までどおり順番を待つ。版 2 が動いていれば、その後になる。
- 同じ `operation_id` は、動いていれば続きを一緒に聞き、終わっていれば前の答えを返す。仕事は一度しかしない。
  サービス、操作、`build` のどれかが違えば `OPERATION_ID_CONFLICT`。
- 聞いている相手が切れても、仕事は続ける。遅い相手が、仕事やほかの相手を待たせることは無い。

## 読み直し

最後の 100 件を `data/local-control-units.json` に残す。受けた時に書けなければ、何もせずに断る。
監督役が途中で止まった操作は、次の起動で `INTERRUPTED` になる。動いていた単位は `failed` (`interrupted`、`effect` は `unknown`)、残りは `skipped`。

今の `data/local-control-state.json` には書かない。前の版の監督役は、知らない形の答えが入った状態ファイルを読めず、起動しなくなるため。

## 受け入れ条件

- 起動は、3 回続けて死活確認が通るまで `completed` にならない。動いているサービスの起動は、確認だけをする。
- ビルドが失敗した再起動では、前のプロセスが動いたまま残る。
- 止まっているサービスの停止は、何もせずに `completed`。
- 二つ目の操作は断られ、同じ `operation_id` は同じ答えになる。
- 監督役を入れ替えた後も、終わった操作の答えを読め、途中だったものは `INTERRUPTED` になる。

試験は `native/tests/service_units_test.cpp`。
