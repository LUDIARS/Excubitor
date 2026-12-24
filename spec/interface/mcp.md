---
title: 同じ PC 向け MCP の API
type: interface
service: excubitor
domain: mcp-server
status: draft
---

# 同じ PC 向け MCP の API

同じ PC の AI セッションが Excubitor を操作する MCP の口を定める。HTTP の `/mcp` と、stdio の `ex-native mcp` の 2 つがあり、
ツールは同じ。claude.ai から来る口は別で、[remote-mcp.md](remote-mcp.md) に書く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f (2026-12-25、コードを読んだだけで、動かしていない)

ツールはどれも、Excubitor 自身の HTTP の口 (`127.0.0.1:17332`) を呼ぶ薄い窓口である。状態、認可、副作用は口の側が持ち、
ここでは重ねて定めない。

## JSON-RPC の error

`/mcp`、stdio、リモート MCP の `/mcp` に共通する。error は 4 つの段で形が違う。

| 段 | 形 | 出るとき |
|---|---|---|
| 入口 (17332 だけ) | HTTP 403・401・415 と `{"error":"<符号>"}`。JSON-RPC ではない | 共通の確認に落ちた。[common.md](common.md) |
| 要求 | HTTP 4xx と `{"jsonrpc":"2.0","error":{"code","message"},"id":null}` | 下の表 |
| method | HTTP 200 の SSE の中で `{"jsonrpc":"2.0","id":<要求の id>,"error":{"code","message"}}` | 下の表 |
| ツール | 成功の `result` の中で `isError: true`。文は `content[0].text` | ツールが失敗した、引数が合わない、ツールが無い |

| HTTP | `code` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | -32700 | 0 | 本文が JSON でない、または JSON-RPC の形でない | 要求を直す |
| 400 | -32600 | 0 | `initialize` をほかのメッセージと一緒に送った | 分けて送る |
| 400 | -32000 | 0 | `mcp-protocol-version` が下の版のどれでもない | 版を直す |
| 405 | -32000 | 0 | GET か DELETE | POST を使う |
| 406 | -32000 | 0 | `Accept` に `application/json` と `text/event-stream` の両方が無い | 両方を書く |
| 415 | -32000 | 0 | `content-type` が `application/json` でない。17332 では先に入口の `json_required` が答える | 直す |
| 200 | -32601 | 0 | 知らない method | 直す |
| 200 | -32603 | 0 | `params` の形の誤り、task の指定、処理中の例外 | 直す |

- 引数の誤りは error にならない。`isError: true` で `MCP error -32602: Input validation error: ...` を返す。
  スキーマに無い項目は、誤りにせずに捨てる。
- **HTTP の口が 4xx・5xx で断っても、`isError` が付かないツールがある。** POST を呼ぶ 4 つ
  (`excubitor_control_service`、`excubitor_update_service`、`excubitor_request_operation`、`excubitor_cf_tunnel_routes` の変更) は、
  断りの本文をそのまま成功として返す。呼ぶ側は本文の `ok` と `error` を見る。

## mcp.call

| 項目 | 内容 |
|---|---|
| 目的 | 同じ PC の AI セッションが、MCP の Streamable HTTP で Excubitor のツールを使う |
| 口 | `POST /mcp`。セッションを持たない。`GET /mcp` と `DELETE /mcp` は 405 |
| 答え方 | 呼ぶツールに従う。応答は SSE で、1 つの要求に 1 つの `message` |
| 認証と認可 | 共通。SSH のツールは、`Host` が loopback のときだけ出る。AWS のツールは、加えて接続元が loopback で、中継のヘッダーが無いときだけ出る |
| 副作用 | 呼ぶツールに従う |
| 使う相手 | AI のセッション (Claude Code)。Excubitor が起動時に、`EXCUBITOR_ARS_ROOT` の `.mcp.json` へ自分の口を書く |

要求の本文は JSON-RPC 2.0 のメッセージ一つか、その配列。答える method は `initialize`、`ping`、`tools/list`、`tools/call`。
版は `2025-11-25`、`2025-06-18`、`2025-03-26`、`2024-11-05`、`2024-10-07`。知らない版の `initialize` には `2025-11-25` で答える。

| 応答 | 形 |
|---|---|
| 要求がある | 200 `text/event-stream`。`event: message` と、`data:` に JSON-RPC の応答。配列なら順番に一つずつ |
| 通知と応答だけ | 202、本文は空 |
| 待つ間 | 15 秒ごとに `: keepalive` |

error は[上の表](#json-rpc-の-error)。

読み手が切れると、0.5 秒以内に気付いて、ツールが呼んでいる HTTP の要求も切る。口がすでに受け付けた操作 (起動、更新など) は、
最後まで進む。

| 入力・状況 | 期待結果 |
|---|---|
| `tools/list` | 出せるツールの全部を一度に返す。ページは無い |
| `tools/call` に 20 秒かかる | 15 秒で `: keepalive`、終わりに `message` が一つ |
| `DELETE /mcp` を `content-type` なしで送る | 405 ではなく、入口の 415 `json_required` |

## mcp.stdio

| 項目 | 内容 |
|---|---|
| 目的 | HTTP を使わない MCP のクライアントが、同じツールを使う |
| 口 | CLI `ex-native mcp`。標準入力と標準出力で、1 行に JSON-RPC のメッセージ一つ |
| 答え方 | 呼ぶツールに従う |
| 認証と認可 | OS の利用者。呼ぶ先は `127.0.0.1` の `EXCUBITOR_PORT` (既定 17332)。SSH と AWS のツールも、いつも一覧に出る |
| 副作用 | 呼ぶツールに従う |
| 使う相手 | `cli`。リポの `.mcp.json` は TS 版 (`src/mcp/server.ts`) を指す |

HTTP の口と違う点:

- 要求は並べて動かす。同じ `id` が進行中なら、終わるのを待つ。応答の順は決まっていない。
- 読めない行、配列 (まとめ送り) は、error を返さずに捨てる。
- `notifications/cancelled` は応答を捨てるだけで、呼んでいる HTTP の要求は止めない。
- 入力が閉じたら、進行中のツールが終わるまで待ってから終わる。

| 入力・状況 | 期待結果 |
|---|---|
| Excubitor が動いていない | `isError: true` で「接続できません」。プロセスは終わらない |

## ツールの表

一行が一つの API である。中身は右の口と同じなので、要求の値域、応答、error、チェーンの形は口の定義に従う。リンクの無い
口の定義は[一覧](README.md)から引く。名前の前の `excubitor_` は省いた。`*` は必須の引数。

「待つ上限」は、ツールが HTTP の口を待つ時間である。300 秒は、口を定めずに使う既定の値。過ぎると、
SSH・AWS・担保のツール以外は「Excubitor backend に接続できません」と答える。**この文は、口が動き続けている場合にも出る。**

| 名前 | ツール | 引数 | 呼ぶ口 | 待つ上限 | 答え方 | 副作用 |
|---|---|---|---|---|---|---|
| `mcp.site-coverage` | `site_coverage` | `action`* (`list`・`set`)、`code`、`covered` (真偽か null) | `GET /api/v1/federation/coverage`、`PUT /api/v1/federation/coverage/:code` ([federation.md](federation.md#federationcoverageupdate)) | 10 秒 | 単発 | `set` だけあり |
| `mcp.terminal-connections` | `terminal_connections` | 無し | [`GET /api/v1/terminal/profiles`](terminal.md#terminalprofilelist) | 130 秒 | 単発 | なし |
| `mcp.terminal-exec` | `terminal_exec` | `id`* (UUID)、`command`* (1〜16384 文字)、`timeoutMs` (1000〜120000、既定 30000) | [`POST /api/v1/terminal/profiles/:id/exec`](terminal.md#terminalcommandrun) | 130 秒 | チェーン (運び方は未確定) | あり |
| `mcp.aws-compute-submit` | `aws_compute_submit` | `target_id`*、`job_id`*、`runner`*、`deadline`* (時差付きの時刻)、`inputs` (文字列の map) | [`POST /api/v1/aws-compute/jobs`](aws-compute.md#awsjobsubmit) | 10 秒 | チェーン (運び方は未確定) | あり |
| `mcp.aws-compute-status` | `aws_compute_status` | `operation_id`* (UUID) | [`GET /api/v1/aws-compute/jobs/:id`](aws-compute.md#awsjobread) | 10 秒 | 単発 | なし |
| `mcp.aws-compute-cancel` | `aws_compute_cancel` | `operation_id`* (UUID) | [`POST /api/v1/aws-compute/jobs/:id/cancel`](aws-compute.md#awsjobcancel) | 10 秒 | 単発 | あり |
| `mcp.aws-compute-list` | `aws_compute_list` | `active`、`limit` (1〜100、既定 50)、`offset` (0〜1000000) | [`GET /api/v1/aws-compute/jobs`](aws-compute.md#awsjoblist) | 10 秒 | 単発 | なし |
| `mcp.list-services` | `list_services` | 無し | [`GET /api/v1/services`](services.md#servicelistread) | 300 秒 | 単発 | なし |
| `mcp.service-detail` | `service_detail` | `code`* | [`GET /api/v1/services/:code`](services.md#servicedetailread) | 300 秒 | 単発 | なし |
| `mcp.recent-logs` | `recent_logs` | `code`、`codes`、`limit` (1〜5000) | `code` があれば [`GET /api/v1/services/:code/logs/recent`](logs.md#logservicerecent)、無ければ [`GET /api/v1/logs/recent`](logs.md#logallrecent) | 300 秒 | 単発 | なし |
| `mcp.query-logs` | `query_logs` | `from`*、`to`*、`codes`、`level`、`contains` (1000 文字まで)、`limit` (1〜5000) | [`GET /api/v1/logs/query`](logs.md#loghistoryquery) | 300 秒 | チェーン (運び方は未確定) | なし |
| `mcp.llm-logs` | `llm_logs` | `codes`、`limit` (1〜5000) | [`GET /api/v1/logs/llm`](logs.md#logllmrecent) | 300 秒 | 単発 | なし |
| `mcp.ports` | `ports` | 無し | [`GET /api/v1/ports`](services.md#portreportread) | 300 秒 | 単発 | なし |
| `mcp.error-tasks` | `error_tasks` | `state` | [`GET /api/v1/error-tasks`](errors.md#errortasklist) | 300 秒 | 単発 | なし |
| `mcp.control-service` | `control_service` | `code`*、`action`* (`start`・`stop`・`restart`) | `POST /api/v1/services/:code/control` | 300 秒 | チェーン (運び方は未確定) | あり |
| `mcp.update-service` | `update_service` | `code`*、`install`、`restart` (真偽) | `POST /api/v1/services/:code/update` | 300 秒 | チェーン (運び方は未確定) | あり |
| `mcp.check-updates` | `check_updates` | `fetch` (真偽) | `GET /api/v1/updates` | 300 秒 | 単発 (控えを返す) | `fetch` のとき、裏で git の取得が始まる |
| `mcp.branch-status` | `branch_status` | `code`* | `GET /api/v1/services/:code/branches` | 300 秒 | チェーン (運び方は未確定) | なし |
| `mcp.memory-summary` | `memory_summary` | 無し | [`GET /api/v1/memory/summary`](monitoring.md#memorysummaryread) | 300 秒 | 単発 | なし |
| `mcp.federation-services` | `federation_services` | 無し | `GET /api/v1/federation/services` ([federation.md](federation.md#federationservicelist)) | 300 秒 | 単発 | なし |
| `mcp.federation-mesh` | `federation_mesh` | 無し | `GET /api/v1/federation/mesh` ([federation.md](federation.md#federationmeshread)) | 300 秒 | 単発 | なし |
| `mcp.request-operation` | `request_operation` | `target`* (サービスコードか `excubitor`)、`action`*、`peer_id` | `POST /api/v1/operations`、`peer_id` があれば `POST /api/v1/peers/:id/operations` ([operations.md](operations.md)) | 300 秒 | チェーン (運び方は未確定) | あり |
| `mcp.operation-status` | `operation_status` | `operation_id`*、`peer_id` | `GET /api/v1/operations/:id`、`peer_id` があれば `GET /api/v1/peers/:id/operations/:opId` ([operations.md](operations.md)) | 300 秒 | 自分のは単発、`peer_id` があればチェーン (運び方は未確定) | なし |
| `mcp.cf-tunnel-routes` | `cf_tunnel_routes` | `action`* (`list`・`add`・`remove`)、`tunnel`、`hostname`、`service`、`path`、`remove_dns`、`remove_access`、`access_service` | 下 | 口ごとに 300 秒 | チェーン (運び方は未確定) | `add`・`remove` だけあり |
| `mcp.list-peers` | `list_peers` | 無し | `GET /api/v1/peers` ([federation.md](federation.md#federationpeerlist)) | 300 秒 | 単発 | なし |

- 使う相手は、どれも AI のセッション。本文を送るツールと `mcp.site-coverage` は、`x-excubitor-actor: mcp` を付ける。SSH と AWS の
  ツールは付けない。
- `mcp.site-coverage` は、応答を `{ "status", "data" }` に包む。ほかは口の応答の本文をそのまま文字列にする。
- SSH・AWS・担保のツールは、口が 2xx 以外で答えると、本文に `isError: true` を付けて返す。SSH は、応答を受け取れなければ
  「相手での完了は不明。自動で送り直さない」と返す。
- ほかの GET のツールは、口が 2xx 以外で答えると、本文を捨てて `error: GET <path> → <番号>` だけを返す。

### cf_tunnel_routes の呼び方

| `action` | 呼ぶ口 (この順) |
|---|---|
| `list` | [`GET /api/v1/cf-tunnel/routes`](cloudflare.md#cf-tunnelroutelist) |
| `add` | [`POST /api/v1/cf-tunnel/routes`](cloudflare.md#cf-tunnelrouteadd)。`hostname` と `service` が必須 |
| `remove` | [`POST /api/v1/cf-tunnel/routes/remove`](cloudflare.md#cf-tunnelrouteremove) → `remove_dns` なら [`POST /api/v1/cf-tunnel/dns/remove`](cloudflare.md#cf-tunneldnsremove) → `remove_access` なら [`POST /api/v1/cf-access/apps/remove`](cloudflare.md#cf-accessappremove) |

`remove` は `{ route, dns?, access? }` を返す。前の口が 4xx・5xx で断っても次へ進む。接続できなかったときだけ、そこで止まり、
済んだ分の結果は返らない。

### 切り替え

チェーンのツールに共通する。

| 項目 | 内容 |
|---|---|
| 今の口 | 上の表。口が終わるまで SSE か stdio を開いたまま待ち、300 秒 (SSH は 130 秒) で諦める |
| 今の相手 | AI のセッション。ほかのリポの呼び出しは見つからない |
| 変わること | `waitMs` で口の封筒を `pending` のままツールの結果として返す。続きの読み方は未確定 (MCP で運ぶ形が決まっていない) |
| 並べて動かす間 | 口がチェーンに移るまで今の動きを残す。読み直しのツールを足した後に消す |
