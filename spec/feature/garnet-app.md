# 管制の PC のアプリ用 KVS (`garnet-app`)

仕様 ID `SPEC-EX-GARNET-APP`。実装は `src/garnet-app/`。catalog は `excubitor.catalog.yaml` の `garnet-app`。

- 使う側: Concordia と Revisor (イベントの配信・presence・進捗・レート制限・キャッシュ。正しさに関わる lease は Postgres に置く)
- 関連: [管制の PC の Postgres](local-postgres.md)、[native exe へ秘密を渡す起動ラッパー](secret-launcher.md)、[Vault](vault.md)

## 何を置くか

- 管制ごとに 1 つの Garnet を、管制の PC の上で Windows ネイティブに動かす。管制の間で共有しない。
- 共有キャッシュの `garnet` とは別のインスタンス。ポート・資格情報・バイナリの置き場を分ける。
- **メモリだけで動き、ディスクに何も書かない。** AOF・チェックポイント・storage tier・起動時の復旧を使わない。止めれば中身は消える (バックアップもしない)。
- KVS に置くものの決まり (全部のキーに TTL、本文と生の platform ID を置かない、人の ID はハッシュする) は、使う側の KVS の口が守る。

## 版と取得

- Garnet `2.2.14` の Windows x64 ReadyToRun の zip (`win-x64-based-readytorun.zip`)。中身は `net10.0/` だけ。
  SHA-256 `8d7a99ab34fce4ecdb6c63b54db03407fd442ac083514c752fe98328897e384a` (実測)。
- `GarnetServer.exe` は .NET に依存するので、.NET 10 (LTS) のランタイムの zip (`dotnet-runtime-10.0.15-win-x64.zip`) も固定して横に置く。
  SHA-256 `c9f219ad2ec570478f4b1950ae56f88a48e76cabba75e7f54764a1d8a9009e87` (実測。Microsoft が公開する SHA-512 とも照合した)。
  Garnet には `DOTNET_ROOT` でこのランタイムを渡し、PC 全体への .NET の導入はしない。
- どちらも公開から 2 週間を過ぎた版を選ぶ。取得した zip は SHA-256 が合うまで信用しない。合わなければ展開せず止まる。
  取得と展開は導入先の隣の作業フォルダで行い、途中で失敗しても半端な導入を残さない。展開には System32 の `tar.exe` を名指しで使う。
- 置き場は `%LOCALAPPDATA%\LUDIARS\garnet-app\bin\garnet-<版>\` と `...\bin\dotnet-runtime-<版>\` (env `EXCUBITOR_GARNET_APP_ROOT` で根を変えられる)。
  版とハッシュの合う marker があれば何もしない (冪等)。
- 版を上げるときは `src/garnet-app/release.ts` の版・資産名・URL・SHA-256 を同時に変え、ハッシュを実測してから書く。
  Garnet の zip の中の .NET の版が変わったら、ランタイムも合わせて上げる。
- 契約 C-63: 結果はそれぞれ `installed` か `skipped` で、exe とランタイムは導入先を指す。

## 動かし方

- catalog の `garnet-app` は `node dist/garnet-app/run.js` を起動する。これが次の順で Garnet を起動し、Garnet が止まったら非 0 で終わる
  (`restart_policy: always` が起動し直す)。
  1. 導入済みか確かめる (無ければ止まる)。
  2. 作業フォルダ (`<根>\work`) の ACL を起動ユーザーだけにし、**空であることを確かめる**。ファイルがあれば永続化がどこかで有効になったということなので、起動しない (名前だけを報告し、中身は読まない)。
  3. 同じ exe・同じポートで動いている前回の Garnet (ラッパーだけが落ちて残ったもの) を止める。ほかのポートのインスタンスには触らない。
  4. 起動ラッパーで ACL を一時ファイルに書き、Garnet を起動し、catalog のポートが接続を受けたら一時ファイルを消す。
- Garnet の作業フォルダは `<根>\work`。チェックポイントの置き場もここを指し、万一の書き込みがテストの見る場所に出るようにする
  (`--logdir` は storage tier なしでは Garnet が受け付けないので渡さない)。
- Excubitor はサービスをプロセスの木ごと止めるので、`run` を止めれば Garnet も止まる。止めて失うのは一時的なデータだけ。
- Excubitor が起動するユーザーで動く。データをディスクに持たないので、専用の OS の主体は使わない。
- 導入が終わるまで catalog の `autostart` は `false` にしておく。
- テスト用の `garnet-test` も同じ起動の作り (`startGarnet`) で、作業フォルダ・ポート・ユーザーだけが違う ([テスト用の Postgres と KVS](test-clusters.md))。

### Garnet の引数

| 引数 | 値 | 理由 |
|---|---|---|
| `--bind` | `127.0.0.1` | loopback だけ |
| `--port` | catalog の `port` | 正本は catalog |
| `--memory` | `256m` | メモリの上限 (既定は 16g)。超えた分は捨てられ、ディスクには書かれない |
| `--index` / `--index-max-size` | `32m` / `128m` | ハッシュの索引の初期と上限 |
| `--auth` / `--acl-file` | `Acl` / 一時ファイルのパス | ユーザーごとのパスワード |
| `--checkpointdir` | 作業フォルダ | 上を参照 |
| `--expired-key-deletion-scan-freq` / `--expired-object-collection-freq` | `60` | 期限の切れたキーとハッシュの項目を 60 秒ごとにメモリから消す |
| `--logger-level` | `Warning` | — |

渡さないもの (契約 C-64 とテストで確かめる): `--aof`、`--storage-tier`、`--recover`、`--checkpoint-freq`、`--readcache`、`--logdir`、`--file-logger`、
`--lua` (Lua は使わない。原子性は `MULTI` で取る)、`--cluster`、`--config-import-path`、`--enable-debug-command`、`--enable-module-command`、拡張の読み込み、`--password`。

## ポート

- 正本は Excubitor の catalog の `garnet-app` の `port`。コードに番号を書かない。
- 本体の setup は読み込み済みの catalog から、`run` は Excubitor が渡す `GARNET_APP_PORT` から読む。
- ポートを変えたら `users` (URL を書き直す) をやり直し、`garnet-app` と URL を使うサービスを再起動する。

## ユーザーとパスワード

人が用意して入れる秘密は 0。すべてのパスワードを setup が CSPRNG (32 バイト、base64url) で作り、Vault の secret に入れる。
画面・ログ・API の応答にパスワードを出さない (API は変数名と有無だけを返す)。

| ユーザー | 使う側 | パスワード (Vault secret) | URL (Vault secret) | 紐付け |
|---|---|---|---|---|
| `default` | — (無効。パスワード無しの接続を断る) | — | — | — |
| `concordia` | Concordia | `GARNET_APP_CONCORDIA_PASSWORD` | `CONCORDIA_KVS_URL` | `concordia` |
| `revisor` | Revisor | `GARNET_APP_REVISOR_PASSWORD` | `REVISOR_KVS_URL` | `revisor` |

- 権限はどのユーザーも `+@all -@admin -@dangerous`。`ACL`・`CONFIG`・`FLUSHALL`・`FLUSHDB`・`KEYS`・`SAVE`・`BGSAVE`・`DEBUG`・`MONITOR`・
  `CLIENT LIST`・`INFO`・レプリケーション・`COMMITAOF` は通らない (テストで確かめる)。
  `INFO` が通らないので、ioredis は `enableReadyCheck: false` で使う。
- Garnet の ACL にはキーとチャンネルのパターン (`~`・`&`) が無い。ユーザーで分けられるのはコマンドだけなので、
  キーは各サービスが自分の接頭辞 (`concordia:`・`revisor:`) の下にだけ置く (各サービスの KVS の口で守る)。
- `garnet-app` に紐付けるのは、パスワードそのものではなく SHA-256 のハッシュだけ (`GARNET_APP_ACL_HASHES`、JSON)。
  ACL のファイルにも `#<sha256>` だけを書き、平文 (`>`) は書かない (契約 C-65)。
  `run` はこの値を、既知のユーザーちょうどと 64 桁の 16 進だけからなることを確かめてから ACL にする (Vault の値でユーザーや規則を足せない)。
  権限はコードが決め、Vault からは受け取らない。
- URL は `redis://<ユーザー>:<パスワード>@127.0.0.1:<catalog のポート>`。Excubitor がサービスの起動時に Vault から env で渡す。
  紐付けは既存の紐付けに足す。拠点でそのサービスの値を本社から受け取っているときは、拠点の上書きに足す
  ([管制の PC の Postgres](local-postgres.md) と同じ)。
- ユーザーの一覧 (名前・用途・Vault の変数名・権限。パスワードは含まない) を Vault の共有の値 `GARNET_APP_USERS` (JSON) に記録する。

### 作る順と失敗の扱い

- `users`: パスワードの無いユーザー (と `rotate` に挙げたユーザー) のパスワードを作って Vault に入れる → パスワードからハッシュと URL を
  作り直し、変わったものだけ書く → 紐付ける。
- Garnet はディスクに状態を持たないので、サーバ側の手順は無い。毎回パスワードの値からハッシュと URL を作り直すので、
  途中で止まっても次の `users` で揃う。
- 応答の `restart` は `garnet-app` を先頭に、URL の変わったサービスを並べる。`garnet-app` は起動のときにだけ ACL を読むので、
  先に `garnet-app`、次にサービスの順に再起動する。
- 同時に 1 つしか動かさない (API は実行中に 409 を返す)。

### ローテーション

1. `npm run garnet-app -- users --rotate concordia,revisor`。
2. 応答の `restart` の順に Excubitor から再起動する。`garnet-app` の再起動で KVS の中身は消える (一時的なデータだけなので、使う側は空から始められるように作る)。

## 導入の手順 (運用者)

パスワードを入力する手順は無い。管理者の権限は要らない。

1. `npm run garnet-app -- install` — Garnet と .NET ランタイムの取得・SHA-256 の照合・展開。
2. `npm run garnet-app -- users` — パスワードを作って Vault に入れ、ハッシュを `garnet-app` に、URL をサービスに紐付ける。
3. Excubitor で `garnet-app` を起動する (常用するなら catalog の `autostart` を `true` にする)。
4. 応答の `restart` に出たサービス (concordia・revisor) を再起動する。

## API

ループバックの本体だけに載せる (拠点間のリスナーには載せない)。

- `GET /api/v1/garnet-app` — 導入の有無、ポート、Vault の変数名と有無 (値は返さない)
- `POST /api/v1/garnet-app/users` — `{ "rotate"?: ["<ユーザー>", ...] }`。応答は `{ passwords_set, restart }`

## テスト

- `src/garnet-app/garnet-app.test.ts` (`npm test`): 取得・検証・展開 (偽の取得)、ACL の中身と Vault の値の検査、引数、前回の残りの判定、
  起動の前提 (未導入・作業フォルダにファイル・Vault の値が無い)、Vault への保存・ハッシュ・URL・紐付け・ローテーション・途中停止からの回復・拠点の上書き、
  API、catalog の宣言。
- `src/garnet-app/garnet.integration.test.ts`: `GARNET_APP_TEST_ROOT` に `install` 済みの根を指すと、使い捨てのポートと作業フォルダで
  実際の Garnet を `run` と同じ経路で起動し、次を確かめてから止める。動いている `garnet-app` や共有の `garnet` には触らない。
  - パスワード無し・違うパスワード・他のユーザーのパスワードでは入れない。
  - 使う命令: `SET NX PX`、`PTTL`、`INCR`・`EXPIRE`・`TTL`、hash、`MULTI`/`EXEC`、期限切れ、ユーザーをまたぐ pub/sub (チャンネルとパターン)。
  - admin・dangerous の命令が `NOPERM` で、Lua が無効。
  - パスワードとハッシュが、どのプロセスのコマンドライン (`Win32_Process.CommandLine`) にも出力にも無く、ACL の一時ファイルが消えている。
  - **データのディレクトリに何も書かれない**: 書き込みと停止の後で、作業フォルダが空、一時ファイルの置き場が空、導入先のファイルが変わっていない。
  - 再起動すると空で、ローテーションの後は古いパスワードで入れず、新しいパスワードで入れる。
