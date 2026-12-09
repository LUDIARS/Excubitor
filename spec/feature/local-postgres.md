# 管制の PC の Postgres (`pg-local`)

仕様 ID `SPEC-EX-LOCAL-POSTGRES`。実装は `src/local-postgres/`。catalog は `excubitor.catalog.yaml` の `pg-local`。

- 使う側: Concordia と Revisor (SQLite からの移行先)
- 関連: [native exe へ秘密を渡す起動ラッパー](secret-launcher.md)、[Vault](vault.md)

## 何を置くか

- 管制ごとに 1 つの Postgres 18 を、管制の PC の上で Windows ネイティブに動かす。管制の間で DB を共有しない。
- 共有の Postgres (各サービスの共有 DB) とは別のクラスタ。データ・ポート・資格情報を分ける。
- 版は 18 (公開から 1 年を超えたメジャー版)。
- テスト用の `pg-test` は同じ固定版のバイナリを使う別のクラスタ ([テスト用の Postgres と KVS](test-clusters.md))。
- 夜のバックアップ・戻す練習・戻す手順は [`pg-backup`](pg-backup.md)。

## なぜ Excubitor に置くか

ロールのパスワードは Vault に入れる。Vault (`vault.json`) を書くのは Excubitor の本体だけにする (別のプロセスから書くと
本体の書き込みと競合し、値を失う)。そこで setup の Vault に触れる部分 (initdb・ロール・パスワード・URL) は Excubitor の本体の中で動かし、
運用者の CLI はループバックの API を呼ぶだけにする。

## 版と取得

- EDB の Windows x64 の zip (`postgresql-18.7-2-windows-x64-binaries.zip`) に固定する。
  SHA-256 `74f3740a2e7844118857f297c2067d226f8f2b0652de96022ce54bb27cd60a79` (実測)。公開から 2 週間を過ぎたビルドを選ぶ。
- 取得した zip は SHA-256 が合うまで信用しない。合わなければ展開せず止まる。取得と展開は導入先の隣の作業フォルダで行い、
  途中で失敗しても半端な導入を残さない。
- 展開するのはサーバと道具 (`pgsql/bin`、`lib`、`share` とライセンス) だけ。pgAdmin・StackBuilder・文書・ヘッダは入れない。
  展開には System32 の `tar.exe` を名指しで使う (PATH 上の別の tar を拾わない)。
- 置き場は `%ProgramData%\LUDIARS\pg-local\bin\<版>\` (env `EXCUBITOR_PG_LOCAL_ROOT` で根を変えられる)。
  版とハッシュの合う marker があれば何もしない (冪等)。
- 版を上げるときは `src/local-postgres/release.ts` の版・資産名・URL・SHA-256 を同時に変え、ハッシュを実測してから書く。
  メジャー版を上げるときは `pg_upgrade` とサービスの登録のし直しが要る。
- 契約 C-60: 結果は `installed` か `skipped` で、bin は導入先の `pgsql/bin` を指す。

## 動かし方

- **専用の非管理者の OS の主体で動かす。** Windows サービス `ludiars-pg-local` を、その仮想アカウント
  `NT SERVICE\ludiars-pg-local` で動かす。仮想アカウントは管理者ではなく、そのサービスだけが持つ主体で、パスワードを管理しなくてよい。
- **データ** (`%ProgramData%\LUDIARS\pg-local\data`、サーバのログを含む) の ACL は、サービスのアカウント・SYSTEM・Administrators だけにし、
  持ち主を Administrators にする。Excubitor と AI セッションを動かす作業者の OS ユーザーは、データのファイルを直接読めない。
- **バイナリ** (`...\pg-local\bin`) はサービスのアカウントと Users に読み取り・実行だけを与え、持ち主を Administrators にする。
  作業者のユーザーがサービスの実行ファイルを差し替えられないようにするため。
- **Excubitor との分担**: catalog の `pg-local` は `node dist/local-postgres/run-service.js` を起動する。これがサービスを起動し、
  catalog のポート (Excubitor が env `PG_LOCAL_PORT` で渡す) が接続を受けるまで待ち、サービスが止まったら非 0 で終わる
  (`restart_policy: always` が起動し直す)。作業者のユーザーには、そのサービスの照会・起動・停止の権利だけを与える (管理者の手順で 1 回)。
- **止め方**: Excubitor は Windows でプロセスを強制終了するので、`run-service` を止めても DB は止めない (DB の強制終了はクラッシュになる)。
  DB を止めるときは `npm run local-postgres -- service stop` (正常な停止)。
- 導入が終わるまで catalog の `autostart` は `false` にしておく。

## ポート

- 正本は Excubitor の catalog の `pg-local` の `port`。コードに番号を書かない。
- 本体の setup は読み込み済みの catalog から、`run-service` は Excubitor が渡す `PG_LOCAL_PORT` から読む。
- ポートを変えたら `initialize` (設定を書き直す) と `roles` (URL を書き直す) をやり直し、サービスと、URL を使うサービスを再起動する。

## クラスタの設定

`initialize` が initdb (初回だけ) と設定の書き直し (毎回) をする。設定は `ludiars.conf` (`postgresql.conf` の最後から include) と
`pg_hba.conf` に書き、どちらも毎回コードから書き直す。

- initdb: `--locale-provider=builtin --builtin-locale=C.UTF-8 --locale=C --encoding=UTF8 --auth=scram-sha-256`。
  superuser のパスワードは起動ラッパーの一時ファイル (`--pwfile`) で渡し、終わったら消す。
- 接続: `listen_addresses = '127.0.0.1'`、`password_encryption = scram-sha-256`、`ssl = off`。
  `pg_hba.conf` は `127.0.0.1/32` と `::1/128` の `host ... scram-sha-256` の 2 行だけ。
  DB を別のマシンから使うことになったら、`ssl = on` と `hostssl` + `verify-full` を必須にしてから bind を広げる。
- WAL: `archive_mode = off`、`wal_recycle = off` (古いセグメントは再利用せず消す)、`max_wal_size = 256MB`。
- `idle_in_transaction_session_timeout = 60s` (開いたままのトランザクションで VACUUM が古い行を消せなくなるのを防ぐ)。
- 契約 C-61: 上の値と、pg_hba が loopback の scram-sha-256 の 2 行だけであること。

### ログ

サーバのログに SQL 文・パラメータ・値を出さない。

| 設定 | 値 | 理由 |
|---|---|---|
| `log_statement` | `none` | SQL 文を出さない |
| `log_min_duration_statement` | `-1` | 遅い文も出さない |
| `log_parameter_max_length` | `0` | パラメータを出さない |
| `log_parameter_max_length_on_error` | `0` | エラー時もパラメータを出さない |
| `log_min_error_statement` | `panic` | エラーになった文を出さない |
| `log_min_messages` | `log` | ふつうの ERROR の文面は値を引用しうる (`invalid input syntax for type integer: "<値>"`) ので、ERROR と WARNING はサーバのログに出さない。LOG・FATAL・PANIC は残る |
| `log_error_verbosity` | `terse` | DETAIL・HINT を出さない |
| `log_connections` / `log_disconnections` | 出さない | — |

- 保存は 7 日: `log_filename = postgresql-%a.log` (曜日ごとに 1 ファイル)、`log_rotation_age = 1d`、`log_truncate_on_rotation = on`。
- ログの置き場はデータの中 (`log/`) なので、ACL はデータと同じ。
- `log_min_messages = log` で失うもの: バックグラウンドの処理 (autovacuum など) の ERROR と WARNING。
  autovacuum の状態は `pg_stat_user_tables` などの統計で見る。

## ロールとパスワード

人が用意して入れる秘密は 0。superuser を含むすべてのロールのパスワードを、setup が CSPRNG (32 バイト、base64url) で作り、
Vault の secret に入れる。画面・ログ・API の応答にパスワードを出さない (API は変数名と有無だけを返す)。

| ロール | 持つもの | 入れる DB | パスワード (Vault secret) | URL (Vault secret) | 紐付け |
|---|---|---|---|---|---|
| `postgres` (superuser) | setup だけが使う | すべて | `PG_LOCAL_POSTGRES_PASSWORD` | — | — |
| `concordia_app` | DB `concordia` の持ち主 | `concordia` | `PG_LOCAL_CONCORDIA_APP_PASSWORD` | `CONCORDIA_DATABASE_URL` | `concordia` |
| `revisor_app` | DB `revisor` の持ち主 | `revisor` | `PG_LOCAL_REVISOR_APP_PASSWORD` | `REVISOR_DATABASE_URL` | `revisor` |
| `backup_reader` | `pg_read_all_data` (夜の `pg_dump`) | `concordia`、`revisor`、`postgres` | `PG_LOCAL_BACKUP_READER_PASSWORD` | `PG_LOCAL_BACKUP_READER_URL` | `pg-backup` |
| `db_maintainer` | `pg_checkpoint` (夜の `CHECKPOINT`。`VACUUM FULL` は表の持ち主のロールで行う) | `postgres` | `PG_LOCAL_DB_MAINTAINER_PASSWORD` | `PG_LOCAL_DB_MAINTAINER_URL` | — |

- superuser 以外のロールはすべて `NOSUPERUSER NOCREATEDB NOCREATEROLE NOREPLICATION NOBYPASSRLS`。
- どの DB も `PUBLIC` の `CONNECT`・`TEMPORARY` を外し、上の表のロールにだけ `CONNECT` を与える。
- DB は `TEMPLATE template0`、`LOCALE_PROVIDER builtin`、`BUILTIN_LOCALE 'C.UTF-8'` で作る。
- ロールの一覧 (ロール名・用途・Vault の変数名。パスワードは含まない) を Vault の共有の値 `PG_LOCAL_ROLES` (JSON) に記録する。
- URL は `postgres://<ロール>:<パスワード>@127.0.0.1:<catalog のポート>/<DB>`。Excubitor がサービスの起動時に Vault から env で渡す。
  紐付けは既存の紐付けに足す (ほかの変数を外さない)。catalog・repo には書かない。
  拠点でそのサービスの値を本社から受け取っている (取得元ピアがあり、ローカルの紐付けが無い) ときは、ローカルの紐付けを作ると本社の値が
  すべて外れるので、URL は拠点の上書き (`overrides`) に足す ([Vault](vault.md) の拠点の上書き)。
- 人が DB を見るための読み取りロール (pgweb など) は、このロール一式には入れない (別の作業)。

### 渡し方

- パスワードは手元で SCRAM-SHA-256 の verifier にしてから `ALTER ROLE ... PASSWORD '<verifier>'` で送る。平文はサーバへ届かない (契約 C-62)。
- psql には、superuser のパスワードを起動ラッパーの pgpass の一時ファイル (`PGPASSFILE`) で、SQL を起動ラッパーの一時ファイル (`-f`) で渡す。
  verifier も一時ファイルで渡す (verifier は総当たりの手がかりになるため、引数に出さない)。どちらも psql が終わったら消す。
- psql と initdb には Windows の動作に要る env (`PATH`、`SystemRoot`、`TEMP` など) だけを渡す。Excubitor の env (ほかの秘密を含みうる) は渡さない。
- psql の失敗は `VERBOSITY=sqlstate` で SQLSTATE だけを受け取り、それだけを報告する。

### 作る順と失敗の扱い

- `initialize`: superuser のパスワードを作って Vault に保存してから initdb を行う。initdb の後で失敗しても、パスワードの無いクラスタは残らない。
  前の試みで保存したパスワードが残っていれば、それを使う。データのフォルダにクラスタ以外のファイルがあれば initdb しない。
- `roles`: ロールと DB を冪等に作る → パスワードの無いロール (と `rotate` に挙げたロール) の新しいパスワードを `<変数名>_PENDING` に保存
  → 1 つのトランザクションでサーバに設定 → 本来の変数に移して `_PENDING` を消す → URL を作り直して紐付ける。
  - サーバが拒めば `_PENDING` を消し、もとのパスワードのまま。
  - 途中で止まっても、次の `roles` が `_PENDING` を設定し直して移す。superuser の新しいパスワードが既にサーバで効いていれば、
    `_PENDING` の値で接続し直す。Vault とサーバの食い違いは次の `roles` で解ける。
- 同時に 1 つしか動かさない (API は実行中に 409 を返す)。

### ローテーション

1. `npm run local-postgres -- roles --rotate concordia_app,revisor_app` (superuser も `postgres` で挙げられる)。
2. 応答の `restart` に出たサービスを Excubitor から再起動する (既存の接続は古いパスワードのまま切れないが、次の接続から新しい URL が要る)。

## アプリ側の DB エラー

アプリが DB のエラーを自分のログへ出すときは、1 つの口を通し、`DETAIL`・`WHERE`・`HINT`・メッセージ本文・パラメータ・行の値を落とし、
SQLSTATE・表名・制約名などの識別子だけを出す。この口は各サービスの DB 層に置く (Revisor・Concordia の移行の作業)。
Excubitor の setup も同じ決まりで、psql の失敗は SQLSTATE だけを出す。

## 導入の手順 (運用者)

パスワードを入力する手順は無い。

1. `npm run local-postgres -- install` — 取得・SHA-256 の照合・展開 (作業者のユーザー)。
2. `npm run local-postgres -- initialize` — Excubitor の本体が superuser のパスワードを作って Vault に入れ、initdb と設定を書く
   (作業者のユーザー、昇格しない)。
3. 管理者のシェルで `npm run local-postgres -- provision` — サービスの登録 (仮想アカウント)、データとバイナリの ACL と持ち主、
   作業者のユーザーへのサービスの起動・停止の権利。先に `--dry-run` で手順を確かめる。
4. Excubitor で `pg-local` を起動する (常用するなら catalog の `autostart` を `true` にする)。
5. `npm run local-postgres -- roles` — ロールと DB を作り、パスワードを作って Vault に入れ、URL を作ってサービスに紐付ける。
6. 応答の `restart` に出たサービスを再起動する。

`provision` の後は、データのフォルダを作業者のユーザーが読み書きできない (`status` の `cluster` は `null` になる)。
設定を書き直す (`initialize`) ときは、管理者が作業者のユーザーにデータのフォルダの書き込みを一時的に戻し、`initialize` の後で
`provision` をやり直す (`provision` は何度でも流せ、作業者の権利を外し直す)。新しい版のバイナリを置くときも同じ。

## API

ループバックの本体だけに載せる (拠点間のリスナーには載せない)。

- `GET /api/v1/local-postgres` — 導入・クラスタの有無、ポート、Vault の変数名と有無 (値は返さない)
- `POST /api/v1/local-postgres/initialize`
- `POST /api/v1/local-postgres/roles` — `{ "rotate"?: ["<ロール>", ...] }`。応答は `{ passwords_set, restart }`

## テスト

- `npm test` で、取得・検証・展開 (偽の取得)、設定の中身、ロールの文、パスワードを平文で送らないこと、Vault への保存・URL・紐付け、
  ローテーションとその失敗・途中停止からの回復、管理者の手順の内容、サービスの権利の SDDL を確かめる。
- `PG_TEST_BIN_DIR` に展開済みの `pgsql/bin` を指すと、一時フォルダに使い捨てのクラスタを作り (管理者権限は要らない)、
  設定の値・builtin C.UTF-8・ロールの権限 (他の DB に入れない、読み取りロールは書けない、`CHECKPOINT` は `db_maintainer` だけ)・
  ローテーション (古いパスワードで入れない、superuser も)・一時ファイルが残らないこと・サーバのログに値とパスワードが出ないことを確かめてから消す。
