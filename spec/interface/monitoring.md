---
title: 死活・資源・配置の API
type: interface
service: excubitor
domain: http-api
status: draft
---

# 死活・資源・配置の API

Excubitor 自身の死活、メモリと CPU、動作モード、接続先の一覧、未登録のリポジトリ、Corpus 向けの集計を読む API を定める。
死活の応答を軽く保つ規則は [service-overview の Absolute health rule](../feature/service-overview.md#SPEC-EX-HEALTH-CACHE-ONLY) に置く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f (2026-12-25、コードを読んだだけで、動かしていない)

どの API も、控えか DB を読んで答える。読取だけで、状態は変わらない。

## health.process.read

| 項目 | 内容 |
|---|---|
| 目的 | 監督役が、起動した本体が自分の起こした世代で、要求に答えられるかを確かめる |
| 口 | `GET /health` |
| 認証と認可 | 無し |
| 副作用 | なし |
| 使う相手 | `excubitor` の監督役 (1 回の待ちは 1 秒)、`concordia` (TS 版。`service` だけを見る)、`cli` (起動の確認の script) |

要求: 無し。
応答の本文は、200 でも 503 でも同じ形である。メモリの控えだけから作り、DB、ファイル、子プロセス、通信を使わない。

| 項目 | 型 | 内容 |
|---|---|---|
| `ok` | 真偽 | Node の子が答えていれば `true`。HTTP の 200 と一致する |
| `service` | 文字列 | `excubitor` |
| `version` | 文字列 | 動いている版。分かるまでは `unknown` |
| `pid`、`started_at` | 整数、ISO 8601 | この exe のもの |
| `instance_token` | 文字列か null | 監督役だけが使う値。ほかの相手は読まない。監督役が要約で照らせるときは null |
| `instance_sha256` | 文字列。無いことがある | 監督役が、自分の起動した本体かを照らす要約 |
| `safe_mode`、`log_safe_mode` | 真偽 | |
| `node_pid`、`node_ready`、`node_checked_at` | 整数か null、真偽、ISO 8601 か null | 移行中の Node の子の状態。1 秒おきに確かめる |
| `monitor_checked_at` | ISO 8601 か null | サービスの死活確認が最後に 1 周終わった時刻。監視が止まったことは、この古さで分かる |

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 503 | `node_backend_not_ready` | 1 | 子がまだ一度も答えていない、または 3 回続けて答えない | 監督役の再起動を待つ |

| 入力・状況 | 期待結果 |
|---|---|
| 起動の直後 | 503。`ok` は `false`、`node_checked_at` は null か最初の確認の時刻 |
| 子が 2 回続けて答えない | 200 のまま |
| サービスの監視だけが止まっている | 200。`monitor_checked_at` が古くなる |

## health.service.read

| 項目 | 内容 |
|---|---|
| 目的 | どのサービスにも共通の形の死活確認に答える |
| 口 | `GET /api/health` |
| 認証と認可 | 無し。`health.process.read` と同じく、共通の確認を通らない |
| 副作用 | なし |
| 使う相手 | 見つからない (AIFormat `RULE_SRE.md` §2 の共通の口) |

要求: 無し。
応答の本文は `ok` (真偽)、`service` (`excubitor`)、`version` (文字列) だけ。HTTP の 200 と 503 は `health.process.read` と同じ時に変わる。503 でも `error` は付かない。

| 入力・状況 | 期待結果 |
|---|---|
| 子が答えている | 200 `{"ok":true,"service":"excubitor","version":"..."}` |
| 子が答えない | 503 で `ok` は `false` |

## memory.summary.read

| 項目 | 内容 |
|---|---|
| 目的 | サービス、WSL、マシン全体のメモリと CPU の今の値と、漏れの疑いを見る |
| 口 | `GET /api/v1/memory/summary` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `browser` (Dashboard、Monitor、Memory)、`mcp` (`excubitor_memory_summary`) |

要求: 無し。
成功の `data`: `services` と `wsl` が配列、`host` が一つか null。並びは、漏れ、疑い、その他の順で、同じなら RSS の大きい順。要素の項目:

| 項目 | 型 | 内容 |
|---|---|---|
| `target_kind`、`target_key`、`name`、`primary_source` | 文字列 | 種類は `service`、`wsl`、`host`。源は `process`、`docker`、`wsl`、`host` |
| `rss_bytes`、`cpu_pct`、`pid`、`sampled_at` | 数か null ×3、ミリ秒 | 最後の採取 |
| `heap_used_bytes`、`heap_total_bytes`、`external_bytes`、`array_buffers_bytes` | 数か null | サービスが自分で答える値がある時だけ |
| `detail` | object か null | 源ごとの付け足し |
| `leak` | `{verdict, slopeBytesPerHour, monotonicRatio, baselineBytes, latestBytes, samples, spanMs}` | `verdict` は `insufficient`、`ok`、`suspect`、`leaking`。`host` は常に `insufficient` |
| `spark`、`cpu_spark` | `{t, rss}[]`、`{t, cpu}[]` | 間引いて最大 81 点 |
| `budget` | `{rss_budget_bytes, cpu_budget_pct, rss_ok, cpu_ok, ok}` | 上限の宣言と判定。無ければ null |

固有のエラーは無い。対象ごとに系列を一回ずつ DB から読むので、応答の時間は対象の数に比例する。

| 入力・状況 | 期待結果 |
|---|---|
| 採取が 8 点に満たない | `leak.verdict` は `insufficient` |
| 採取がまだ無い | 200。`services` と `wsl` は空、`host` は null |

## memory.series.read

| 項目 | 内容 |
|---|---|
| 目的 | 一つの対象の、メモリと CPU の時系列を読む |
| 口 | `GET /api/v1/memory/series` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない (画面に読む関数はあるが、どの頁からも呼んでいない) |

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `key` | 文字列 | 必須 | サービスの `code`、WSL の対象、マシンの名前 |
| `kind` | 文字列 | 任意 | `service` (既定)、`wsl`、`host`。値は確かめない |
| `window_min` | 数 | 任意 | 1〜1440 に丸める。既定 120 |
| `source`、`instance_id` | 文字列 | 任意 | 空文字は省いたのと同じ |

成功の `data`: `kind`、`key`、`window_min`、`source` (文字列か null)、`series`。`series` の要素は `t` (ミリ秒) と、`rss`、`heap_used`、`heap_total`、`external`、`array_buffers`、`cpu` (どれも数か null)。古い順。点の数に上限は無い。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `key_required` | 0 | `key` が無いか空 | `key` を付ける |

| 入力・状況 | 期待結果 |
|---|---|
| 知らない `key` か `kind` | 200。`series` は空 |

## system.info.read

| 項目 | 内容 |
|---|---|
| 目的 | 画面が、動作モードと版を表示する |
| 口 | `GET /api/v1/system` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `browser` (App) |

要求: 無し。
成功の `data`: `service` (`excubitor`)、`safe_mode`・`log_safe_mode`・`service_mode` (真偽)、`runtime_version` (文字列か null)、
`build_version` (null か `{project_code, major, minor, patch, version, patch_source, git_hash}`。`patch_source` は `env`、`git`、`fallback`)。
`runtime_version` は起動した時の版、`build_version` は手元の checkout から 60 秒おきに読み直す版である。
固有のエラーは無い。

| 入力・状況 | 期待結果 |
|---|---|
| 起動してから更新を取り込んだ | `runtime_version` は前のまま、`build_version.version` が進む |

## topology.env.read

| 項目 | 内容 |
|---|---|
| 目的 | catalog から導いた、サービス間の接続先の環境変数を読む |
| 口 | `GET /api/v1/topology` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `browser` (Genius の設定)、`concordia` (`GENIUS_URL` だけ。`catalog_snapshot.provides` に置き換え記号が残る時) |

要求: 無し。
成功の `data`: `env` が、名前と文字列の組。port のあるサービスごとに `<CODE>_PORT` と `<CODE>_URL`、さらに catalog の `provides` の名前。
名前の英数字以外は `_` になる。host は、その拠点の設定が無ければ `localhost`。秘密の値は入らない。
固有のエラーは無い。拠点の host の設定が読めなければ、それを使わずに答え、警告を記録に残す。

| 入力・状況 | 期待結果 |
|---|---|
| `provides` に `${host}` と `${port}` がある | 展開した値を返す |
| 名前が無い | その key が無い。`concordia` は「宣言されていない」と読む |

## discovery.candidates.read

| 項目 | 内容 |
|---|---|
| 目的 | 作業フォルダにあって catalog に無いリポジトリと、catalog にあってフォルダが無いサービスを見つける |
| 口 | `GET /api/v1/discovery` |
| 認証と認可 | 共通 |
| 副作用 | なし。控えが 30 秒 (`EXCUBITOR_DISCOVERY_CACHE_MS`) より古ければ、裏で走査を始める |
| 使う相手 | `browser` (Monitor) |

要求: 無し。
成功の `data`:

| 項目 | 型 |
|---|---|
| `candidates` | `{name, path, hasPackageJson, hasComposeFile, hasDevScript, suggestedRuntime, remote}` の配列。`suggestedRuntime` は `docker-compose`、`node`、`unknown`、`remote` は文字列か null |
| `missing` | `{code, repoDir}` の配列 |
| `scannedRoot` | 文字列 |

固有のエラーは無い。走査を待たずに控えを返すので、古い内容がありうる。走査中かどうかと、走査した時刻は応答に無い。

| 入力・状況 | 期待結果 |
|---|---|
| 起動の直後で、最初の走査が終わっていない | 200。`candidates` と `missing` は空。走査が終わった後の要求で中身が出る |

## hub.manifest.read

| 項目 | 内容 |
|---|---|
| 目的 | Corpus が、Excubitor の持つデータ、操作、画面の宣言を読む |
| 口 | `GET /.well-known/corpus-service.json` |
| 認証と認可 | 無し。`/api/` の外なので、共通の Host・Origin・Access の確認を通らない。宣言の `auth` は `none` |
| 副作用 | なし |
| 使う相手 | `corpus` |

要求: 無し。
成功の本文: `service`、`displayName`、`version` (動いている版。分からなければ `unknown`)、`corpusApi` (1)、`health` (`/api/hub/health`)、`data[]` (`id`、`path`、`scope`、`title`)、`actions[]`、`panels[]`、`auth`。
`data` は `summary`、`services`、`apps`、`errors`、`app-control`。`actions` は `app-launch` と `app-stop` で、どちらも `POST /api/v1/services/:code/control` を指す。
固有のエラーは無い。

| 入力・状況 | 期待結果 |
|---|---|
| Corpus が port を探しに来る | 200。`service` は `excubitor` |

## hub.health.read

| 項目 | 内容 |
|---|---|
| 目的 | Corpus が、Excubitor に届くかを確かめる |
| 口 | `GET /api/hub/health` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `corpus` (待ちは 5 秒。HTTP の状態だけを見る) |

要求: 無し。成功の `data`: いつも `{"status":"up","service":"excubitor"}`。固有のエラーは無い。
本体が要求を受けられることだけを示す。`/health` が 503 の間も 200 を返す。

| 入力・状況 | 期待結果 |
|---|---|
| Node の子が止まっている | 200 のまま |

## hub.summary.read

| 項目 | 内容 |
|---|---|
| 目的 | Corpus の画面に、サービスとエラーの数を出す |
| 口 | `GET /api/hub/summary` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `corpus` (宣言の `summary`) |

要求: 無し。
成功の `data`: `service`、`services_total`、`up`、`down`、`unknown`、`open_errors` (どれも整数。`service` だけ文字列)。
`up` は `state` が `running`、`unknown` は `state` が無いか `unknown`、`down` は残り全部で、`pending` も入る。固有のエラーは無い。

| 入力・状況 | 期待結果 |
|---|---|
| 起動中 (`pending`) のサービスが一つ | `down` に数える |

## hub.services.read

| 項目 | 内容 |
|---|---|
| 目的 | Corpus の画面に、サービスの一覧を出す |
| 口 | `GET /api/hub/services` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `corpus` (宣言の `services`) |

要求: 無し。
成功の `data`: `services` の配列。要素は `code`、`name`、`state` (無ければ `unknown`)、`port` (整数か null)。
`port` は `service.list.read` の `port` と同じで、catalog に宣言があればその値、無ければ前に観測した値。固有のエラーは無い。

| 入力・状況 | 期待結果 |
|---|---|
| catalog に宣言が無く、一度も観測していない | `port` は null |
| 宣言と違う番号を前に観測していた | 宣言の値 |

## hub.apps.read

| 項目 | 内容 |
|---|---|
| 目的 | Corpus の画面に、手元で起動できるアプリを出す |
| 口 | `GET /api/hub/apps` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `corpus` (宣言の `apps` と、画面の部品 `local-apps`) |

要求: 無し。
成功の `data`: `apps` の配列。catalog の `runtime` が `app` のものだけ。要素は `code`、`name`、`app_kind` (無ければ `native`)、`state`、`launchable` (いつも `true`)。固有のエラーは無い。

| 入力・状況 | 期待結果 |
|---|---|
| アプリの登録が無い | `apps` は空 |

## hub.errors.read

| 項目 | 内容 |
|---|---|
| 目的 | Corpus の画面に、開いているエラーを出す |
| 口 | `GET /api/hub/errors` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `corpus` (宣言の `errors`) |

要求: 無し。
成功の `data`: `errors` の配列。`state` が `open` のものを、最後に見た時刻の新しい順に 100 件まで。要素は `id`、`severity`、`summary`、`last_seen_at` (ミリ秒)、`service_code` (文字列か null)。固有のエラーは無い。
全部の数は `hub.summary.read` の `open_errors` で読む。

| 入力・状況 | 期待結果 |
|---|---|
| 開いているエラーが 150 件 | 100 件を返す。残りがあることは応答から分からない |
