---
title: 起動前の一括検査
type: feature
service: excubitor
domain: startup-preflight
status: draft
---

# 起動前の一括検査

サービスや Excubitor 自身を起動する前に、足りない物を**何も変えずに**まとめて調べ、1 回で全部返す。
口 (CLI・API・終了コード・JSON) は [preflight.md](../interface/preflight.md) に定める。

起動時の検査 (`native/src/supervisor/launch.cpp` の `preflight_failure`) は、最初に見つけた 1 件で止まり、起動セットから
外すかどうかだけを決める。この検査はそれを置き換えない。直す所を先に全部知るために使う。

## 守ること

- **変えない。** ファイル、DB、Vault、鍵、控え、プロセス、port に手を付けない。鍵の作成、ピアからの取得、控えの書き込み、
  ビルド、子プロセスの起動をしない。排他のロックも取らない。待ち受けの一覧を読むために `ss` などを呼ぶことだけは、既存の部品のまま使う。
- **値を出さない。** Vault と環境変数は、名前と、あるかどうかだけを出す。値は復号できるかを確かめるためにメモリ上で開き、すぐ消す。
  例外の文に入力の一部が入りうるもの (JSON の解析、HTTP の応答) は、そのまま出さず決まった文にする。
- **止まらない。** 1 件で打ち切らない。前の検査が落ちて調べられない項目は `unknown` にし、「調べたが問題なし」と混ぜない。

## 結果の種類

| `status` | 意味 | 例 |
|---|---|---|
| `ok` | 調べて、そろっていた | 実行ファイルがある |
| `warn` | 起動はできるが、知っておくこと | port が使用中、依存サービスが動いていない |
| `unknown` | 確認できなかった。不合格とは言えない | 外への照会が 401・503、ピアから受け取る Vault |
| `fail` | このまま起動すると失敗するか、別の物を壊す | 必須の環境変数が無い |

対象ごとの `result` と全体の `result` は、`fail` が 1 件でもあれば `fail`、無くて `unknown` があれば `unknown`、それ以外は `pass`。

## サービスの検査

| `id` | 調べること | 落ちたとき |
|---|---|---|
| `service.catalog` | catalog にコードがある。所有リポジトリの宣言が読めて、重複していない | `fail` |
| `service.disabled` | `disabled` ではない | `fail` |
| `service.runtime` | Excubitor が起動できる runtime (node、python、dev-process-md、app、native、docker-compose、android) | `fail` |
| `path.cwd`、`path.start_script`、`path.compose_file` | 必要な場所が宣言され、実在する | `fail` |
| `launch.plan` | 起動コマンドを組み立てられる。`dev-process.md` のコマンドも読む | `fail` |
| `launch.hot_reload` | 許可の無い watch・dev server ではない | `fail` |
| `launch.command` | コマンドの実行ファイルが PATH か指定の場所にある (docker、adb も) | `fail` |
| `launch.script` | `npm run <名前>`・`npm start`・`node --run <名前>` の名前が、cwd か上のフォルダの最も近い `package.json` にある | `fail`。別の package を指す指定 (`--workspace` など) は `unknown` |
| `build.artifact` | runtime native・app の実行ファイル、node・python に渡すファイル、android の apk がある | `build_command` があれば `warn` (起動時に作る前提)、無ければ `fail` |
| `build.dependencies` | `package.json` に依存があるとき、`node_modules` が cwd か上のフォルダにある | `warn` |
| `config.runtime` | 暗号化設定のサービス別の設定が読める | `fail` |
| `settings.public` | 公開設定の保存値が、今の許可に合う (Linux、`EXCUBITOR_SETTINGS=1` だけ) | `fail` |
| `env.required` | 必須の環境変数が、認められた取得元にある | `fail`。ピアから受け取るものは `unknown` |
| `env.ephemeral` | 実行ごとに渡す短命資格 | `warn`。Concordia からの起動でだけ渡り、手動の起動では不足になる |
| `vault.binding` | 紐付けた名前が登録済みで、復号でき、空でない。紐付け先のプロジェクトが 1 つに決まる | `fail`。ピアは `unknown` |
| `vault.key` | 紐付けがあるとき、Vault の鍵を読める | `fail` |
| `launch.credential` | Cernere の起動資格を使うかどうか | `warn`。起動の直前に取るので、事前には確かめない |
| `port.in_use` | 宣言した port が空いている | 下の表 |
| `port.declared` | 同じ port を別のサービスも宣言していない (開発版との組は除く) | `warn` |
| `dependency` | `depends_on` の相手が catalog にあり、無効でなく、動いているか、起動できる | 下の表 |

必須の環境変数の数え方と取得元は、起動時と同じ関数 (`process::env_requirements`) を使い、別に定義しない
([起動時の設定](runtime-env.md))。catalog の `env` に書いた値と Excubitor が渡す値は、公開と認める名前と形のときだけ必須を満たす。

### port

| 状態 | 結果 | 理由 |
|---|---|---|
| 空き | `ok` | |
| 主の port (`port`) を使用中 | `warn` | 起動の処理は、管理外の持ち主を止めてから起動する。起動済みの本人でもこう見える |
| 主の port を Docker などの転送プロセスが使用中 | `fail` | 起動すると転送プロセスを止め、全部のコンテナに影響する |
| ほかの port を使用中で、主の port は空き | `fail` | 起動の処理はこの port を空けないので、起動後に衝突する |
| ほかの port も主の port も使用中 | `warn` | 起動済みと見る |
| 待ち受けの一覧を読めない | `unknown` | 空きと区別する |

`tailscale_serve: true` のサービスでは、tailscaled の転送を占有に数えない (既存の規則のまま)。

### 依存

依存先も同じ検査をし、結果に `requested: false` の対象として並べる。頼まれていない対象の不足は、依存元の `dependency` に
まとめて反映し、全体の結果には直接は数えない。

| 依存先 | 結果 |
|---|---|
| 宣言 port が待ち受け中 | `ok` (持ち主が本人かは確かめない) |
| catalog に無い、無効 | `fail` |
| 待ち受けが無く、依存先の検査が `fail` | `fail` |
| 待ち受けが無く、依存先の検査が `fail` 以外 | `warn` (先に起動が要る) |
| port の宣言が無い、一覧を読めない | `warn`、依存先の検査が `fail` なら `fail` |

## Excubitor 自身の検査

コード `excubitor` を指定したときと、コードを省いたときに行う。Excubitor を再起動する前に、停止させずに確かめるためのもの。

| `id` | 調べること | 落ちたとき |
|---|---|---|
| `self.catalog` | `excubitor.config.yaml` と catalog を読める。外部の port 参照を解決できる | `fail`。読み飛ばした宣言は 1 件ずつ `warn` |
| `self.artifact` | 監督役と本体の実行ファイルが同じフォルダにある。または Node 版の `dist/server.js` と `dist/service-runner.js` がある | `fail` |
| `self.port` | `EXCUBITOR_PORT` が正しい | 不正は `fail`、未設定は `warn` (`--port` で渡す構成がある) |
| `self.data` | `data/` があって書き込める | `fail`。まだ無いときは `warn` (起動時に作る) |
| `self.state` | 監督役の状態ファイルが壊れていない | `fail` |
| `self.database` | SQLite のファイルである (先頭だけを読む。開かない) | `fail` |
| `self.master_key` | 暗号化設定があるとき、鍵を読める | `fail` |
| `self.config` | 暗号化設定を今の鍵で復号できる | `fail`。鍵を使えないときは `unknown` |
| `self.vault_key`、`self.vault` | Vault の鍵を読める。文書が正しく、全部の値と控えを復号できる | `fail`。鍵を使えないときの `self.vault` は `unknown` |
| `self.settings` | 本体の起動待ちの時間の設定が範囲内 | `warn` (既定値で動く) |
| `port.in_use` | 本体の port と、`ports` に宣言した port が空いているか、記録にある本体が使っている | `warn` |
| `origin.*` | 下の「公開経路の照合」 | 下の表 |

Linux では、鍵がまだ無いことだけなら不足にしない (初回起動で作る。[初回の鍵](linux-local-keys.md))。暗号化済みの設定や値が残っていて
鍵だけが無いときは `fail` にする。鍵のファイルの持ち主や権限が、起動時に断られるものなら `fail` にする。

### 公開経路の照合

侵入監視の設定 (`EXCUBITOR_INTRUSION_CONFIG`、既定は `data/intrusion-config.json`) があるときだけ行う。設定に残っているホストと、
Cloudflare Tunnel の実際の経路が食い違うと、[既存の公開元の引き継ぎ](intrusion-origin-adoption.md)の照合で本体の起動が
失敗する。これを、止める前に見つける。

| `id` | 調べること | 外への照会 |
|---|---|---|
| `origin.config` | 設定を読める。引き継ぎの指定と tunnel、許可リスト、catalog の `public-ingress` が合う | しない |
| `origin.approvals` | 承認の記録を読める | しない |
| `origin.credentials` | 照会用の資格と、監視の通知先がある (名前と有無だけ) | しない |
| `origin.rule` | 引き継ぎを指定した経路が、実際の設定に**ちょうど 1 件**ある | する |
| `origin.policy` | その経路の内容が、承認の記録か、設定に書いた元の内容と一致する | する |

- 照会は、`--external` (API では `external=true`) を付けたときだけ行う。`GET` だけを使い、tunnel ごとに 1 回、期限を付けて読む。
  付けなければ `origin.rule` は `unknown` になり、「照会していない」と書く。
- **不合格と、確認できなかったことを分ける。** 応答を正しく読めて、経路が無い・重複・内容が違うときだけ `fail`。
  401・403・429・5xx、時間切れ、接続の失敗、形の違う応答は `unknown` とし、理由の種類 (`http_503` など) だけを書く。
- 照会の失敗を、検査の側で繰り返さない。もう一度確かめるかは、呼んだ側が決める。

この照合は、起動時の検査の一部を先に行うもので、次は見ない。設定の全項目の値域、経路の指紋、Access の必須条件、
移行後の形。これらの判定を持つ C++ 版の侵入監視が main に入ったら、その関数に置き換える。

## 調べないこと

- 起動した後の正常性、ビルドが成功するか、共有ライブラリの欠落。
- Docker エンジン、Android 端末、データベース、Cernere への接続。
- `remote_peers` に保存した資格の復号と、拠点間の設定。
- 検査した後に変わったこと。検査は予約ではなく、起動時の検査はこれまでどおり行う。
- CLI で調べるときの、監督役との環境変数の違い。CLI は自分の環境変数で、API は監督役から受け継いだ本体の環境変数で調べる。
  どちらで調べたかを `environment` に出す。

## 部品

`native/src/preflight/` に置く。旧 Node (`src/`) には足さない。

| ファイル | 役割 |
|---|---|
| `report` | 結果の型、JSON、終了コード、人が読む文 |
| `service_checks`、`env_checks`、`port_checks` | サービスの検査 |
| `self_checks`、`origin_checks` | Excubitor 自身の検査、公開経路の照合 |
| `preflight` | 対象を決め、catalog・待ち受け・暗号化設定を 1 回だけ読んで、全部の検査に渡す |
| `cli` | `excubitorctl preflight` の引数と出力 |
| `launch_arguments` | node・python・npm の引数から、起動するファイルか `package.json` のスクリプトかを読み分ける |
| `platform`、`public_settings` | OS で違うこと (実行ファイルの探し方、鍵の権限)、Linux だけの公開設定 |

Vault の「名前と状態」は `vault::Vault::inspect` が返す。値は返さない。

## 受け入れケース

| ケース | 期待 |
|---|---|
| cwd、実行ファイル、必須の環境変数 2 個、副の port が同時に不足 | 4 種類とも 1 回で返り、終了コード 1 |
| 紐付け済みだが未登録、復号不能、空の値 | 名前ごとに別の理由。値は出力のどこにも無い |
| 全部そろっている | `pass`、終了コード 0 |
| ピアから受け取る Vault | `unknown`、終了コード 3。ピアへ照会せず、控えも変わらない |
| 経路が実際の設定に無い、2 件ある | `origin.rule` が `fail` |
| 照会が 401、503、JSON でない応答 | `origin.rule` が `unknown`。`fail` にしない |
| `node --run <名前>` で起動し、名前が `package.json` にある | 名前をファイルとして探さず、`pass`。無い名前なら `launch.script` が `fail` |
| 検査の前後 | 対象フォルダの全ファイルの内容と一覧が同じ |
