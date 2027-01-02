# メモリと CPU (`memory`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#memory`

必須パーツ:

- `memory-list`: メモリが増え続けている物と、上限を超えた物を見つけます。

## 読む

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
