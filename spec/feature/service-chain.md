# Linux 版 Excubitor のサービス操作

## サービスへの口

監督役が起動した通常モードの本体が、暗号化した `config.enc` の
`serviceRuntimeConfigs.excubitor.serviceLink` を起動時に読み取る。設定変更後は本体を再起動する。
設定なし、不備、鍵エラー、読み取り専用、安全モードではこの口は開かない。
既存のローカル管理と CLI は引き続き使える。

| 項目 | 内容 |
|---|---|
| `privateKey` | この Ex の Ed25519 秘密鍵（PEM）。稼働先で管理する |
| `cernereKey` | 信頼する Cr 公開鍵の SHA-256 指紋（小文字16進64桁）。鍵の移行中は2個までの配列も可 |
| `clientId`、`clientSecret` | Cr に登録した Ex の資格 |
| `service` | Cr の登録名。既定値は `excubitor` |
| `cernereUrl` | 同じマシンの Cr なら省略。別のマシンの Cr へ接続するときだけ WSS の接続先を指定 |

Cc から受けるのは同じユーザーの AF_UNIX（`excubitor`）だけ。`listen` を指定するとこの口は開かない。
受信用の公開ポート、17335、Tailscale は使わない。Cr には両者の公開鍵と `concordia` から
Ex への呼び出しを登録し、実行には `service:control` を与える。Portus の ServiceSession が登録を更新し、
ServiceTrust が要求ごとに資格の署名、期限、宛先、世代、接続の鍵との一致を確かめる。
[サービス操作](../interface/service-execute.md)の 0x03 と 0x04 だけを登録する。
自分自身、DMZ ビューアー、ローカル専用の Redis の変更は許可しない。

## 記録の持ち主

本体は `data/chains.lock` を保持し、`data/excubitor.sqlite` の
`service_executions` と `process_chains` に受付、状態と結果を保存する。
進行中は ReadChain で続きを受け取れる。切断で仕事を止めない。同じ要求を繰り返しても二重に実行しない。
本体の再起動で未完了の仕事は `interrupted` になり、結果の確定したものは保持期間中読み直せる。
Linux のシェル実行では、時間切れの際に専用のプロセスグループへ SIGTERM を送る。
監督役は既存の IPC v1 に加えてサービス操作の進捗を IPC v2 で返し、
`data/local-control-units.json` に操作 ID を保存する。停止を含む実行の所有者は引き続き監督役。

## 取り込み元と範囲

| 版 | 状態 |
|---|---|
| main `81e54ee` | 2系統の共通祖先 |
| `71343cfa` | 土台。Node を必要としない監督役、本体、CLI、ローカル管理、Vault ピアを維持 |
| native/wire-v4 `e2b79fad` | サービス操作、IPC v2、台帳、認証、試験を使用。Node の起動・HTTP 転送、他拠点・計算ジョブ用の 0x0d は含めない |
| native/session-runner `49616cc0` | Cc の試行台帳とやり取りする独立した一回実行用の製品。サービス操作には不要で、このパッケージには含めない |
| native/session-runner `9c46b140` | GitHub の枝でセッションの依頼と結果を運ぶ機能が増えた。サービス操作側の差分はない |
| Celeritas `551d5390` | `5d125355` の直後。終了と ReadChain が重なると古い番号へ push する不具合を修正。公開ヘッダーに変更なし |
| Portus `32659970`、Lapilli `ddb3a35b`、Lorica `bf6e494b` | wire v4 の固定版 |

## ビルドと再現試験

Linux、GCC 14、CMake 3.25 以上、Ninja、OpenSSL 3、Python 3。リポジトリのルートから実行する。

```sh
git submodule update --init lib/lapilli
cmake -S native -B out -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS_RELEASE="-O0 -DNDEBUG" -DEXCUBITOR_NATIVE_TESTS=OFF -DEXCUBITOR_SFPC_TESTS=ON
cmake --build out --parallel 3 --target excubitor_sfpc_checks
ctest --test-dir out --output-on-failure --no-tests=error
cmake --install out --prefix "$PWD/stage" --component excubitor --strip
python3 native/tests/sfpc_package.py stage/bin out/excubitor_sfpc_caller
```

試験は専用ディレクトリで鍵を生成し、試験用の Cr と Cc クライアントを別プロセスから実際の本体につなぐ。
管理 CLI で起動した子と停止を確認し、監督役と本体の再起動後に結果を再取得する。
実際の Cr、Cc との接続や本番切り替えは別途検収する。
