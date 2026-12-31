---
title: Excubitor の API の一覧
type: interface
service: excubitor
domain: http-api
status: draft
---

# Excubitor の API の一覧

外から呼ばれる口のすべてを載せる。書き方は [FORMAT_API.md](https://github.com/LUDIARS/AIFormat/blob/main/FORMAT_API.md)、
どの API にも当てはまる契約と、`答え方` の語の意味は [common.md](common.md) にある。
この文書は契約の案であり、「未実装」と書いたチェーンの行は、まだ動かない。今の動きは、各定義の「切り替え」に書いてある。

確かめた版: 枝 `native/wire-v4` の e2b79fad (2026-12-26、多くはコードを読んだだけ)。Node 版の本体は「チェーン」の行にも今までの形で答える。

**main の C++ 版の本体は、この一覧の一部だけに答える。** Node を起動しない作りなので、移していない口は「使えない」と答える。
残りは、機能ごとに載せ直した枝が main に入ると答えるようになる。いま main で答えるのは、サービスの一覧と操作、
[Concordia からの実行の口](service-execute.md)、[起動前の一括検査](preflight.md)、読むだけの口の一部である。

| 数え方 | 数 |
|---|---|
| 全部 | 262 |
| 単発 | 166 |
| チェーン | 85 |
| 中継 | 3 |
| ツールに従う | 3 |
| 常駐 (CLI) | 3 |
| 購読 (SSE) | 2 |

- port を書いていない HTTP の口は、本体の `127.0.0.1:17332` で待つ。
- MCP のツールは、一つを一つの API として数えた。本体の口を呼ぶだけのものも含む。
- 名前の決まりは `対象.動作`。同じ口が `action` で意味を変えるときは、`action` ごとに分けた。
- `使う相手` は、LUDIARS の各リポを検索して見つけた呼び出し元である。「見つからない」は、人が直接呼ぶことまでは否定しない。

## [サービスの操作の API](service-control.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`service.start`](service-control.md#servicestart) | `Execute` (`0x0302`) の `service.start`、`POST /api/v1/services/:code/control` (`start`) | チェーン | 1000 / 2400000 | あり | concordia、browser、mcp、remote-mcp、corpus |
| [`service.restart`](service-control.md#servicerestart) | `Execute` の `service.restart`、`POST /api/v1/services/:code/control` (`restart`) | チェーン | 1000 / 2400000 | あり | concordia、browser、mcp、remote-mcp |
| [`service.stop`](service-control.md#servicestop) | `Execute` の `service.stop`、`POST /api/v1/services/:code/control` (`stop`) | チェーン | 1000 / 90000 | あり | concordia、browser、mcp、corpus |
| [`service.emergency`](service-control.md#serviceemergency) | `POST /api/v1/services/:code/emergency` | チェーン (未実装) | 1000 / 180000 | あり | browser、cli |
| [`service.android-status.read`](service-control.md#serviceandroid-statusread) | `GET /api/v1/services/:code/android-status` | チェーン (未実装) | 1000 / 62000 | なし | browser |
| [`launch.preflight.run`](service-control.md#launchpreflightrun) | `POST /api/v1/launch/preflight` | チェーン (未実装) | 1000 / 62000 | なし | browser |
| [`launch.start`](service-control.md#launchstart) | `POST /api/v1/launch/start` | チェーン | 1000 / 12600000 | あり | browser |
| [`launch.stop`](service-control.md#launchstop) | `POST /api/v1/launch/stop` | チェーン | 1000 / 480000 | あり | browser |
| [`local-control.status.read`](service-control.md#local-controlstatusread) | `GET /api/v1/local-control/status` | 単発 | 1000 / - | なし | browser |
| [`excubitor.control`](service-control.md#excubitorcontrol) | `POST /api/v1/excubitor/control` | チェーン (未実装) | 1000 / 1260000 | あり | browser、cli |
| [`local-control.request`](service-control.md#local-controlrequest) | named pipe、unix socket (`protocol_version` 1) | チェーン (未実装) | 1000 / 頼む操作に従う | あり | excubitor (本体)、cli |
| [`ctl.run`](service-control.md#ctlrun) | CLI `excubitorctl service・excubitor …` | チェーン (未実装)。`status` は単発 | 1000 / 頼む操作に従う | あり | cli |

## [Concordia からの実行の口](service-execute.md)

`service.start`、`service.restart`、`service.stop` を `Execute` で運ぶ形も、ここに書く。宣言は [capabilities.json](capabilities.json)。
ほかのサービスが使う自分の契約 (`0x0d`) の番号は [service-link.md](service-link.md) にある。

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`excubitor.describe`](service-execute.md#excubitordescribe) | `Describe` (`0x0301`) | 単発 | 1000 / - | なし | concordia |
| [`excubitor.execution.status.read`](service-execute.md#excubitorexecutionstatusread) | `GetStatus` (`0x0303`) | 単発 | 1000 / - | なし | concordia |
| [`excubitor.execution.result.read`](service-execute.md#excubitorexecutionresultread) | `GetResult` (`0x0304`) | 単発 | 1000 / - | なし | concordia |
| [`excubitor.execution.cancel`](service-execute.md#excubitorexecutioncancel) | `Cancel` (`0x0305`) | 単発 | 1000 / - | なし (途中では断る) | concordia |

## [起動前の一括検査の口](preflight.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`preflight.run`](preflight.md) | CLI `excubitorctl preflight`、`GET /api/v1/preflight` | 単発 | 10000 / - | なし | cli、browser |

## [更新と拠点への依頼の API](operations.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`operation.request`](operations.md#operationrequest) | `POST /api/v1/operations` | チェーン | 1000 / 5400000 (`action` による) | あり | browser、mcp |
| [`operation.list`](operations.md#operationlist) | `GET /api/v1/operations` | 単発 | 1000 / - | なし | browser、mcp |
| [`operation.read`](operations.md#operationread) | `GET /api/v1/operations/:id` | 単発 | 1000 / - | なし | browser、mcp |
| [`operation.peer.request`](operations.md#operationpeerrequest) | `POST /api/v1/peers/:id/operations` | チェーン | 1000 / 5460000 (`action` による) | あり | browser、mcp |
| [`operation.peer.read`](operations.md#operationpeerread) | `GET /api/v1/peers/:id/operations/:opId` | チェーン (未実装) | 1000 / 7000 | なし | browser、mcp |
| [`operation.remote.request`](operations.md#operationremoterequest) | [`0x0d02`](service-link.md#siteoperationrequest)、`POST /api/v1/federation/operations` (17335 と 17332) | チェーン (`0x0d02`) | 1000 / 5400000 (`action` による) | あり | excubitor (ほかの拠点) |
| [`operation.remote.read`](operations.md#operationremoteread) | `GET /api/v1/federation/operations/:id` (17335 と 17332) | 単発 | 1000 / - | なし | excubitor (ほかの拠点) |
| [`operation.remote.reauthorize`](operations.md#operationremotereauthorize) | [`0x0d03`](service-link.md#sitegrantrenew)、`POST /api/v1/federation/operations/reauthorize` (17335) | 単発 | 1000 / 15000 | あり | excubitor (ほかの拠点) |
| [`service.update`](operations.md#serviceupdate) | `POST /api/v1/services/:code/update` | チェーン | 1000 / 5400000 | あり | browser、mcp |
| [`daily-update.read`](operations.md#daily-updateread) | `GET /api/v1/daily-update` | 単発 | 1000 / - | なし | browser |
| [`daily-update.save`](operations.md#daily-updatesave) | `PUT /api/v1/daily-update` | 単発 | 1000 / - | あり | browser |
| [`daily-update.recover`](operations.md#daily-updaterecover) | `POST /api/v1/daily-update/runs/:id/recover` | チェーン (未実装) | 1000 / 7200000 | あり | browser |
| [`revisor-build.dispatch`](operations.md#revisor-builddispatch) | [`0x0d10`](service-link.md)、`POST /api/v1/revisor-builds/:id/dispatch` | チェーン (`0x0d10`) | 1000 / 86400000 まで | あり | concordia (TS 版) |
| [`revisor-build.reconcile`](operations.md#revisor-buildreconcile) | `POST /api/v1/revisor-builds/:id/reconcile` | チェーン (未実装) | 1000 / 362000 | あり | concordia (TS 版) |
| [`revisor-build.remote.request`](operations.md#revisor-buildremoterequest) | [`0x0d06`](service-link.md#sitebuildrequest)、`POST /api/v1/federation/operations/revisor-build` (17335) | チェーン (`0x0d06`) | 1000 / 86400000 まで | あり | excubitor (本社) |
| [`revisor-build.remote.read`](operations.md#revisor-buildremoteread) | [`0x0d07`](service-link.md#sitebuildread)、`GET /api/v1/federation/operations/revisor-build/:id` (17335) | 単発 | 1000 / - | なし | excubitor (本社) |

## [サービスの状態の API](services.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`service.list.read`](services.md#servicelistread) | `GET /api/v1/services` | 単発 | 1000 / - | なし | mcp、remote-mcp、concordia |
| [`service.detail.read`](services.md#servicedetailread) | `GET /api/v1/services/:code` | 単発 | 1000 / - | なし | mcp、remote-mcp、concordia |
| [`service.liveness.read`](services.md#servicelivenessread) | `GET /api/v1/services/:code/liveness` | 単発 | 1000 / - | なし | browser、concordia |
| [`service.function-metrics.read`](services.md#servicefunction-metricsread) | `GET /api/v1/services/:code/function-metrics` | チェーン (未実装) | 1000 / 11000 | なし | browser |
| [`port.report.read`](services.md#portreportread) | `GET /api/v1/ports` | 単発 | 1000 / - | なし | browser、mcp |
| [`process.snapshot.read`](services.md#processsnapshotread) | `GET /api/v1/processes/snapshot` | 単発 | 1000 / - | なし | concordia (TS 版) |

## [死活・資源・配置の API](monitoring.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`health.process.read`](monitoring.md#healthprocessread) | `GET /health` | 単発 | 1000 / - | なし | excubitor (監督役)、concordia (TS 版)、cli |
| [`health.service.read`](monitoring.md#healthserviceread) | `GET /api/health` | 単発 | 1000 / - | なし | 見つからない |
| [`memory.summary.read`](monitoring.md#memorysummaryread) | `GET /api/v1/memory/summary` | 単発 | 1000 / - | なし | browser、mcp |
| [`memory.series.read`](monitoring.md#memoryseriesread) | `GET /api/v1/memory/series` | 単発 | 1000 / - | なし | 見つからない |
| [`system.info.read`](monitoring.md#systeminforead) | `GET /api/v1/system` | 単発 | 1000 / - | なし | browser |
| [`topology.env.read`](monitoring.md#topologyenvread) | `GET /api/v1/topology` | 単発 | 1000 / - | なし | browser、concordia |
| [`discovery.candidates.read`](monitoring.md#discoverycandidatesread) | `GET /api/v1/discovery` | 単発 | 1000 / - | なし | browser |
| [`hub.manifest.read`](monitoring.md#hubmanifestread) | `GET /.well-known/corpus-service.json` | 単発 | 1000 / - | なし | corpus |
| [`hub.health.read`](monitoring.md#hubhealthread) | `GET /api/hub/health` | 単発 | 1000 / - | なし | corpus |
| [`hub.summary.read`](monitoring.md#hubsummaryread) | `GET /api/hub/summary` | 単発 | 1000 / - | なし | corpus |
| [`hub.services.read`](monitoring.md#hubservicesread) | `GET /api/hub/services` | 単発 | 1000 / - | なし | corpus |
| [`hub.apps.read`](monitoring.md#hubappsread) | `GET /api/hub/apps` | 単発 | 1000 / - | なし | corpus |
| [`hub.errors.read`](monitoring.md#huberrorsread) | `GET /api/hub/errors` | 単発 | 1000 / - | なし | corpus |

## [ログの API](logs.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`log.service.stream`](logs.md#logservicestream) | `GET /api/v1/services/:code/logs` | 購読 (SSE) | - | なし | browser |
| [`log.all.stream`](logs.md#logallstream) | `GET /api/v1/logs` | 購読 (SSE) | - | なし | browser |
| [`log.service.recent`](logs.md#logservicerecent) | `GET /api/v1/services/:code/logs/recent` | 単発 | 1000 / - | なし | browser、mcp |
| [`log.all.recent`](logs.md#logallrecent) | `GET /api/v1/logs/recent` | 単発 | 1000 / - | なし | browser、mcp |
| [`log.llm.recent`](logs.md#logllmrecent) | `GET /api/v1/logs/llm` | 単発 | 1000 / - | なし | browser、mcp |
| [`log.history.query`](logs.md#loghistoryquery) | `GET /api/v1/logs/query` | チェーン (未実装) | 1000 / 300000 | なし | mcp |

## [エラーと自動修正の API](errors.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`error.task.list`](errors.md#errortasklist) | `GET /api/v1/error-tasks` | 単発 | 1000 / - | なし | browser、mcp、remote-mcp |
| [`error.task.triage`](errors.md#errortasktriage) | `PATCH /api/v1/error-tasks/:id` | 単発 | 1000 / - | あり | 見つからない |
| [`error.rule.list`](errors.md#errorrulelist) | `GET /api/v1/error-rules` | 単発 | 1000 / - | なし | 見つからない |
| [`error.rule.create`](errors.md#errorrulecreate) | `POST /api/v1/error-rules` | 単発 | 1000 / - | あり | 見つからない |
| [`auto-fix.run.list`](errors.md#auto-fixrunlist) | `GET /api/v1/auto-fix/runs` | 単発 | 1000 / - | なし | 見つからない |
| [`error.task.auto-fix`](errors.md#errortaskauto-fix) | `POST /api/v1/error-tasks/:id/auto-fix` | チェーン (未実装) | 1000 / 10800000 | あり | 見つからない |
| [`error.task.investigate`](errors.md#errortaskinvestigate) | `POST /api/v1/error-tasks/:id/investigate` | チェーン (未実装) | 1000 / 3000000 | あり | 見つからない |

## [起動の組と project の API](projects.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`launch.plan.read`](projects.md#launchplanread) | `GET /api/v1/launch/plan` | 単発 | 1000 / - | なし | browser |
| [`launch.profile.save`](projects.md#launchprofilesave) | `PUT /api/v1/launch/profile` | 単発 | 1000 / - | あり | browser |
| [`project.list.read`](projects.md#projectlistread) | `GET /api/v1/projects` | 単発 | 1000 / - | なし | browser、concordia |
| [`service.corpus-pref.save`](projects.md#servicecorpus-prefsave) | `PUT /api/v1/services/:code/corpus-pref` | 単発 | 1000 / - | あり | browser |
| [`service.autostart-pref.save`](projects.md#serviceautostart-prefsave) | `PUT /api/v1/services/:code/autostart-pref` | 単発 | 1000 / - | あり | 見つからない |
| [`service.catalog-info.save`](projects.md#servicecatalog-infosave) | `PUT /api/v1/services/:code/catalog-info` | チェーン (未実装) | 1000 / 90000 | あり | browser |

## [更新の状況の API](update-status.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`update.status.list`](update-status.md#updatestatuslist) | `GET /api/v1/updates` | 単発 | 1000 / - | なし | mcp |
| [`update.status.refresh`](update-status.md#updatestatusrefresh) | `GET /api/v1/updates?fetch=1` | チェーン (未実装) | 1000 / 1800000 | あり | browser、mcp |
| [`service.update-status.read`](update-status.md#serviceupdate-statusread) | `GET /api/v1/services/:code/update` | チェーン (未実装) | 1000 / 46000 | あり | 見つからない |
| [`service.commits.read`](update-status.md#servicecommitsread) | `GET /api/v1/services/:code/commits` | チェーン (未実装) | 1000 / 6000 | なし | browser |
| [`service.branches.read`](update-status.md#servicebranchesread) | `GET /api/v1/services/:code/branches` | チェーン (未実装) | 1000 / 26000 | なし | mcp |
| [`deploy.status.read`](update-status.md#deploystatusread) | `GET /api/v1/deploy-status` | 単発 | 1000 / - | なし | 見つからない |

## [レビュー記録と配布物の API](reviews-releases.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`review.repo.list`](reviews-releases.md#reviewrepolist) | `GET /api/v1/reviews` | 単発 | 1000 / - | なし | browser |
| [`review.repo.read`](reviews-releases.md#reviewreporead) | `GET /api/v1/reviews/:repo` | 単発 | 1000 / - | なし | browser |
| [`review.file.read`](reviews-releases.md#reviewfileread) | `GET /api/v1/reviews/:repo/:date/:file` | 単発 | 1000 / - | なし | browser |
| [`release.list.read`](reviews-releases.md#releaselistread) | `GET /api/v1/releases` | 単発 | 1000 / - | なし | 見つからない |
| [`release.plan.read`](reviews-releases.md#releaseplanread) | `GET /api/v1/releases/:name` | チェーン (未実装) | 1000 / 125000 | なし | 見つからない |
| [`release.bundle.build`](reviews-releases.md#releasebundlebuild) | `POST /api/v1/releases/:name/build` | チェーン (未実装) | 1000 / 10800000 | あり | 見つからない |

## [設定 の API](config.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`config.read`](config.md#configread) | `GET /api/v1/config` | 単発 | 1000 / - | なし | browser |
| [`config.domain-root.read`](config.md#configdomain-rootread) | `GET /api/v1/config/domain-root` | 単発 | 1000 / - | なし | 見つからない |
| [`config.domain-root.update`](config.md#configdomain-rootupdate) | `PUT /api/v1/config/domain-root` | 単発 | 1000 / - | あり | browser |
| [`config.cf-tunnel.read`](config.md#configcf-tunnelread) | `GET /api/v1/config/cf-tunnel` | 単発 | 1000 / - | なし | 見つからない |
| [`config.cf-tunnel.update`](config.md#configcf-tunnelupdate) | `PUT /api/v1/config/cf-tunnel` | 単発 | 1000 / - | あり | browser |
| [`config.runtime-config.read`](config.md#configruntime-configread) | `GET /api/v1/config/services/:code/runtime-config` | 単発 | 1000 / - | なし | browser |
| [`config.runtime-config.update`](config.md#configruntime-configupdate) | `PUT /api/v1/config/services/:code/runtime-config` | 単発 | 1000 / - | あり | browser |
| [`config.runtime-config.elements.update`](config.md#configruntime-configelementsupdate) | `PATCH /api/v1/config/services/:code/runtime-config/elements` | 単発 | 1000 / - | あり | 見つからない |
| [`config.notifications.read`](config.md#confignotificationsread) | `GET /api/v1/config/notifications` | 単発 | 1000 / - | なし | browser |
| [`config.notifications.discord.update`](config.md#confignotificationsdiscordupdate) | `PUT /api/v1/config/notifications/discord` | 単発 | 1000 / - | あり | browser |
| [`config.notifications.package-audit.update`](config.md#confignotificationspackage-auditupdate) | `PUT /api/v1/config/notifications/package-audit/discord` | 単発 | 1000 / - | あり | browser |
| [`config.notifications.ergo-watch.update`](config.md#confignotificationsergo-watchupdate) | `PUT /api/v1/config/notifications/ergo-watch/discord` | 単発 | 1000 / - | あり | 見つからない |
| [`config.notifications.discord.test`](config.md#confignotificationsdiscordtest) | `POST /api/v1/config/notifications/discord/test` | チェーン (未実装) | 1000 / 6000 | あり | browser |
| [`config.notifications.package-audit.test`](config.md#confignotificationspackage-audittest) | `POST /api/v1/config/notifications/package-audit/discord/test` | チェーン (未実装) | 1000 / 6000 | あり | browser |

## [Vault の API](vault.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`vault.read`](vault.md#vaultread) | `GET /api/v1/vault` | 単発 | 1000 / - | なし | browser |
| [`vault.project.update`](vault.md#vaultprojectupdate) | `PUT /api/v1/vault/projects/:id` | 単発 | 1000 / - | あり | browser |
| [`vault.source.update`](vault.md#vaultsourceupdate) | `PUT /api/v1/vault/source` | 単発 | 1000 / - | あり | browser |
| [`vault.entry.update`](vault.md#vaultentryupdate) | `PUT /api/v1/vault/entries/:name` | 単発 | 1000 / - | あり | browser |
| [`vault.entry.visibility.update`](vault.md#vaultentryvisibilityupdate) | `PUT /api/v1/vault/entries/:name/visibility` | 単発 | 1000 / - | あり | browser |
| [`vault.entry.delete`](vault.md#vaultentrydelete) | `DELETE /api/v1/vault/entries/:name` | 単発 | 1000 / - | あり | browser |
| [`vault.shared.list`](vault.md#vaultsharedlist) | `GET /api/v1/vault/shared` | 単発 | 1000 / - | なし | browser |
| [`vault.shared.read`](vault.md#vaultsharedread) | `GET /api/v1/vault/shared/:name` | 単発 | 1000 / - | なし | 見つからない |
| [`vault.shared.update`](vault.md#vaultsharedupdate) | `PUT /api/v1/vault/shared/:name` | 単発 | 1000 / - | あり | browser |
| [`vault.shared.delete`](vault.md#vaultshareddelete) | `DELETE /api/v1/vault/shared/:name` | 単発 | 1000 / - | あり | 見つからない |
| [`vault.bindings.update`](vault.md#vaultbindingsupdate) | `PUT /api/v1/vault/bindings/:code` | 単発 | 1000 / - | あり | browser |
| [`vault.overrides.update`](vault.md#vaultoverridesupdate) | `PUT /api/v1/vault/overrides/:code` | 単発 | 1000 / - | あり | browser |

## [秘密の受け渡し の API](secrets.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`secrets.resolve`](secrets.md#secretsresolve) | [`0x0d01`](service-link.md)、`POST /api/v1/secrets/resolve` | チェーン | 1000 / 9000 | あり | actio、ostiarius |

## [この PC のデータベース の API](local-databases.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`local-postgres.read`](local-databases.md#local-postgresread) | `GET /api/v1/local-postgres` | 単発 | 1000 / - | なし | cli |
| [`local-postgres.initialize`](local-databases.md#local-postgresinitialize) | `POST /api/v1/local-postgres/initialize` | チェーン (未実装) | 1000 / 21600000 | あり | cli |
| [`local-postgres.roles.update`](local-databases.md#local-postgresrolesupdate) | `POST /api/v1/local-postgres/roles` | チェーン (未実装) | 1000 / 21600000 | あり | cli |
| [`garnet-app.read`](local-databases.md#garnet-appread) | `GET /api/v1/garnet-app` | 単発 | 1000 / - | なし | cli |
| [`garnet-app.users.update`](local-databases.md#garnet-appusersupdate) | `POST /api/v1/garnet-app/users` | 単発 | 1000 / - | あり | cli |
| [`test-clusters.read`](local-databases.md#test-clustersread) | `GET /api/v1/test-clusters` | 単発 | 1000 / - | なし | cli |
| [`test-clusters.credentials.update`](local-databases.md#test-clusterscredentialsupdate) | `POST /api/v1/test-clusters/credentials` | 単発 | 1000 / - | あり | cli |
| [`pg-backup.read`](local-databases.md#pg-backupread) | `GET /api/v1/pg-backup` | 単発 | 1000 / - | なし | cli |
| [`pg-backup.key.update`](local-databases.md#pg-backupkeyupdate) | `POST /api/v1/pg-backup/key` | 単発 | 1000 / - | あり | cli |
| [`pg-backup.prune`](local-databases.md#pg-backupprune) | `POST /api/v1/pg-backup/prune` | チェーン (未実装) | 1000 / 21600000 | あり | cli |
| [`pg-backup.drill`](local-databases.md#pg-backupdrill) | `POST /api/v1/pg-backup/drill` | チェーン (未実装) | 1000 / 21600000 | あり | cli |
| [`pg-backup.restore`](local-databases.md#pg-backuprestore) | `POST /api/v1/pg-backup/restore` | チェーン (未実装) | 1000 / 21600000 | あり | cli |
| [`pg-backup.restore.step`](local-databases.md#pg-backuprestorestep) | `POST /api/v1/pg-backup/restore/:id/step` | 単発 | 1000 / - | あり | cli |
| [`pg-backup.restore.publish`](local-databases.md#pg-backuprestorepublish) | `POST /api/v1/pg-backup/restore/:id/publish` | チェーン (未実装) | 1000 / 21600000 | あり | cli |
| [`pg-backup.restore.discard`](local-databases.md#pg-backuprestorediscard) | `POST /api/v1/pg-backup/restore/:id/discard` | チェーン (未実装) | 1000 / 21600000 | あり | cli |

## [通信監視と DNS フィルタ の API](network.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`netwatch.status.read`](network.md#netwatchstatusread) | `GET /api/v1/netwatch/status` | 単発 | 1000 / - | なし | 見つからない |
| [`netwatch.destination.list`](network.md#netwatchdestinationlist) | `GET /api/v1/netwatch/destinations` | 単発 | 1000 / - | なし | 見つからない |
| [`netwatch.block.list`](network.md#netwatchblocklist) | `GET /api/v1/netwatch/blocks` | 単発 | 1000 / - | なし | 見つからない |
| [`netwatch.block.add`](network.md#netwatchblockadd) | `POST /api/v1/netwatch/blocks` | 単発 | 1000 / - | あり | 見つからない |
| [`netwatch.block.remove`](network.md#netwatchblockremove) | `DELETE /api/v1/netwatch/blocks/:id` | 単発 | 1000 / - | あり | 見つからない |
| [`dns-filter.status.read`](network.md#dns-filterstatusread) | `GET /api/v1/dns-filter/status` | 単発 | 1000 / - | なし | 見つからない |
| [`dns-filter.query.list`](network.md#dns-filterquerylist) | `GET /api/v1/dns-filter/queries` | 単発 | 1000 / - | なし | 見つからない |
| [`dns-filter.rule.list`](network.md#dns-filterrulelist) | `GET /api/v1/dns-filter/rules` | 単発 | 1000 / - | なし | 見つからない |
| [`dns-filter.rule.add`](network.md#dns-filterruleadd) | `POST /api/v1/dns-filter/rules` | 単発 | 1000 / - | あり | 見つからない |
| [`dns-filter.rule.remove`](network.md#dns-filterruleremove) | `DELETE /api/v1/dns-filter/rules/:id` | 単発 | 1000 / - | あり | 見つからない |

## [Cloudflare の代行 の API](cloudflare.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`cf-tunnel.route.list`](cloudflare.md#cf-tunnelroutelist) | `GET /api/v1/cf-tunnel/routes` | チェーン (未実装) | 1000 / 65000 | なし | browser、mcp |
| [`cf-tunnel.route.add`](cloudflare.md#cf-tunnelrouteadd) | `POST /api/v1/cf-tunnel/routes` | チェーン (未実装) | 1000 / 155000 | あり | mcp、castra (未確認) |
| [`cf-tunnel.route.remove`](cloudflare.md#cf-tunnelrouteremove) | `POST /api/v1/cf-tunnel/routes/remove` | チェーン (未実装) | 1000 / 95000 | あり | browser、mcp |
| [`cf-tunnel.dns.ensure`](cloudflare.md#cf-tunneldnsensure) | `POST /api/v1/cf-tunnel/dns` | チェーン (未実装) | 1000 / 215000 | あり | castra (未確認) |
| [`cf-tunnel.dns.remove`](cloudflare.md#cf-tunneldnsremove) | `POST /api/v1/cf-tunnel/dns/remove` | チェーン (未実装) | 1000 / 185000 | あり | browser、mcp |
| [`cf-tunnel.tunnel.remove`](cloudflare.md#cf-tunneltunnelremove) | `POST /api/v1/cf-tunnel/tunnels/remove` | チェーン (未実装) | 1000 / 95000 | あり | browser |
| [`cf-access.policy.list`](cloudflare.md#cf-accesspolicylist) | `GET /api/v1/cf-access/policies` | チェーン (未実装) | 1000 / 35000 | なし | castra (未確認) |
| [`cf-access.identity-provider.list`](cloudflare.md#cf-accessidentity-providerlist) | `GET /api/v1/cf-access/identity-providers` | チェーン (未実装) | 1000 / 35000 | なし | 見つからない |
| [`cf-access.policy.read`](cloudflare.md#cf-accesspolicyread) | `GET /api/v1/cf-access/policies/:id` | チェーン (未実装) | 1000 / 65000 | なし | 見つからない |
| [`cf-access.policy.replace-members`](cloudflare.md#cf-accesspolicyreplace-members) | `PUT /api/v1/cf-access/policies/:id/members` | チェーン (未実装) | 1000 / 125000 | あり | 見つからない |
| [`cf-access.app.ensure`](cloudflare.md#cf-accessappensure) | `POST /api/v1/cf-access/apps` | チェーン (未実装) | 1000 / 125000 | あり | castra (未確認) |
| [`cf-access.app.remove`](cloudflare.md#cf-accessappremove) | `POST /api/v1/cf-access/apps/remove` | チェーン (未実装) | 1000 / 65000 | あり | browser、mcp |
| [`cf-access.app.token-header.read`](cloudflare.md#cf-accessapptoken-headerread) | `GET /api/v1/cf-access/apps/token-header` | チェーン (未実装) | 1000 / 65000 | なし | 見つからない |
| [`cf-access.app.token-header.write`](cloudflare.md#cf-accessapptoken-headerwrite) | `PUT /api/v1/cf-access/apps/token-header` | チェーン (未実装) | 1000 / 125000 | あり | 見つからない |

## [公開の入口の見張りと安全の報告 の API](intrusion.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`intrusion.status.read`](intrusion.md#intrusionstatusread) | `GET /api/v1/intrusion` | 単発 | 1000 / - | なし | 見つからない |
| [`intrusion.coverage.verify`](intrusion.md#intrusioncoverageverify) | `POST /api/v1/intrusion/verify` | チェーン (未実装) | 1000 / 35000 | なし | 見つからない |
| [`intrusion.defense.status.read`](intrusion.md#intrusiondefensestatusread) | `GET /api/v1/intrusion/defense` | 単発 | 1000 / - | なし | 見つからない |
| [`intrusion.defense.report.list`](intrusion.md#intrusiondefensereportlist) | `GET /api/v1/intrusion/defense/reports` | 単発 | 1000 / - | なし | 見つからない |
| [`intrusion.defense.network.list`](intrusion.md#intrusiondefensenetworklist) | `GET /api/v1/intrusion/defense/network` | 単発 | 1000 / - | なし | 見つからない |
| [`intrusion.defense.baseline.read`](intrusion.md#intrusiondefensebaselineread) | `GET /api/v1/intrusion/defense/baseline/candidate` | 単発 | 1000 / - | なし | 見つからない |
| [`intrusion.defense.baseline.approve`](intrusion.md#intrusiondefensebaselineapprove) | `POST /api/v1/intrusion/defense/baseline/approve` | 単発 | 1000 / - | あり | 見つからない |
| [`security-report.read`](intrusion.md#security-reportread) | `GET /api/v1/services/:code/security-report` | 単発 | 1000 / - | なし | browser |
| [`security-report.record`](intrusion.md#security-reportrecord) | `POST /api/v1/services/:code/security-report` | 単発 | 1000 / - | あり | 見つからない |

## [端末の接続 の API](terminal.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`terminal.profile.list`](terminal.md#terminalprofilelist) | `GET /api/v1/terminal/profiles` | 単発 | 1000 / - | なし | browser、mcp |
| [`terminal.profile.save`](terminal.md#terminalprofilesave) | `PUT /api/v1/terminal/profiles/:id` | 単発 | 1000 / - | あり | browser |
| [`terminal.profile.remove`](terminal.md#terminalprofileremove) | `DELETE /api/v1/terminal/profiles/:id` | 単発 | 1000 / - | あり | browser |
| [`terminal.profile.import-credentials`](terminal.md#terminalprofileimport-credentials) | `POST /api/v1/terminal/profiles/:id/import-vault` | 単発 | 1000 / - | あり | browser |
| [`terminal.host-key.inspect`](terminal.md#terminalhost-keyinspect) | `POST /api/v1/terminal/inspect` | チェーン (未実装) | 1000 / 20000 | なし | browser |
| [`terminal.command.run`](terminal.md#terminalcommandrun) | `POST /api/v1/terminal/profiles/:id/exec` | チェーン (未実装) | 1000 / 125000 | あり | browser、mcp |

## [AWS の計算 の API](aws-compute.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`aws.target.list`](aws-compute.md#awstargetlist) | [`0x0d0b`](service-link.md)、`GET /api/v1/aws-compute/targets` | 単発 | 1000 / - | なし | browser、concordia |
| [`aws.target.save`](aws-compute.md#awstargetsave) | `PUT /api/v1/aws-compute/targets/:id` | 単発 | 1000 / - | あり | browser |
| [`aws.target.remove`](aws-compute.md#awstargetremove) | `DELETE /api/v1/aws-compute/targets/:id` | 単発 | 1000 / - | あり | browser |
| [`aws.orphan.read`](aws-compute.md#awsorphanread) | `GET /api/v1/aws-compute/orphans` | 単発 | 1000 / - | なし | browser |
| [`aws.job.submit`](aws-compute.md#awsjobsubmit) | [`0x0d08`](service-link.md)、`POST /api/v1/aws-compute/jobs` | チェーン (`0x0d08`) | 1000 / 60000 | あり | concordia、mcp |
| [`aws.job.list`](aws-compute.md#awsjoblist) | `GET /api/v1/aws-compute/jobs` | 単発 | 1000 / - | なし | browser、concordia、mcp |
| [`aws.job.read`](aws-compute.md#awsjobread) | [`0x0d09`](service-link.md)、`GET /api/v1/aws-compute/jobs/:id` | 単発 | 1000 / - | なし | concordia、mcp |
| [`aws.job.cancel`](aws-compute.md#awsjobcancel) | [`0x0d0a`](service-link.md)、`POST /api/v1/aws-compute/jobs/:id/cancel` | 単発 | 1000 / - | あり | browser、concordia、mcp |

## [Colab の計算 の API](colab.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`colab.site.read`](colab.md#colabsiteread) | `GET /api/v1/colab/site` | 単発 | 1000 / - | なし | browser |
| [`colab.site.check`](colab.md#colabsitecheck) | `POST /api/v1/colab/site/readiness` | チェーン (未実装) | 1000 / 20000 | なし | browser |
| [`colab.site.job.cancel`](colab.md#colabsitejobcancel) | `POST /api/v1/colab/site/jobs/:id/cancel` | 単発 | 1000 / - | あり | browser |
| [`colab.peer.job.submit`](colab.md#colabpeerjobsubmit) | [`0x0d0c`](service-link.md)、`POST /api/v1/colab/peers/:site/jobs` | チェーン (`0x0d0c`) | 1000 / 43290000 | あり | concordia |
| [`colab.peer.job.read`](colab.md#colabpeerjobread) | [`0x0d0d`](service-link.md)、`GET /api/v1/colab/peers/:site/jobs/:id` | チェーン (`0x0d0d`) | 1000 / 35000 | なし | concordia |
| [`colab.peer.job.cancel`](colab.md#colabpeerjobcancel) | [`0x0d0e`](service-link.md)、`POST /api/v1/colab/peers/:site/jobs/:id/cancel` | チェーン (`0x0d0e`) | 1000 / 35000 | あり | concordia |
| [`colab.peer.job.collect`](colab.md#colabpeerjobcollect) | [`0x0d0f`](service-link.md)、`POST /api/v1/colab/peers/:site/jobs/:id/collect` | チェーン (`0x0d0f`) | 1000 / 35000 | なし | concordia |

## [統合ビューと公開の入口 の API](viewer.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`viewer.health.read`](viewer.md#viewerhealthread) | `GET /health` (17334) | 単発 | 1000 / - | なし | excubitor |
| [`viewer.service.list`](viewer.md#viewerservicelist) | `GET /api/v1/viewer/services` (17334) | 単発 | 1000 / - | なし | browser |
| [`viewer.page.read`](viewer.md#viewerpageread) | `GET /viewer/`、/viewer/runtime.js、/viewer/storage.js、/assets/* (17334) | 単発 | 1000 / - | なし | browser |
| [`viewer.monitor.read`](viewer.md#viewermonitorread) | `GET /viewer/apps/excubitor/`、/viewer/apps/excubitor/snapshot (17334) | 単発 | 1000 / - | なし | browser |
| [`viewer.app.relay`](viewer.md#viewerapprelay) | `ALL /viewer/apps/:code/*` (17334) | 中継 | - | 相手による | browser |
| [`viewer.app.connect`](viewer.md#viewerappconnect) | `WebSocket /viewer/apps/:code/*` (17334) | 中継 | - | 相手による | browser |
| [`viewer.backend.refuse`](viewer.md#viewerbackendrefuse) | `ALL /viewer`、/viewer/*、/api/v1/viewer/* (17332) | 単発 | 1000 / - | なし | 無し (いつも 404) |
| [`ingress.request.relay`](viewer.md#ingressrequestrelay) | `ALL /*`、WebSocket (17336) | 中継 | - | あり | cloudflared |

## [同じ PC 向け MCP の API](mcp.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`mcp.call`](mcp.md#mcpcall) | `POST /mcp` (GET・DELETE は 405) | ツールに従う (SSE) | 1000 / ツールに従う | あり | AI のセッション (Claude Code) |
| [`mcp.stdio`](mcp.md#mcpstdio) | CLI `ex-native mcp` | ツールに従う | 1000 / ツールに従う | あり | cli |
| [`mcp.site-coverage`](mcp.md) | MCP ツール excubitor_site_coverage | 単発 | 1000 / - | あり | AI のセッション (Claude Code) |
| [`mcp.terminal-connections`](mcp.md) | MCP ツール excubitor_terminal_connections | 単発 | 1000 / - | なし | AI のセッション (Claude Code) |
| [`mcp.terminal-exec`](mcp.md) | MCP ツール excubitor_terminal_exec | チェーン (未実装) | 1000 / 呼ぶ口に従う | あり | AI のセッション (Claude Code) |
| [`mcp.aws-compute-submit`](mcp.md) | MCP ツール excubitor_aws_compute_submit | チェーン (未実装) | 1000 / 呼ぶ口に従う | あり | AI のセッション (Claude Code) |
| [`mcp.aws-compute-status`](mcp.md) | MCP ツール excubitor_aws_compute_status | 単発 | 1000 / - | なし | AI のセッション (Claude Code) |
| [`mcp.aws-compute-cancel`](mcp.md) | MCP ツール excubitor_aws_compute_cancel | 単発 | 1000 / - | あり | AI のセッション (Claude Code) |
| [`mcp.aws-compute-list`](mcp.md) | MCP ツール excubitor_aws_compute_list | 単発 | 1000 / - | なし | AI のセッション (Claude Code) |
| [`mcp.list-services`](mcp.md) | MCP ツール excubitor_list_services | 単発 | 1000 / - | なし | AI のセッション (Claude Code) |
| [`mcp.service-detail`](mcp.md) | MCP ツール excubitor_service_detail | 単発 | 1000 / - | なし | AI のセッション (Claude Code) |
| [`mcp.recent-logs`](mcp.md) | MCP ツール excubitor_recent_logs | 単発 | 1000 / - | なし | AI のセッション (Claude Code) |
| [`mcp.query-logs`](mcp.md) | MCP ツール excubitor_query_logs | チェーン (未実装) | 1000 / 呼ぶ口に従う | なし | AI のセッション (Claude Code) |
| [`mcp.llm-logs`](mcp.md) | MCP ツール excubitor_llm_logs | 単発 | 1000 / - | なし | AI のセッション (Claude Code) |
| [`mcp.ports`](mcp.md) | MCP ツール excubitor_ports | 単発 | 1000 / - | なし | AI のセッション (Claude Code) |
| [`mcp.error-tasks`](mcp.md) | MCP ツール excubitor_error_tasks | 単発 | 1000 / - | なし | AI のセッション (Claude Code) |
| [`mcp.control-service`](mcp.md) | MCP ツール excubitor_control_service | チェーン (未実装) | 1000 / 呼ぶ口に従う | あり | AI のセッション (Claude Code) |
| [`mcp.update-service`](mcp.md) | MCP ツール excubitor_update_service | チェーン (未実装) | 1000 / 呼ぶ口に従う | あり | AI のセッション (Claude Code) |
| [`mcp.check-updates`](mcp.md) | MCP ツール excubitor_check_updates | 単発 | 1000 / - | あり | AI のセッション (Claude Code) |
| [`mcp.branch-status`](mcp.md) | MCP ツール excubitor_branch_status | チェーン (未実装) | 1000 / 呼ぶ口に従う | なし | AI のセッション (Claude Code) |
| [`mcp.memory-summary`](mcp.md) | MCP ツール excubitor_memory_summary | 単発 | 1000 / - | なし | AI のセッション (Claude Code) |
| [`mcp.federation-services`](mcp.md) | MCP ツール excubitor_federation_services | 単発 | 1000 / - | なし | AI のセッション (Claude Code) |
| [`mcp.federation-mesh`](mcp.md) | MCP ツール excubitor_federation_mesh | 単発 | 1000 / - | なし | AI のセッション (Claude Code) |
| [`mcp.request-operation`](mcp.md) | MCP ツール excubitor_request_operation | チェーン (未実装) | 1000 / 呼ぶ口に従う | あり | AI のセッション (Claude Code) |
| [`mcp.operation-status`](mcp.md) | MCP ツール excubitor_operation_status | 単発 (peer_id があればチェーン、未実装) | 1000 / 呼ぶ口に従う | なし | AI のセッション (Claude Code) |
| [`mcp.cf-tunnel-routes`](mcp.md) | MCP ツール excubitor_cf_tunnel_routes | チェーン (未実装) | 1000 / 呼ぶ口に従う | あり | AI のセッション (Claude Code) |
| [`mcp.list-peers`](mcp.md) | MCP ツール excubitor_list_peers | 単発 | 1000 / - | なし | AI のセッション (Claude Code) |

## [リモート MCP の API](remote-mcp.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`remote-mcp.health.read`](remote-mcp.md#remote-mcphealthread) | `17337 GET /health` | 単発 | 1000 / - | なし | excubitor |
| [`remote-mcp.liveness.read`](remote-mcp.md#remote-mcplivenessread) | `17337 GET /api/health` | 単発 | 1000 / - | なし | 見つからない |
| [`remote-mcp.resource-metadata.read`](remote-mcp.md#remote-mcpresource-metadataread) | 17337 `GET /.well-known/oauth-protected-resource`、`GET /.well-known/oauth-protected-resource/mcp` | 単発 | 1000 / - | なし | claude.ai |
| [`remote-mcp.server-metadata.read`](remote-mcp.md#remote-mcpserver-metadataread) | `17337 GET /.well-known/oauth-authorization-server` | 単発 | 1000 / - | なし | claude.ai |
| [`remote-mcp.authorize.open`](remote-mcp.md#remote-mcpauthorizeopen) | `17337 GET /oauth/authorize` | 単発 | 1000 / - | あり | browser |
| [`remote-mcp.authorize.decide`](remote-mcp.md#remote-mcpauthorizedecide) | `17337 POST /oauth/authorize` | 単発 | 1000 / - | あり | browser |
| [`remote-mcp.token.issue`](remote-mcp.md#remote-mcptokenissue) | `17337 POST /oauth/token` | 単発 | 1000 / - | あり | claude.ai |
| [`remote-mcp.token.revoke`](remote-mcp.md#remote-mcptokenrevoke) | `17337 POST /oauth/revoke` | 単発 | 1000 / - | あり | claude.ai |
| [`remote-mcp.call`](remote-mcp.md#remote-mcpcall) | 17337 `POST /mcp` (GET・DELETE は 405) | ツールに従う (SSE) | 1000 / ツールに従う | あり | claude.ai |
| [`remote-mcp.service.list`](remote-mcp.md) | リモート MCP ツール ex_list_services | 単発 | 1000 / - | なし | claude.ai |
| [`remote-mcp.service.read`](remote-mcp.md) | リモート MCP ツール ex_service_status | 単発 | 1000 / - | なし | claude.ai |
| [`remote-mcp.overview.read`](remote-mcp.md) | リモート MCP ツール ex_overview | 単発 | 1000 / - | なし | claude.ai |
| [`remote-mcp.problem.list`](remote-mcp.md) | リモート MCP ツール ex_recent_problems | 単発 | 1000 / - | なし | claude.ai |
| [`remote-mcp.service.start`](remote-mcp.md#remote-mcpservicestart) | リモート MCP ツール ex_start_service | チェーン (未実装) | 1000 / 1920000 | あり | claude.ai |
| [`remote-mcp.service.restart`](remote-mcp.md#remote-mcpservicerestart) | リモート MCP ツール ex_restart_service | チェーン (未実装) | 1000 / 1920000 | あり | claude.ai |
| [`remote-mcp.session.spawn`](remote-mcp.md#remote-mcpsessionspawn) | リモート MCP ツール cc_spawn_session | チェーン (未実装) | 1000 / 61000 | あり | claude.ai |

## [拠点の API](federation.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`federation.peer.list`](federation.md#federationpeerlist) | `GET /api/v1/peers` | 単発 | 1000 / - | なし | browser、concordia、AI のセッション |
| [`federation.peer.add`](federation.md#federationpeeradd) | `POST /api/v1/peers` | 単発 | 1000 / - | あり | browser |
| [`federation.peer.update`](federation.md#federationpeerupdate) | `PATCH /api/v1/peers/:id` | 単発 | 1000 / - | あり | browser |
| [`federation.peer.remove`](federation.md#federationpeerremove) | `DELETE /api/v1/peers/:id` | 単発 | 1000 / - | あり | browser |
| [`federation.peer.test`](federation.md#federationpeertest) | `POST /api/v1/peers/:id/test` | チェーン (未実装) | 1000 / 11000 | あり | browser |
| [`federation.self.read`](federation.md#federationselfread) | `GET /api/v1/federation/self` | 単発 | 1000 / - | なし | browser |
| [`federation.mesh.read`](federation.md#federationmeshread) | `GET /api/v1/federation/mesh` | 単発 | 1000 / - | なし | browser、concordia、AI のセッション |
| [`federation.coverage.list`](federation.md#federationcoveragelist) | `GET /api/v1/federation/coverage` | 単発 | 1000 / - | なし | AI のセッション |
| [`federation.coverage.update`](federation.md#federationcoverageupdate) | `PUT /api/v1/federation/coverage/:code` | 単発 | 1000 / - | あり | browser、AI のセッション |
| [`federation.service.list`](federation.md#federationservicelist) | `GET /api/v1/federation/services` | 単発 | 1000 / - | なし | AI のセッション |
| [`overview.read`](federation.md#overviewread) | `GET /api/v1/overview` | 単発 | 1000 / - | なし | browser、excubitor-remote-mcp |
| [`federation.health.read`](federation.md#federationhealthread) | `GET /api/v1/federation/health` (17335 と 17332) | 単発 | 1000 / - | なし | excubitor (ほかの拠点) |
| [`federation.node.read`](federation.md#federationnoderead) | `GET /api/v1/federation/node` (17335 と 17332) | 単発 | 1000 / - | なし | 見つからない |
| [`federation.vault-env.read`](federation.md#federationvault-envread) | `POST /api/v1/federation/vault/env` (17335) | 単発 | 1000 / - | なし | excubitor (ほかの拠点) |
| [`federation.git-bundle.read`](federation.md#federationgit-bundleread) | [`0x0d04`](service-link.md#sitebundlecreate)、`GET /api/v1/federation/git/bundle` (17335) | チェーン (`0x0d04`) | 1000 / 910000 | なし | excubitor (ほかの拠点) |

## [CLI の API](cli.md)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`cli.version.read`](cli.md) | CLI `ex-native version` | 単発 | 1000 / - | なし | `cli` |
| [`cli.dump.catalog`](cli.md) | CLI `ex-native dump catalog` | 単発 | 1000 / - | なし | `cli` |
| [`cli.dump.env`](cli.md) | CLI `ex-native dump env [code...]` | チェーン (未実装) | 1000 / 60000 | なし | `cli` |
| [`cli.debug.read`](cli.md) | CLI `ex-native debug yaml・listeners・identity・describe` | 単発 | 1000 / - | なし | `cli` |
| [`cli.agent-token.read`](cli.md) | CLI `ex-native agent-token mesh・service <code>` | 単発 | 1000 / - | 無ければ作る | `cli` |
| [`cli.agent-token.rotate`](cli.md) | CLI `ex-native agent-token rotate-mesh` | 単発 | 1000 / - | あり | `cli` |
| [`cli.mesh-legacy-monitor.update`](cli.md) | CLI `ex-native mesh-legacy-monitor status・enable --reason <text>・disable` | 単発 | 1000 / - | `status` のほかはあり | `cli` |
| [`cli.release.build`](cli.md#clireleasebuild) | CLI `ex-native release <名前か YAML> [--version] [--dry-run] [--skip-build] [--skip-install] [--skip-archive]` | チェーン (未実装) | 1000 / 10800000 | あり。`--dry-run` はなし | `cli` |
| [`cli.package-audit.run`](cli.md#clipackage-auditrun) | CLI `ex-native package-audit …` | チェーン (未実装) | 1000 / 3600000 | `--discord` のとき通知 | 予定された仕事、`cli` |
| [`cli.ergo-watch.run`](cli.md#cliergo-watchrun) | CLI `ex-native ergo-watch [--deliver] [--json] [--config] [--state]` | チェーン (未実装) | 1000 / 3600000 | `--state` の folder、`--deliver` のとき通知 | 予定された仕事、`cli` |
| [`cli.database.install`](cli.md#clidatabaseinstall) | CLI `ex-native local-postgres install`、`ex-native garnet-app install` | チェーン (未実装) | 1000 / 3600000 | あり | `cli` |
| [`cli.local-postgres.provision`](cli.md) | CLI `ex-native local-postgres provision [--dry-run] [--worker-sid]` | チェーン (未実装) | 1000 / 3600000 | あり。`--dry-run` はなし | `cli` |
| [`cli.local-postgres.service`](cli.md) | CLI `ex-native local-postgres service start・stop・status` | チェーン (未実装) | 1000 / 3600000 | `status` のほかはあり | `cli` |
| [`cli.service.run`](cli.md) | CLI `ex-native service pg-local・garnet-app・garnet-test・pg-test・pg-backup` | 常駐 | - | あり | `excubitor` (監督役) |
| [`cli.remote-mcp.switch`](cli.md) | CLI `excubitor-remote-mcp status・disable・enable・revoke-all` | 単発 | 1000 / - | `status` のほかはあり | `cli` |
| [`cli.supervisor.run`](cli.md) | CLI `excubitor-supervisor [--service-name] [--port]` | 常駐 | - | あり | OS の予定された仕事 |
| [`cli.backend.run`](cli.md) | CLI `excubitor-backend [--service] [--safe] [--no-logs] [--node]` | 常駐 | - | あり | `excubitor` (監督役) |
