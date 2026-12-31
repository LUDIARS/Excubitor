---
title: 起動の組と project の API
type: interface
service: excubitor
domain: launch
status: draft
---

# 起動の組と project の API

一緒に起動するサービスの選択、project ごとの一覧、拠点ごとの上書き、catalog の表示の項目を扱う API を定める。
まとめて起動、停止、確認する API は[一覧](README.md)から引く。
起動の仕組みは [launcher](../plan/launcher.md)、画面からの設定の意味は [service-overview](../feature/service-overview.md#SPEC-EX-SERVICE-SETTINGS) に置く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f に、枝 `native/api-1`〜`native/api-12` の直しを足したもの (2026-12-25、コードを読んだだけで、動かしていない)

この文書の `state` は、最後の死活の記録があればその結果 (`running` か `stopped`)、無ければサービスの記録の値、それも無ければ `unknown` である。
[`service.list.read`](services.md#servicelistread) の `state` とは作り方が違い、`crashed` のサービスがここでは `stopped` になりうる。

## launch.plan.read

| 項目 | 内容 |
|---|---|
| 目的 | 画面が、起動の組の選択と、選べるサービスを表示する |
| 口 | `GET /api/v1/launch/plan?tier=` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `browser` (Dashboard、Monitor) |

要求: `tier` (query、任意)。`saas`、`infra`、`personal`、`local-app` をカンマで区切る。知らない名前は捨て、一つも残らなければ絞らない。
成功の `data`:

| 項目 | 型 | 内容 |
|---|---|---|
| `profile` | `{configured, auto_launch, selection:文字列[], updated_at:ミリ秒か null}` | 保存した選択 |
| `tiers` | 文字列の配列 | 上の 4 つ |
| `projects` | `{project_code, services[]}` の配列 | catalog の順 |
| `projects[].services[]` | object | `code`、`name`、`project_code`、`component`、`description`、`runtime`、`tier`、`disabled`、`monitor_only`、`startable`、`start_tier` (整数)、`state`、`selected`、`autostart`、`depends_on`、`uses_corpus`、`allow_hot_reload`、`start_script`、`has_vestigium`、`log_path`、`port`、`frontend_port`、`backend_port`、`ports`、`frontend_url`、`subdomain`、`domain` |

`uses_corpus` と `autostart` は、拠点の上書きを入れた、実際に使う値。`autostart_pref` は `autostart` の上書きそのもので、無ければ null。Node 版の `autostart` は catalog の値のままで、`autostart_pref` は無い。
固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| `tier=saas,foo` | `saas` だけ |
| `tier=foo` | 全部 |

## launch.profile.save

| 項目 | 内容 |
|---|---|
| 目的 | 画面が、この PC と一緒に起動するサービスの選択を保存する |
| 口 | `PUT /api/v1/launch/profile` |
| 認証と認可 | 共通 |
| 副作用 | あり。選択を全部置き換える。サービスの起動や停止はしない |
| 使う相手 | `browser` (Monitor) |

要求: `selection` (文字列の配列、必須)、`auto_launch` (真偽、任意、既定 `true`)。サービスがあるかどうかと、重なりは確かめない。
成功の `data`: `ok` と `profile`。`profile` は `{configured, auto_launch, selection, updated_at}` で、`launch.plan.read` の `profile` と同じ形。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_body` | 0 | 型が違う、`selection` が無い。`detail` に理由 | 要求を直す |

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| 未設定、設定済み | 正しい要求 | 後から来た方で全部置き換える | 設定済み | 200 | 可。同じ要求は同じ結果 |

`auto_launch` を省くと、前が `false` でも `true` に戻る。

| 入力・状況 | 期待結果 |
|---|---|
| `{"selection":[]}` | 200。何も選ばない設定として保存する (`configured` は `true`) |
| `{"selection":"a"}` | 400 `invalid_body` |

## project.list.read

| 項目 | 内容 |
|---|---|
| 目的 | project ごとに、部品と今の状態をまとめて読む |
| 口 | `GET /api/v1/projects` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `browser` (Dashboard、Monitor、Catalog、Logs、Function Metrics)、`concordia` (Discord の `/ex-run`、`/ex-reboot`。待ちは 5 秒) |

要求: 無し。
成功の `data`: `projects` の配列。要素は `project_code`、`project_name` (今は `project_code` と同じ)、`components`。`components` の要素:

| 項目 | 型 | 内容 |
|---|---|---|
| `launch.plan.read` の項目 | | `start_tier`、`selected`、`startable`、`depends_on` を除く |
| `git` | `{branch, hash, dirty}` | `dirty` は真偽か null |
| `package_version`、`docker_id` | 文字列か null | |
| `last_seen_at`、`health_checked_at` | ミリ秒か null | |
| `health_ok`、`health_reason`、`health_detail` | 真偽か null、文字列か null ×2 | |
| `downtime_24h` | object か null | [`service.liveness.read`](services.md#servicelivenessread) の `downtime` と同じ形 |
| `host` | null | いつも null |

`concordia` は `project_code`、`project_name` と、`components[]` の `code`、`name`、`project_code`、`component`、`runtime`、`state`、`disabled`、`monitor_only` を当てにしている。
固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 表示の項目がそろった project と、そろわない project | そろった方が先。次に最後に見た時刻、名前の順 |

## service.corpus-pref.save

| 項目 | 内容 |
|---|---|
| 目的 | この拠点で、サービスが Corpus を使うかどうかを上書きする |
| 口 | `PUT /api/v1/services/:code/corpus-pref` |
| 認証と認可 | 共通 |
| 副作用 | あり。上書きを書く。起動中のサービスは変えない |
| 使う相手 | `browser` (Monitor) |

要求: `code` (path、必須)、`uses_corpus` (必須、真偽か null)。null は上書きを消し、catalog の値へ戻す。
成功の `data`: `ok`、`code`、`uses_corpus` (渡した値)。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `not_found` | 0 | catalog に無い | 一覧で確かめる |
| 400 | `invalid_body` | 0 | 項目が無い、真偽でも null でもない。`detail` は付かない | 要求を直す |

同じ要求は何度送っても同じ結果になる。

| 入力・状況 | 期待結果 |
|---|---|
| `{"uses_corpus":null}` | 200。以後は catalog の値を使う |
| `{}` | 400 `invalid_body` |

## service.autostart-pref.save

| 項目 | 内容 |
|---|---|
| 目的 | この拠点で、サービスを自動で起動するかどうかを上書きする |
| 口 | `PUT /api/v1/services/:code/autostart-pref` |
| 認証と認可 | 共通 |
| 副作用 | あり。上書きを書く。効くのは次に監督役が自動起動を決める時で、今は起動も停止もしない |
| 使う相手 | 見つからない (Revisor の catalog の注記に、手で呼ぶ手順がある) |

要求: `code` (path、必須)、`autostart` (必須、真偽か null)。null は catalog の値へ戻す。
成功の `data`: `ok`、`code`、`autostart` (渡した値)。エラーは `service.corpus-pref.save` と同じ。同じ要求は何度送っても同じ結果になる。
今の上書きは、`launch.plan.read` と `project.list.read` の `autostart_pref` で読む。

| 入力・状況 | 期待結果 |
|---|---|
| `{"autostart":true}` | 200。`launch.plan.read` の `autostart` と `autostart_pref` が `true` になる |

## service.catalog-info.save

| 項目 | 内容 |
|---|---|
| 目的 | 画面が、サービスの project、サブドメイン、公開 URL を、そのサービスの catalog に書く |
| 口 | `PUT /api/v1/services/:code/catalog-info`。チェーン (未実装) |
| 版 | 1。項目の追加は互換 |
| 認証と認可 | 共通。信頼の一覧に載っていない catalog には書かない |
| 副作用 | あり。**サービスのリポジトリにある** catalog のファイルを書き換え、catalog を全部読み直す。commit はしない |
| 使う相手 | `browser` (Monitor、Overview の設定) |
| `waitMs` | 1000 |
| `timeoutMs` | 90000。Node の子の読み直しの上限 60 秒に、書き込みと自分の読み直しの 30 秒を足した。30 秒は目標の値 |
| `retainMs` | 3600000 |
| `durable` | `true` |
| `cancel` | `none` |
| 同時に進める数 | 目標は全体で 1、超えたら `CHAIN_BUSY` |

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `project_code` | 文字列か null | 任意 | 前後の空白を除いて 1〜80 文字 |
| `subdomain` | 文字列か null | 任意 | 120 文字まで。小文字にし、末尾の `.` を取った後、英小文字・数字・`-` の 1〜63 文字で、両端は英数字 |
| `frontend_url` | 文字列か null | 任意 | 300 文字まで。`http` か `https`。scheme が無ければ `https` を付け、`#` 以降を落とす |

省いた項目は変えない。null と空文字は、その行を catalog から消す。`subdomain` を渡すと、`domain` も `<subdomain>${DOMAIN_ROOT}` に書き換える。

```text
catalog-info
├─ catalog-write                         ファイルを書き換える
├─ catalog-reload  after catalog-write   自分が読み直す
└─ node-reload     after catalog-reload  Node の子に読み直させる (移行の間だけ)
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 上限 |
|---|---|---|---|---|---|---|
| `catalog-write` | - | 必須 | `updated:map` (書いた値) | `value-invalid`、`catalog-not-owned`、`catalog-untrusted` (再試行不可)、`write-failed` (再試行可)。副作用は残らない | 自分 | 5 秒 |
| `catalog-reload` | `catalog-write` | 必須 | `services:整数` | `catalog-unreadable` (再試行不可)。`effect` は `none`。前の catalog を使い続ける | 自分 | 25 秒 |
| `node-reload` | `catalog-reload` | 任意 | なし (相手が値を返さない) | `node-unavailable` (再試行可) | Node の子 | 60 秒 |

- 深さは 2、単位の数は 4。並列の兄弟は無い。
- `catalog-write` が終わった後の失敗では、ファイルの変更が残る。`updated` を見て、直すか元に戻す。

成功の `data`: `code`、`updated` (渡した項目と、書いた値か null)。`pending` の間は入れない。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `not_found` | 0 | catalog に無い | 一覧で確かめる |
| 400 | `invalid_body` | 0 | 型か長さが違う。`detail` に理由 | 要求を直す |
| 400 | `catalog_info_update_failed` | 0 | 値の形が違う、ファイルが見つからない、信頼していない、書けない。`message` に理由。書いた後の読み直しだけに失敗したときは 200 で、`warning` が `catalog_reload_failed`、`message` に理由 | 目標では単位の `error.kind` で分ける |

固有の状態は無い。受付、読み直し、期限は[チェーンの状態と操作](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作)に従う。

| 入力・状況 | 期待結果 |
|---|---|
| 読み直しまで 1 秒以内に終わる | `succeeded` の応答一つ |
| Node の子の読み直しに 5 秒かかる | 1 秒で `pending`。`catalog-write` の `updated` が入っている。5 秒で push |
| `{"subdomain":"a b"}` | `catalog-write` は `failed` (`value-invalid`)。ファイルは変わらない |
| 書いた後、別の catalog が壊れていて読めない | `catalog-reload` は `failed`、根は `failed`。ファイルの変更は残る |
| Node の子が答えない | `node-reload` は `failed`、根は `succeeded` |

| 切り替え | 内容 |
|---|---|
| 今の口 | Node の子の読み直しまで待って 200 か 400。子の失敗は記録に残すだけ |
| 今の相手 | `browser` |
| 変わること | 書けたのに読み直せなかったことが、書けなかったことと分かれる |
| 並べて動かす間 | 画面を替えるまで今の口を残す。Node の子が無くなれば `node-reload` は消え、残りが規定時間に収まるなら単発へ変える |
