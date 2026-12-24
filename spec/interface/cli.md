---
title: CLI の API
type: interface
service: excubitor
domain: operator-cli
status: draft
---

# CLI の API

人、予定された仕事、catalog の項目が起動するコマンドのうち、本体の HTTP の口を呼ばずに自分で仕事をするものを定める。
どれも同じ PC の、その利用者の権限で動く。サービスと本体の操作は [`excubitorctl`](service-control.md#ctlrun) に、
本体の口を呼ぶだけのコマンド (`local-postgres initialize・roles・status`、`garnet-app users・status`、`test-clusters`、`pg-backup`) は
[local-databases.md](local-databases.md) に、`ex-native mcp` は [mcp.md](mcp.md) に書く。

確かめた版: e31a69f (2026-12-25、コードを読んだだけで、動かしていない)

## この文書の共通

| 項目 | 内容 |
|---|---|
| 動かす場所 | Excubitor の checkout。設定とデータはそこから読む |
| 出力 | 結果は標準出力 (多くは JSON)、案内と警告は標準エラー |
| 終了コード | 0 は成功、1 は失敗、2 は引数の誤り。違うものは表に書く |
| 期限 | 書いていなければ、コマンド全体の上限は無い |
| 呼び出しの識別 | 無い。同じコマンドを二度動かせば、二度実行する |

## コマンド

一行が一つの API である。

| 名前 | コマンド | 目的 | 副作用 | 答え方 | `waitMs` / `timeoutMs` | 使う相手 | 気を付けること |
|---|---|---|---|---|---|---|---|
| `cli.version.read` | `ex-native version` | 部品の版を見る | なし | 単発 | 1000 / - | `cli` | |
| `cli.dump.catalog` | `ex-native dump catalog` | 読み込んだ catalog を見る | なし | 単発 | 1000 / - | `cli` | |
| `cli.dump.env` | `ex-native dump env [code...]` | サービスに渡る環境変数を確かめる | なし | チェーン (運び方は未確定) | 1000 / 60000 | `cli` | 名前と値の SHA-256 だけを出す。値は出さない。拠点では本社の Vault を待つ |
| `cli.debug.read` | `ex-native debug yaml・listeners・identity・describe` | 部品の動きを確かめる | なし | 単発 | 1000 / - | `cli` | 開発用。出力の形は約束しない |
| `cli.agent-token.read` | `ex-native agent-token mesh・service <code>` | token を渡す | 無ければ作る | 単発 | 1000 / - | `cli` | 標準出力に token だけが出る。記録に残る所へ流さない |
| `cli.agent-token.rotate` | `ex-native agent-token rotate-mesh` | 拠点の token を替える | あり | 単発 | 1000 / - | `cli` | 前の token はすぐ使えなくなる。本体を再起動し、相手の拠点の登録も直す |
| `cli.mesh-legacy-monitor.update` | `ex-native mesh-legacy-monitor status・enable --reason <text>・disable` | 移行中の拠点に、古い token での監視だけを許す | `status` のほかはあり | 単発 | 1000 / - | `cli` | `reason` は 500 文字まで |
| [`cli.release.build`](#clireleasebuild) | `ex-native release <名前か YAML> [--version] [--dry-run] [--skip-build] [--skip-install] [--skip-archive]` | 配布物を組み立てる | あり。`--dry-run` はなし | チェーン (運び方は未確定) | 1000 / 10800000 | `cli` | |
| [`cli.package-audit.run`](#clipackage-auditrun) | `ex-native package-audit …` | 依存の更新と脆弱性を調べる | `--discord` のとき通知 | チェーン (運び方は未確定) | 1000 / 3600000 | 予定された仕事、`cli` | 終了コード 2 は「更新か脆弱性がある」(`--fail-on-updates`) も表す |
| [`cli.ergo-watch.run`](#cliergo-watchrun) | `ex-native ergo-watch [--deliver] [--json] [--config] [--state]` | Ergo を使う checkout の遅れを調べて知らせる | `--state` の folder、`--deliver` のとき通知 | チェーン (運び方は未確定) | 1000 / 3600000 | 予定された仕事、`cli` | |
| [`cli.database.install`](#clidatabaseinstall) | `ex-native local-postgres install`、`ex-native garnet-app install` | この PC に DB の実行物を置く | あり | チェーン (運び方は未確定) | 1000 / 3600000 | `cli` | |
| `cli.local-postgres.provision` | `ex-native local-postgres provision [--dry-run] [--worker-sid]` | Windows のサービスと folder を用意する | あり。`--dry-run` はなし | チェーン (運び方は未確定) | 1000 / 3600000 | `cli` | 管理者の権限が要る。形は [cli.database.install](#clidatabaseinstall) と同じで、単位は用意の手順ごと |
| `cli.local-postgres.service` | `ex-native local-postgres service start・stop・status` | Windows のサービスを動かす、止める | `status` のほかはあり | チェーン (運び方は未確定) | 1000 / 3600000 | `cli` | ふだんは `service.start` の `pg-local` を使う。形は同じで、単位は一つ |
| `cli.service.run` | `ex-native service pg-local・garnet-app・garnet-test・pg-test・pg-backup` | catalog の項目が、DB と定期の退避を動かす | あり | 常駐 | - / - | `excubitor` (監督役) | 止められるまで終わらない。操作は `service.start` と `service.stop` で行う |
| `cli.remote-mcp.switch` | `excubitor-remote-mcp status・disable・enable・revoke-all` | リモート MCP を止める、token を全部失効させる | `status` のほかはあり | 単発 | 1000 / - | `cli` | 再起動しなくても効く |
| `cli.supervisor.run` | `excubitor-supervisor [--service-name] [--port]` | 監督役を動かす | あり | 常駐 | - / - | OS の予定された仕事 | 止めても、起動済みのサービスと本体は残る |
| `cli.backend.run` | `excubitor-backend [--service] [--safe] [--no-logs] [--node]` | 本体を動かす | あり | 常駐 | - / - | `excubitor` (監督役) | |

`常駐` は、終わりを待つものではないという意味の、この文書だけの語である。

単発の受け入れケース:

| 入力・状況 | 期待結果 |
|---|---|
| 正しい引数 | 標準出力に結果、終了コード 0 |
| 知らない引数 | 使い方を標準エラーへ出し、2。`package-audit` と `ergo-watch` は 1 |
| `rotate-mesh` を、環境変数で token を決めている拠点で動かす | 何も変えずに 1 |

## チェーンのコマンドに共通する値

| 項目 | 内容 |
|---|---|
| 版 | 1 |
| 認証と認可 | OS の権限 |
| `retainMs` | 0。プロセスが終われば消える |
| `durable` | 副作用のあるものは `true` と宣言すべきだが、CLI のプロセスは再起動をまたがない。運び方と一緒に決める |
| `cancel` | `cooperative`。Ctrl+C |
| 同時に進める数 | 決めていない。`release` は同じ checkout で重ねない |
| 今の動き | 終わるまで結果を出さない。途中の行は標準エラーに出る |
| 切り替え | 運び方が決まるまで、今のまま。決まったら、単位の行を標準出力に順に出し、最後の行を結果にする |

`timeoutMs` は、今のコードに全体の上限が無いので、目標として置いた値である。外への一回の要求や子プロセスの上限は、部品ごとにある。

受け入れケースは、4 つとも次の 3 つを持つ。

| 入力・状況 | 期待結果 |
|---|---|
| 1 秒以内に終わる (`--dry-run`、導入済み) | 結果の一行だけ |
| 1 秒を超える | `pending` の行、単位が終わるごとの行、最後の結果 |
| 単位の一つが失敗 | 任意の単位なら続けて、結果に理由を入れる。必須なら後は `skipped`、終了コード 1 |

## cli.release.build

木と単位は [release.bundle.build](reviews-releases.md) と同じ。`--skip-build`、`--skip-install`、`--skip-archive` は、その単位を作らない。
`--dry-run` は計画だけを出し、宣言に誤りがあれば 1 で終わる。

## cli.package-audit.run

```text
package-audit
├─ audit
│  ├─ project  key=<checkout>   × 調べる checkout の数。並列 (同時の数は --concurrency)
│  └─ global                    この PC に入っている道具
└─ deliver     after audit      --discord のときだけ
```

`audit` は必須。`project` と `global` は任意で、失敗は結果の `issues` に入れる。
外の registry と GitHub を待つ。上限は `--timeout-ms` (一回の問い合わせ)。`deliver` の失敗は `notification-failed` (再試行可、`unknown`)。
深さは 3、単位は 256 まで。checkout が 250 を超えるときは束にする。結果は `updates, vulnerabilities, issues`。

## cli.ergo-watch.run

```text
ergo-watch
├─ inspect     checkout ごとの遅れを調べる (git)
└─ deliver     after inspect    --deliver のときだけ。Discord か Concordia
```

`inspect` は必須で、checkout ごとの失敗は `issues` に入れる。`deliver` の失敗は `notification-failed` (再試行可、`unknown`)。
深さ 2、単位 3。`data` は `issues` と、知らせた数。同じ内容を二度知らせないための控えを `--state` の folder に置く。

## cli.database.install

```text
database-install
├─ download    決めた版を取り、大きさとハッシュを確かめる
└─ unpack      after download
```

どちらも必須。失敗は `download-failed` (再試行可、`none`)、`checksum-mismatch` (再試行不可、`none`)、`unpack-failed` (再試行可、`partial`)。
深さ 2、単位 3。導入済みなら単位を作らずに終わる。`data` は `status:"installed"・"skipped", binDir`。
