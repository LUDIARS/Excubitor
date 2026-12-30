# 親 Concordia の配布物更新（隔離検収用）

| 経路 | この枝での扱い |
|---|---|
| 稼働版 `71343cfa` | 親サービスのプロセス管理ができる。署名した配布物を入れ替える処理はない |
| `native/wire-v4` の `e2b79fad` | `service.update` は Git checkout の更新。元の check、fetch、ff-only、submodule、明示 build、restart、監査、日次排他を独立した回帰試験に使用する。npm は呼ばない。親 Cc、Ex、ローカル Redis を対象にできない |
| `publish/sfpc-v4-linux` の `dfadd674` | 認証された起動・停止・再起動。配布物の更新権限を含まない |
| この候補 | 受け渡し済みの署名付き指示と配布物を `excubitorctl parent-update apply` で適用。Linux のビルドオプションは既定で無効。公開ポートや更新用 HTTP ルートは作らない |

旧ブラウザ・MCP の HTTP チェーン、遠隔配送・承認サービス、鍵発行、本番での自動反映は未接続。
Git の試験対象は `excubitor_checkout_update`。サービスリンクの `service:control` では更新できない。
この候補の受入条件はローカル管理者が初期化した専用領域であり、稼働中の AWS の環境をこの構成だと仮定しない。

## 受け取り側

Linux C++23 と libarchive 開発パッケージが必要。通常版の[ビルド](service-chain.md)に
`-DEXCUBITOR_PARENT_UPDATE=ON` を加え、同じ `excubitor_sfpc_checks` と CTest を実行する。
有効にした CLI の追加依存は libarchive。試験は使い捨ての署名鍵とローカル IPC を使う。

* 管理者が `EXCUBITOR_PARENT_UPDATE_ROOT` に専用の絶対パスを指定する。本人所有・0700 とする。
  `parent.json`、`publisher.pem`、`releases`、`current`、履歴、切替記録は配布側から書き込めないようにする。
  受け渡しは `incoming/` の4ファイルだけ。実行時に相手がパス、URL、コマンドを指定する口はない。
* `parent.json` の `host`、`service`（concordia）、`port`（ローカルの /v1/health）、
  `from`、`revision`（各40桁のコミット）、`sha256`（tar.gz の64桁）を、信頼する経路で独立に固定する。
  `publisher.pem` は許可した Ed25519 公開鍵。GitHub の ZIP ダイジェストは tar.gz の値と異なる。
* 既存の信頼済みカタログの親 `concordia` は `runtime: native`、作業場所 `current`、実行ファイル `current/concordia`。
  `current` は相対リンク `releases/<版>`。実行中の旧版と、別に管理した永続データが必要。
  `package.json` の version は既存の Ex が環境変数に渡す版情報だけに使う。Node も npm も不要。
* `incoming/order.json` は空白なしの UTF-8 JSON で action（parent.update.v1）、host、service、
  platform（linux）、arch（arm64 または x64）、revision、sha256、id（小文字16進32桁）、
  expires（UNIX 秒、受領から15分以内）、from の10項目。ファイルの正確なバイト列を署名した64バイトの
  `order.sig` と、Cc 公式パッケージの `MANIFEST.json`、`concordia.tar.gz` を照合する。
  公式 Cc の MANIFEST 自体は署名ではない。
* 停止前、起動後、復旧時に監督役の PID、実行ファイル、loopback 待受の所有者、`/v1/health` の
  native、org、版を検証する。新しい版の検収に失敗したら元のリンクと稼働を戻す。
  未完了の `pending` があれば別の更新を拒否する。管理者が `excubitorctl parent-update recover` で復旧する。
  失敗版は調査用に保持する。同じ版の再投入や使用済み id は拒否する。
  DB スキーマ変更やデータの巻き戻しは扱わない。並行する別の管理操作を止めて検収する。

## 試験

`native/tests/parent_update.py` は専用の旧版プロセスから開始し、誤対象、署名不一致、失効、ハッシュ不一致、
展開先の逸脱、版不一致によるロールバック、切替中断状態からの復旧、重複、無関係なサービスの PID を確認する。
第3引数に公式 ARM64 の展開済み配布ディレクトリを指定すると、最後だけ [Concordia の固定成果物](https://github.com/LUDIARS/Concordia/actions/runs/52672185713)
の `95a087c3967be818cf59893408f4618757ab8fb9` と tar.gz SHA-256
`3856e121fd534fa9c266f46733d6dd7b144998a50d36c6e1a2162866d591ca9f` を使う。
試験用の署名は検収環境で生成する。製品の発行者による署名や、本番での更新を証明するものではない。
