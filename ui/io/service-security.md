# 安全の調べ (`service-security`)

<!-- node ui/tools/build.mjs が作る。手で直さない -->

開く所: `#service-security`

受け取る値 (`#service-security?名前=値`): `code`

必須パーツ:

- `security-report`: このサービスに、気をつける弱点があるかを読みます。

## 読む

### `service.security-report`

サービスの安全の調べの記録。段は `read`。使うパーツ: `security-report`

**Excubitor (C++) に、まだ口が無い。** 今は Node 版 (src/security-reports/router.ts) にだけある。 想定する口: `GET /api/v1/services/:code/security-report`

| 渡す物 | 型 | 必須 | 中身 |
|---|---|---|---|
| `code` | 文字、100 文字まで | 必須 | `{$props.code}` |

| 受け取って使う欄 | 型 | 必ずあるか |
|---|---|---|
| `report` | 組 (空あり) | 必ず |
| `report.author` | 文字 | 無い時がある |
| `report.communications.details` | 文字 | 無い時がある |
| `report.communications.status` | `reviewed` `findings` `unverified` | 無い時がある |
| `report.communications.summary` | 文字 | 無い時がある |
| `report.coverage.details` | 文字 | 無い時がある |
| `report.coverage.status` | `reviewed` `findings` `unverified` | 無い時がある |
| `report.coverage.summary` | 文字 | 無い時がある |
| `report.dependencies.details` | 文字 | 無い時がある |
| `report.dependencies.status` | `reviewed` `findings` `unverified` | 無い時がある |
| `report.dependencies.summary` | 文字 | 無い時がある |
| `report.observedAt` | ISO 8601 の時刻 | 無い時がある |
| `report.recordedAt` | ISO 8601 の時刻 | 無い時がある |
| `report.scope` | 文字 | 無い時がある |
| `report.vulnerabilities.details` | 文字 | 無い時がある |
| `report.vulnerabilities.status` | `reviewed` `findings` `unverified` | 無い時がある |
| `report.vulnerabilities.summary` | 文字 | 無い時がある |

断り:

- `invalid_service`: サービスのコードの書き方が違います。
- `not_found`: 見つかりません。消されたか、名前が変わっています。
- `report_read_failed`: 調べの記録を読めませんでした。

## 移る先

`#service-unit`
