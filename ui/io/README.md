# シーンごとの IN/OUT

<!-- node ui/tools/build.mjs が作る。手で直さない -->

シーンが、どの操作に何を渡し、答えのどの欄を使うか。宣言と操作の形から作る。同じ名前の `.json` は機械が読む物、`.md` は人が読む物で、中身は同じ。

| シーン | 題 | 読む | 行う | まだ口が無い物 |
|---|---|---|---|---|
| [`ai-logs`](ai-logs.md) | AI を呼んだ記録 | 2 | 0 |  |
| [`attention`](attention.md) | 気をつける物 | 4 | 0 | 1 |
| [`aws-job`](aws-job.md) | AWS の計算ジョブ | 1 | 1 | 1 |
| [`aws-jobs`](aws-jobs.md) | AWS の計算 | 2 | 0 | 1 |
| [`aws-target`](aws-target.md) | AWS の実行先の設定 | 1 | 1 | 2 |
| [`aws-targets`](aws-targets.md) | AWS の実行先 | 1 | 1 | 2 |
| [`backup`](backup.md) | データベースの控え | 1 | 0 | 1 |
| [`colab`](colab.md) | Colab の計算 | 1 | 2 | 3 |
| [`daily-update`](daily-update.md) | 毎朝の更新 | 1 | 2 | 2 |
| [`domains`](domains.md) | ドメインと公開ホスト名 | 1 | 3 | 1 |
| [`errors`](errors.md) | エラー | 1 | 0 |  |
| [`function-metrics`](function-metrics.md) | 関数ごとの計測 | 2 | 0 |  |
| [`hub-measure`](hub-measure.md) | 計測 | 0 | 0 |  |
| [`hub-settings`](hub-settings.md) | 設定 | 0 | 0 |  |
| [`hub-work`](hub-work.md) | 更新と計算 | 0 | 0 |  |
| [`launch`](launch.md) | まとめて起動 | 2 | 3 |  |
| [`logs`](logs.md) | ログ | 2 | 0 |  |
| [`memory`](memory.md) | メモリと CPU | 1 | 0 |  |
| [`notifications`](notifications.md) | 知らせ | 1 | 4 |  |
| [`peers`](peers.md) | つなぐ拠点の登録 | 1 | 3 | 4 |
| [`ports`](ports.md) | ポート | 1 | 0 |  |
| [`release`](release.md) | 配る物の中身 | 1 | 0 |  |
| [`releases`](releases.md) | 配る物 | 1 | 0 |  |
| [`service`](service.md) | サービスの部品 | 1 | 0 |  |
| [`service-fields`](service-fields.md) | 起動に要る設定 | 2 | 0 | 1 |
| [`service-security`](service-security.md) | 安全の調べ | 1 | 0 | 1 |
| [`service-settings`](service-settings.md) | サービスの公開と設定 | 3 | 3 |  |
| [`service-unit`](service-unit.md) | 部品を動かす・調べる | 7 | 2 | 1 |
| [`services`](services.md) | サービス | 2 | 0 |  |
| [`site`](site.md) | 拠点の中身 | 1 | 1 | 2 |
| [`site-operation`](site-operation.md) | 頼んだ事の進み具合 | 1 | 0 | 1 |
| [`site-services`](site-services.md) | 拠点とサービスの受け持ち | 1 | 2 | 3 |
| [`sites`](sites.md) | 拠点 | 2 | 0 | 2 |
| [`terminal`](terminal.md) | サーバーへの接続 | 1 | 3 | 4 |
| [`terminal-edit`](terminal-edit.md) | 接続先を直す | 1 | 1 | 2 |
| [`terminal-key`](terminal-key.md) | ホスト鍵を見比べる | 1 | 0 | 1 |
| [`tunnel`](tunnel.md) | 外に公開している道 | 1 | 4 | 5 |
| [`updates`](updates.md) | 更新 | 1 | 2 | 3 |
| [`vault`](vault.md) | 環境変数 | 2 | 4 |  |
| [`vault-source`](vault-source.md) | 環境変数の受け取り先 | 4 | 2 | 2 |
| [`vault-use`](vault-use.md) | サービスに渡す環境変数 | 3 | 2 | 1 |
| [`viewer`](viewer.md) | ほかのサービスを見る | 1 | 0 | 1 |
| [`viewer-app`](viewer-app.md) | サービスの画面 | 1 | 0 | 1 |
| [`viewer-monitor`](viewer-monitor.md) | サービスの様子 (見るだけ) | 1 | 0 | 1 |
