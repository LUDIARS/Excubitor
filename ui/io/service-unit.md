# 部品を動かす・調べる (`service-unit`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#service-unit`。Excubitor 自身の画面でだけ開ける

受け取る値 (`#service-unit?名前=値`): `code`

必須パーツ:

- `unit-head`: いま動いているか、なぜ止まっているかを見ます。
- `unit-control`: 起動し、止め、再起動します。
- `log-lines`: うまく動かない訳を、ログから読みます。
- `unit-ports`: ポートの取り合いで起動できない時に、塞いでいるプロセスを止めます。

## 読む

### `service.read`

サービス 1 つの状態と、catalog の定義。段は `read`。使うパーツ: `unit-control`、`unit-head`

今の口: `GET /api/v1/services/:code`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、128 文字まで | 必須 | `{$props.code}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `catalog_snapshot.autostart` | 真偽 | 無い時がある |
| `catalog_snapshot.description` | 文字 (空あり) | 無い時がある |
| `catalog_snapshot.disabled` | 真偽 | 無い時がある |
| `catalog_snapshot.frontend_url` | 文字 (空あり) | 無い時がある |
| `catalog_snapshot.runtime` | 文字 | 無い時がある |
| `catalog_snapshot.start_script` | 文字 (空あり) | 無い時がある |
| `code` | 文字 | 必ず |
| `disk_version` | 文字 (空あり) | 必ず |
| `git_branch` | 文字 (空あり) | 必ず |
| `git_dirty` | 形の決まらない値 | 必ず |
| `git_hash` | 文字 (空あり) | 必ず |
| `health_checked_at` | 時刻 (ミリ秒) (空あり) | 必ず |
| `health_detail` | 文字 (空あり) | 必ず |
| `health_ok` | 真偽 (空あり) | 必ず |
| `health_reason` | 文字 (空あり) | 必ず |
| `health_trusted` | 真偽 | 必ず |
| `last_seen_at` | 時刻 (ミリ秒) (空あり) | 必ず |
| `name` | 文字 | 必ず |
| `ops.down_since` | 時刻 (ミリ秒) (空あり) | 必ず |
| `ops.last_exit` | 組 (空あり) | 必ず |
| `ops.last_exit.code` | 整数 | 無い時がある |
| `ops.restart.policy` | 文字 | 必ず |
| `ops.state_reason` | 文字 (空あり) | 必ず |
| `package_version` | 文字 (空あり) | 必ず |
| `port` | 整数 (空あり) | 必ず |
| `port_owner_reason` | 文字 (空あり) | 必ず |
| `reported_version` | 文字 (空あり) | 必ず |
| `state` | 文字 | 必ず |
| `version_reconcile` | `match` `mismatch` `unknown` | 必ず |

断り:

- `not_found`: 見つかりません。消されたか、名前が変わっています。

git_dirty は真偽ではなく 0 か 1 で返る

### `service.liveness`

サービス 1 つの、しばらくの死活。段は `read`。使うパーツ: `unit-liveness`

今の口: `GET /api/v1/services/:code/liveness`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、128 文字まで | 必須 | `{$props.code}` |
| `window_min` | 整数 | 任意 | `120` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `downtime.current_down_since` | 時刻 (ミリ秒) (空あり) | 無い時がある |
| `downtime.downtime_ms` | 整数 | 無い時がある |
| `downtime.incidents` | 整数 | 無い時がある |
| `series` | 並び | 必ず |
| `uptime_ratio` | 数 (空あり) | 必ず |
| `window_min` | 数 | 必ず |

知らないサービスでも断らず、空の並びを返す

### `memory.summary`

PC、サービス、WSL のメモリと CPU。段は `read`。使うパーツ: `memory-list`

今の口: `GET /api/v1/memory/summary`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `host` | 組 (空あり) | 必ず |
| `host.budget.cpu_budget_pct` | 数 (空あり) | 無い時がある |
| `host.budget.ok` | 真偽 (空あり) | 無い時がある |
| `host.budget.rss_budget_bytes` | 数 (空あり) | 無い時がある |
| `host.cpu_pct` | 数 (空あり) | 無い時がある |
| `host.cpu_spark` | 並び | 無い時がある |
| `host.detail.cpuCount` | 形の決まらない値 | 必ず |
| `host.detail.totalMemBytes` | 形の決まらない値 | 必ず |
| `host.external_bytes` | 整数 (空あり) | 無い時がある |
| `host.heap_total_bytes` | 整数 (空あり) | 無い時がある |
| `host.heap_used_bytes` | 整数 (空あり) | 無い時がある |
| `host.leak.slopeBytesPerHour` | 数 | 無い時がある |
| `host.leak.verdict` | `insufficient` `ok` `suspect` `leaking` | 無い時がある |
| `host.pid` | 整数 (空あり) | 無い時がある |
| `host.primary_source` | 文字 | 無い時がある |
| `host.rss_bytes` | 整数 (空あり) | 無い時がある |
| `host.sampled_at` | 時刻 (ミリ秒) | 無い時がある |
| `host.spark` | 並び | 無い時がある |
| `host.target_kind` | `service` `wsl` `host` | 無い時がある |
| `services[].budget.cpu_budget_pct` | 数 (空あり) | 必ず |
| `services[].budget.ok` | 真偽 (空あり) | 必ず |
| `services[].budget.rss_budget_bytes` | 数 (空あり) | 必ず |
| `services[].cpu_pct` | 数 (空あり) | 必ず |
| `services[].cpu_spark` | 並び | 必ず |
| `services[].detail.cpuCount` | 形の決まらない値 | 必ず |
| `services[].detail.totalMemBytes` | 形の決まらない値 | 必ず |
| `services[].external_bytes` | 整数 (空あり) | 必ず |
| `services[].heap_total_bytes` | 整数 (空あり) | 必ず |
| `services[].heap_used_bytes` | 整数 (空あり) | 必ず |
| `services[].leak.slopeBytesPerHour` | 数 | 必ず |
| `services[].leak.verdict` | `insufficient` `ok` `suspect` `leaking` | 必ず |
| `services[].name` | 文字 | 必ず |
| `services[].pid` | 整数 (空あり) | 必ず |
| `services[].primary_source` | 文字 | 必ず |
| `services[].rss_bytes` | 整数 (空あり) | 必ず |
| `services[].sampled_at` | 時刻 (ミリ秒) | 必ず |
| `services[].spark` | 並び | 必ず |
| `services[].target_key` | 文字 | 必ず |
| `services[].target_kind` | `service` `wsl` `host` | 必ず |
| `wsl[].budget.cpu_budget_pct` | 数 (空あり) | 必ず |
| `wsl[].budget.ok` | 真偽 (空あり) | 必ず |
| `wsl[].budget.rss_budget_bytes` | 数 (空あり) | 必ず |
| `wsl[].cpu_pct` | 数 (空あり) | 必ず |
| `wsl[].cpu_spark` | 並び | 必ず |
| `wsl[].detail.cpuCount` | 形の決まらない値 | 必ず |
| `wsl[].detail.totalMemBytes` | 形の決まらない値 | 必ず |
| `wsl[].external_bytes` | 整数 (空あり) | 必ず |
| `wsl[].heap_total_bytes` | 整数 (空あり) | 必ず |
| `wsl[].heap_used_bytes` | 整数 (空あり) | 必ず |
| `wsl[].leak.slopeBytesPerHour` | 数 | 必ず |
| `wsl[].leak.verdict` | `insufficient` `ok` `suspect` `leaking` | 必ず |
| `wsl[].name` | 文字 | 必ず |
| `wsl[].pid` | 整数 (空あり) | 必ず |
| `wsl[].primary_source` | 文字 | 必ず |
| `wsl[].rss_bytes` | 整数 (空あり) | 必ず |
| `wsl[].sampled_at` | 時刻 (ミリ秒) | 必ず |
| `wsl[].spark` | 並び | 必ず |
| `wsl[].target_key` | 文字 | 必ず |
| `wsl[].target_kind` | `service` `wsl` `host` | 必ず |

1 件も無い時: 「まだ測っていません。」、「WSL は動いていません。」

### `port.report`

ポートの割り当てと、使っているプロセス。段は `read`。使うパーツ: `unit-ports`

今の口: `GET /api/v1/ports`

渡す物は無い。

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `services[].code` | 文字 | 必ず |
| `services[].conflict` | 真偽 | 必ず |
| `services[].listening` | 真偽 | 必ず |
| `services[].pids` | 整数の並び | 必ず |
| `services[].port` | 整数 | 必ず |
| `services[].processNames` | 文字の並び | 必ず |
| `services[].role` | 文字 | 必ず |

1 件も無い時: 「決まったポートはありません。」

### `error.list`

ログから見つけたエラー。段は `read`。使うパーツ: `error-list`

今の口: `GET /api/v1/error-tasks`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `state` | `open` `ack` `resolved` `dismissed` `snoozed` | 任意 | `open` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `tasks[].id` | 文字 | 必ず |
| `tasks[].last_seen_at` | 時刻 (ミリ秒) | 必ず |
| `tasks[].occurrence_count` | 整数 | 必ず |
| `tasks[].service_code` | 文字 (空あり) | 必ず |
| `tasks[].service_name` | 文字 (空あり) | 必ず |
| `tasks[].severity` | 文字 | 必ず |
| `tasks[].summary` | 文字 | 必ず |

1 件も無い時: 「片付いていないエラーはありません。」

200 件まで

### `log.recent`

サービスの、さいきんのログ。段は `read`。使うパーツ: `log-lines`

今の口: `GET /api/v1/logs/recent`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `codes` | 文字、2000 文字まで | 任意 | `{$props.codes}` |
| `limit` | 整数 | 任意 | `{$props.size}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `logs[].channel` | 文字 | 必ず |
| `logs[].code` | 文字 | 必ず |
| `logs[].id` | 整数 | 必ず |
| `logs[].level` | 文字 (空あり) | 必ず |
| `logs[].line` | 文字 | 必ず |
| `logs[].ts` | 時刻 (ミリ秒) | 必ず |

1 件も無い時: 「ログはまだありません。」

codes は、コードをカンマで並べた文字。空なら全部。limit は 5000 まで

### `service.commits`

サービスのリポの、さいきんの変更。段は `read`。使うパーツ: `unit-commits`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/update/router.ts) にだけある。 想定する口: `GET /api/v1/services/:code/commits`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、128 文字まで | 必須 | `{$props.code}` |
| `limit` | 整数 | 任意 | `8` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `commits[].author` | 文字 | 必ず |
| `commits[].date` | ISO 8601 の時刻 | 必ず |
| `commits[].hash` | 文字 | 必ず |
| `commits[].subject` | 文字 | 必ず |

1 件も無い時: 「変更は読めませんでした。」

断り:

- `not_found`: 見つかりません。消されたか、名前が変わっています。

## 行う

### `service.control`

サービスを起動、停止、再起動する。段は `human`。行う前に確かめる。使うパーツ: `unit-control`

今の口: `POST /api/v1/services/:code/control`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、128 文字まで | 必須 | `{$props.code}` |
| `action` | `start` `stop` `restart` | 必須 | `start`、`restart`、`stop` |

答えの中身は使わない。行えたかどうかだけを見る。

断り:

- `not_found`: 見つかりません。消されたか、名前が変わっています。
- `invalid_body`: 入れた値の形が違います。
- `service_disabled`: 使わない設定のサービスなので、できません。
- `local_control_unavailable`: 起動と停止を受け持つ常駐のプログラムに、つながりません。PC で動いているかを確かめてください。
- `local_control_invalid_response`: 起動と停止を受け持つプログラムが、失敗を返しました。サービスのログを見てください。

ctx を付けて呼ぶと、チェーン (202 と続きの読み取り) で答える。コマンドが失敗した時は、error の無い 502 を返す

### `service.emergency`

ポートを塞ぐプロセスを止めるか、Claude に調べさせる。段は `human`。行う前に確かめる。使うパーツ: `unit-ports`

今の口: `POST /api/v1/services/:code/emergency`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、128 文字まで | 必須 | `{code}`、`{$props.code}` |
| `action` | `kill-port` `claude-port-fix` | 必須 | `kill-port`、`claude-port-fix` |
| `port` | 整数 | 任意 | `{port}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `pids` | 整数の並び | 必ず |
| `stdout` | 文字 | 必ず |

断り:

- `not_found`: 見つかりません。消されたか、名前が変わっています。
- `invalid_body`: 入れた値の形が違います。
- `service_disabled`: 使わない設定のサービスなので、できません。
- `local_control_unavailable`: 起動と停止を受け持つ常駐のプログラムに、つながりません。PC で動いているかを確かめてください。
- `local_control_invalid_response`: 起動と停止を受け持つプログラムが、失敗を返しました。サービスのログを見てください。

## 移る先

`#function-metrics`、`#logs`、`#service-security`、`#service-settings`、`#services`、`#updates`、`#vault`
