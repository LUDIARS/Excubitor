---
title: 公開の入口の見張りと安全の報告 の API
type: interface
service: excubitor
domain: intrusion
status: draft
---

# 公開の入口の見張りと安全の報告 の API

公開の入口の状態、毎日の防御の見張り、サービスごとの安全の報告を扱う。業務の意味は
[intrusion-monitor.md](../feature/intrusion-monitor.md)、[security-defense-daily.md](../feature/security-defense-daily.md)、
[security-reports.md](../feature/security-reports.md) に置く。入口の口そのものは [viewer.md](viewer.md) に書く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f に、枝 `native/api-1`〜`native/api-12` の直しを足したもの (2026-12-25、コードを読んだだけで、動かしていない)

## 見張りが動いているときだけの口

`intrusion.status.read` と `security-report.*` は、いつでも C++ が答える。
残りの `intrusion.*` は、公開の入口の設定があり、起動が済んでいるときだけ C++ が答える。
それ以外 (設定が無い、起動の途中、起動に失敗、停止中) は「自分の route ではない」とみなし、Node の子へ渡す。
Node の側にも、今はこの route が無い (守りを C++ が持つとき、Node は作らない)。相手からは、Node の「route が無い」答えに見える。

呼ぶ側は、先に `intrusion.status.read` を読み、`state` が `unconfigured` か `starting` なら、ほかの口を呼ばない。
Node を外した後に何を返すかは決まっていない (未確定)。

## intrusion.status.read

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、入口が守られているかと、止めた事件を見る |
| 口 | `GET /api/v1/intrusion` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない |

要求: 無し

成功の `data`:

| 項目 | 型 | 内容 |
|---|---|---|
| `state` | `unconfigured`、`starting`、`armed`、`blocked` | 初めの二つでは、`state` と `coverage` のほかの項目は無い |
| `coverage` | 常に `unverified` | 確かめた結果は `intrusion.coverage.verify` が返す |
| `incident` | 事件か `null` | `blocked` のときだけ入る |
| `site` | 文字列 | |
| `enforcement` | `request-filter`、`site-cutoff` | 要求ごとに断るか、入口ごと閉じるか |
| `userAccessLogging` | `healthy`、`failed` | |
| `configuredHostnames` | 文字列の配列 | 守る経路ごとに一つ |
| `logging` | `healthy`、`failed` | `request-filter` だけ |
| `previousIncident` | 事件か `null` | `request-filter` だけ |

事件は `id`、`site`、`service`、`reason` (文字列)、`at` (epoch ミリ秒)、`containment`、`notification`、
`notifiedContainment` (文字列か `null`)、`persistenceFailed` (真偽) を持つ。

固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 設定の無い拠点 | 200。`{"state":"unconfigured","coverage":"unverified"}` |
| 起動の直後 | 200。`state` は `starting` |

## intrusion.coverage.verify

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、守る hostname の経路が全部入口を通るかを、Cloudflare の今の設定で確かめる |
| 口 | `POST /api/v1/intrusion/verify`。チェーン (運び方は未確定) |
| 版 | 1。項目の追加は互換 |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない |
| `waitMs` | 1000 |
| `timeoutMs` | 35000。Cloudflare への問い合わせ全部で 30 秒 (コードの上限) に、手元の照合の 5 秒 (案) を足した |
| `retainMs` | 3600000 |
| `durable` | `false`。副作用が無いので、消えたらやり直せる |
| `cancel` | `none` |
| 同時に進める数 | 1。超えたら `CHAIN_BUSY` |

要求: 無し (本文は読まない)

```text
intrusion-verify
├─ origins                    取り込んだ経路が、承認したときのままかを確かめる
└─ coverage  after origins    入口を通らない経路を探す
   └─ tunnel-read × tunnel の数 (上限 20、並列)
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 (再試行) | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `origins` | - | 必須 | なし。通ったことだけを示す | `origin-changed` (不可)、`approval-missing` (不可)、`cloudflare-failed` (可) | `cloudflare` と自分 | 全体の 30 秒に含む |
| `coverage` | `origins` | 必須 | `gaps:文字列[]` | `child-failed` | 自分 | 同上 |
| `tunnel-read`。`key` は tunnel の ID | - | 必須 | `ingress:整数` (規則の数) | `cloudflare-failed` (可) | `cloudflare` | 同上 |

- 深さは 3、単位の数は最大 23。失敗しても、並列の `tunnel-read` は最後まで進める。残る副作用は無い (`none`)。
- 途中の結果は「抜けが無い」ことを示さない。根が `succeeded` になってから使う。

成功の `data`: `state` (`configured_tunnels_verified` か `incomplete`)、`gaps` (文字列の配列)。`gaps` の種類は
`gateway_not_exclusive:<hostname>`、`uncovered_routes:<tunnel の ID>`、`unsafe_fallback:<tunnel の ID>`。
**抜けがあっても `succeeded` である。** `state` を見て判断する。

| `code` | `retryable` | 条件 | 復旧 |
|---|---|---|---|
| `CHAIN_BUSY` | 1 | 同時に進める数の上限 | 前の確認を待つ |

根の失敗は `child-failed`。受付、読み直し、期限は
[ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作) に従う。固有の状態は無い。

| 入力・状況 | 期待結果 |
|---|---|
| tunnel が 1 本で、1 秒以内に終わる | `succeeded` の応答一つ。push は無い |
| Cloudflare が遅い | 1 秒で `pending`、終わったら push |
| 取り込んだ経路の規則が変わっていた | `origins` は `failed` (`origin-changed`)、`coverage` は `skipped`、根は `failed` |

切り替え:

| 項目 | 内容 |
|---|---|
| 今の口 | `POST /api/v1/intrusion/verify`。終わるまで答えない。失敗は理由によらず 502 `{"state":"unverified","error":"coverage_verification_failed"}` |
| 今の相手 | 見つからない |
| 変わること | 1 秒で答える。経路の変更と Cloudflare の失敗を見分けられる |
| 並べて動かす間 | 呼び出しが無いことを確かめたら、今の口を消してよい |

## intrusion.defense.status.read

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、防御の見張りが集まっているかを見る |
| 口 | `GET /api/v1/intrusion/defense` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない |

要求: 無し

成功の `data`:

| 項目 | 型 | 内容 |
|---|---|---|
| `state` | `starting`、`running`、`failed` | `starting` は最初の回が終わるまで |
| `mode` | `enforce`、`observe` | |
| `site`、`dailyHourJst` | 文字列、整数 | |
| `lastSample` | epoch ミリ秒か `null` | 最後に集めた時刻 |
| `baseline` | `{approved, candidate, entries}` | `candidate` は `{digest, complete, at}` か `null` |
| `configuredServices` | `{service, authRoutes}` の配列 | |
| `coverage` | `{source, state, count, firstAt, lastAt}` の配列 | 今日 (JST) の分 |
| `limits` | 文字列の配列 | この見張りで分からないこと |

固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 集める処理が失敗した | 200。`state` は `failed` |
| 見張りが動いていない | C++ は答えない (この文書の初めの節) |

## intrusion.defense.report.list

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、毎日の報告と、届いたかどうかを見る |
| 口 | `GET /api/v1/intrusion/defense/reports` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない |

要求: 無し
成功の `data`: `reports` に、新しい日の順で最大 30 件。1 件は `day` (`YYYY-MM-DD`、JST)、
`delivery` (`sent` か `attempted_unknown`)、`report` (報告の中身)。

固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 届いたか確かめられなかった日 | `delivery` は `attempted_unknown`。自動では送り直さない |

## intrusion.defense.network.list

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、ある日の怪しい通信先を調べる |
| 口 | `GET /api/v1/intrusion/defense/network` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない |

要求 (query): `day` (`YYYY-MM-DD`、JST、任意)。省くと今日。

成功の `data`: `day`、`network` (配列、1 日 1000 件まで)、`coverage` (`network_evidence` の行)、`limitations` (文字列の配列)。
`network` の 1 件は次の形。時刻は epoch ミリ秒。90 日より前は残っていない。

| 項目 | 型 |
|---|---|
| `ip`、`country` | 文字列、文字列か `null` |
| `ports`、`domains`、`reasons` | 配列 (最大 8、16、-) |
| `owners` | `{pid, name, service}` の配列 (最大 8) |
| `count`、`firstAt`、`lastAt`、`firstSeenAt`、`lastSeenAt` | 整数 |

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_day` | 0 | 日付の形でない | 要求を直す |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 記録の無い日 | 200。`network` は空 |

## intrusion.defense.baseline.read

| 項目 | 内容 |
|---|---|
| 目的 | 承認する人が、今の環境の指紋を見る |
| 口 | `GET /api/v1/intrusion/defense/baseline/candidate` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない |

要求: 無し
成功の `data`: `candidate` は、まだ集めていなければ `null`。あれば `digest` (SHA-256)、`complete` (真偽)、`at` (epoch ミリ秒)、
`entries` (`{asset, localPath?, hash}` の配列)。`localPath` はこの PC の path なので、外へ写さない。

固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 起動の直後 | 200。`candidate` は `null` |

## intrusion.defense.baseline.approve

| 項目 | 内容 |
|---|---|
| 目的 | 承認する人が、見た指紋を正しい状態として記録する |
| 口 | `POST /api/v1/intrusion/defense/baseline/approve` |
| 認証と認可 | 共通。承認した人は記録しない |
| 副作用 | あり。基準と承認の記録を SQLite に書く。以後の差が「変わった」と報告される |
| 使う相手 | 見つからない |

要求: `digest` (必須、小文字の 16 進 64 文字)、`note` (必須、前後の空白を除いて 1〜500 文字)。知らない項目は 400。
成功の `data`: `approved` (`true`)、`digest`。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_baseline_approval` | 0 | 要求の形が違う | 要求を直す |
| 409 | `stale_or_incomplete_candidate` | 0 | 今の候補と `digest` が違う、候補が揃っていない、候補が 10 分より古い | 候補を読み直して、もう一度見る |

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| 未承認、または承認済み | `digest` が今の揃った候補と同じ | 基準を入れ替える | 承認済み | 200 | 同じ `digest` ならもう一度出してよい。基準は同じで、承認の時刻と `note` が変わる |
| どれでも | `digest` が古い | 無し | 変更なし | 409 | 読み直す |

| 入力・状況 | 期待結果 |
|---|---|
| 見た後に環境が変わった | 409。基準は変わらない |

## security-report.read

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、サービスの最新の安全の報告を見る |
| 口 | `GET /api/v1/services/:code/security-report` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `browser` |

要求: path の `code` (英数字で始まる 100 文字以内。英数字、`_`、`-`)。
成功の `data`: `report`。まだ無ければ `null` で、安全が確かめられたことは示さない。あれば `security-report.record` の要求の項目に、
`id` (UUID)、`service`、`recordedAt` を足した形。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_service` | 0 | `code` の形が違う | 要求を直す |
| 404 | `not_found` | 0 | catalog に無い | `code` を確かめる |
| 500 | `report_read_failed` | 0 | 置いてある報告が壊れている、別のサービスのもの | 人が置き場所を確かめる |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 報告の無いサービス | 200。`{"report":null}` |

## security-report.record

| 項目 | 内容 |
|---|---|
| 目的 | 調べた人か AI が、サービスの安全の報告を残す |
| 口 | `POST /api/v1/services/:code/security-report` |
| 認証と認可 | 共通 |
| 副作用 | あり。報告を新しいファイルとして足す。前の報告は残る |
| 使う相手 | 見つからない |

要求。本文は 1 MiB まで。知らない項目は 400:

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `observedAt` | 時刻 | 必須 | ISO 8601 |
| `author` | 文字列 | 必須 | 1〜100 文字 |
| `scope` | 文字列 | 必須 | 1〜4000 文字 |
| `dependencies`、`communications`、`vulnerabilities`、`coverage` | `{status, summary, details}` | 必須 | `status` は `reviewed`、`findings`、`unverified`。`summary` は 1〜2000 文字、`details` は 200000 文字以内 |

成功: 201。`report` に、記録した形。秘密の値を自動で除くことはしない。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_service`、`invalid_report` | 0 | `code` か本文の形が違う | 要求を直す |
| 404 | `not_found` | 0 | catalog に無い | `code` を確かめる |
| 413 | `payload_too_large` | 0 | 本文が 1 MiB を超える | 短くする |
| 500 | `report_write_failed` | 1 | 書けない。足した項目を含めて 1 MiB を超えたときも同じ | 置き場所と大きさを確かめる |

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| 報告が n 件 | 記録 | ファイルを一つ足す | n + 1 件 | 201 | 重なりを見分けない。応答を失ったら、先に `security-report.read` で確かめる |

| 入力・状況 | 期待結果 |
|---|---|
| 四つの節のどれかが無い | 400。何も残らない |
| 同じ内容を二度送る | 二件残る |
