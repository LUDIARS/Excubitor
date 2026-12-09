# テスト用の Postgres と KVS (`pg-test`・`garnet-test`) と共通のテストの道具

仕様 ID `SPEC-EX-TEST-CLUSTERS`。実装は `src/pg-test/`・`src/garnet-test/`・`src/test-clusters/`・`packages/test-db/`。
catalog は `excubitor.catalog.yaml` の `pg-test` と `garnet-test`。

- 使う側: Concordia と Revisor の DB・KVS のテスト (Postgres への移行の段階 B 以降)
- 関連: [管制の PC の Postgres](local-postgres.md)、[管制の PC のアプリ用 KVS](garnet-app.md)、
  [native exe へ秘密を渡す起動ラッパー](secret-launcher.md)、[Vault](vault.md)

## 何を置くか

| もの | 中身 |
|---|---|
| `pg-test` | テスト用の Postgres 18。`pg-local` とは**別のクラスタ** (データの置き場・ポート・パスワードが別)。本番のデータを入れない |
| `garnet-test` | テスト用の Garnet。`garnet-app` とは別のインスタンス (作業フォルダ・ポート・ユーザーが別)。メモリだけ |
| `@ludiars/test-db` (`packages/test-db/`) | 使い捨ての DB とキーの接頭辞を作って消す共通の道具。vitest と node:test の両方から使う |
| `packages/test-db/templates/github-actions-db-tests.yml` | GitHub Actions の雛形 |

## `pg-test`

- バイナリは `pg-local` と同じ固定版 (`npm run local-postgres -- install` で入るもの) を使う。データ・ポート・パスワードは共有しない。
- データは `%LOCALAPPDATA%\LUDIARS\pg-test\data` (env `EXCUBITOR_PG_TEST_ROOT` で根を変えられる)。根の ACL は起動ユーザーだけにする。
  Excubitor が起動するユーザーで動く (テストのデータしか持たないので、専用の OS の主体は使わない)。
- **起動のたびに空から作り直す**。catalog の `pg-test` は `node dist/pg-test/run.js` を起動し、これが次の順で動く。
  1. 前回の残り (ラッパーだけが落ちて動き続けた postgres) があれば、データのフォルダの `postmaster.pid` を使って `pg_ctl stop -m immediate` で止める
     (pg_ctl がそのフォルダの postmaster であることを確かめるので、ほかのクラスタには触らない)。
  2. データのフォルダを消す。
  3. **その起動の中だけで使う superuser のパスワード**を乱数で作り、起動ラッパーの一時ファイル (`--pwfile`) で initdb に渡す。
  4. 設定を書く (下)。postgres を起動し、catalog のポートが受けるまで待つ。
  5. superuser で psql を 1 回だけ流し (パスワードは起動ラッパーの pgpass の一時ファイル)、テスト用のロールを作る。
  6. superuser のパスワードを捨てる。**以後、誰も superuser でログインできない。** Vault にも残らない。
  7. postgres が止まったら非 0 で終わる (`restart_policy: always` が起動し直し、また空から作る)。
- Excubitor はプロセスの木ごと強制終了するが、次の起動でデータを捨てるので失うものは無い。
- 起動ラッパーの名前は `pg-test-initdb`・`pg-test-psql` で、`pg-local` の setup とは一時ファイルの置き場が別 (互いの前回の残りの掃除が、動いている相手のファイルに触らない)。

### ロール

| ロール | 持つもの | 入れる DB |
|---|---|---|
| `ludiars_test` | `LOGIN CREATEDB` だけ。`NOSUPERUSER NOCREATEROLE NOREPLICATION NOBYPASSRLS`。`pg_read_server_files`・`pg_write_server_files`・`pg_execute_server_program` を含め、事前定義のロールを持たない | `postgres` (DB を作る・消すため)、自分で作った DB |

- パスワードは Vault の SCRAM-SHA-256 の verifier (`PG_TEST_ROLE_VERIFIER`) をそのまま設定する。`pg-test` は平文のパスワードを持たない。
  verifier は SCRAM の形にちょうど合うものだけを通し (Vault の値で SQL を足せない)、エラーに値を出さない (契約 C-66)。
- `postgres` と `template1` の `PUBLIC` の `CONNECT`・`TEMPORARY` を外す。

### 設定

`pg-local` と同じ接続・認証・WAL・ログの設定 (loopback だけ、`scram-sha-256`、`pg_hba.conf` は loopback の 2 行だけ、
ログに文・パラメータ・値を出さない。[管制の PC の Postgres](local-postgres.md) の表) に、テスト用の設定を足す (契約 C-67)。

| 設定 | 値 | 理由 |
|---|---|---|
| `cluster_name` | `ludiars-pg-test` | テスト用のクラスタと分かる |
| `fsync` / `synchronous_commit` / `full_page_writes` | `off` | データは起動のたびに捨てるので、耐久性より速さを取る。`pg-local` には使わない |

## `garnet-test`

- `garnet-app` と同じ起動の作り (`src/garnet-app/server.ts` の `startGarnet`): 固定版の導入の確認、作業フォルダの ACL と空であることの確認、
  同じ exe・同じポートの前回の残りを止める、起動ラッパーで ACL を一時ファイルに書いて起動しポートが受けたら消す、メモリだけ、同じ引数 (`garnet-app` の表)。
- バイナリは `garnet-app` と同じ固定版 (`npm run garnet-app -- install`)。作業フォルダは `%LOCALAPPDATA%\LUDIARS\garnet-test\work`
  (env `EXCUBITOR_GARNET_TEST_ROOT`)。起動ラッパーの名前は `garnet-test`。
- ユーザーは `default` (無効) と `ludiars_test` (`+@all -@admin -@dangerous`) だけ。`garnet-test` に紐付けるのは SHA-256 のハッシュ
  (`GARNET_TEST_ACL_HASHES`) だけで、`run` は既知のユーザーちょうど・64 桁の 16 進であることを確かめてから ACL にする。
- Garnet の ACL にはキーのパターンが無い。テストは共通の道具がくれる接頭辞 (`test:...:`) の下にだけキーを置き、終わったら消す。

## 資格情報 (Vault)

人が用意して入れる秘密は 0。パスワードは Excubitor の本体が CSPRNG (32 バイト、base64url) で作り、すべて Vault の `secret` に入れる。
テスト用の資格情報も `secret` のまま、Excubitor と Revisor が起動するテストにだけ渡す。

| 変数 (Vault secret) | 中身 | 紐付け |
|---|---|---|
| `PG_TEST_PASSWORD` | `ludiars_test` のパスワード | — (本体の setup だけが使う) |
| `PG_TEST_ROLE_VERIFIER` | その SCRAM-SHA-256 の verifier | `pg-test` |
| `TEST_DATABASE_URL` | `postgres://ludiars_test:<password>@127.0.0.1:<pg-test のポート>/postgres` | `revisor` |
| `GARNET_TEST_PASSWORD` | `ludiars_test` (KVS) のパスワード | — |
| `GARNET_TEST_ACL_HASHES` | そのハッシュ (`{"ludiars_test":"<sha256>"}`) | `garnet-test` |
| `TEST_KVS_URL` | `redis://ludiars_test:<password>@127.0.0.1:<garnet-test のポート>` | `revisor` |

- URL を紐付けるのは `revisor` だけ。Revisor のワーカーが、DB が要る印の付いた登録テストの子プロセスにだけ渡す (Revisor の作業)。
  Concordia などほかのサービスの env には入れない。
- 紐付けは既存の紐付けに足す。拠点でそのサービスの値を本社から受け取っているときは拠点の上書きに足す ([管制の PC の Postgres](local-postgres.md) と同じ)。
- アカウントの一覧 (クラスタ・アカウント・権限・変数名。パスワードは含まない) を共有の値 `TEST_CLUSTERS_ACCOUNTS` に記録する。
- `credentials` は毎回パスワードから verifier・ハッシュ・URL を作り直して、変わったものだけを書く。verifier はそれ自身の salt で計算し直して
  パスワードと合うかを確かめる。途中で止まっても次の `credentials` で揃う。
- 応答の `restart` は、`pg-test`・`garnet-test` (起動のときにだけ verifier / ハッシュを読む) を先に、次に URL の変わったサービスを並べる。
- 同時に 1 つしか動かさない (API は実行中に 409 を返す)。

### ローテーション

1. `npm run test-clusters -- credentials --rotate pg-test,garnet-test` (片方だけでもよい)。
2. 応答の `restart` の順に Excubitor から再起動する。どちらのクラスタも再起動で中身が消える (テストのデータだけ)。

## ポート

- 正本は catalog の `pg-test`・`garnet-test` の `port`。コードに番号を書かない。`pg-local`・`garnet-app` とは別の番号にする。
- `run` は Excubitor が渡す `PG_TEST_PORT`・`GARNET_TEST_PORT` から、本体の setup は読み込み済みの catalog から読む。
- ポートを変えたら `credentials` をやり直し (URL を書き直す)、応答の `restart` のサービスを再起動する。

## 共通の道具 `@ludiars/test-db`

`packages/test-db/` に置く、ビルドの要らない ES module (型は `.d.ts`)。ドライバは使う側の `postgres` (postgres.js) と `ioredis` を使う (peer dependency)。

### 守り

- URL は `TEST_DATABASE_URL`・`TEST_KVS_URL` から読む (引数でも渡せる)。**無いときは skip にせず、理由を書いて失敗する** (`MissingTestEnvError`)。
- アカウントが `ludiars_test` でない URL、loopback でない URL は断る (`pg-local` / `garnet-app` のアカウントや superuser を拒む)。
  エラーに URL (パスワードを含む) を出さない。
- Postgres では接続した後に、ロールが superuser でない・`CREATEROLE` を持たない・サーバのファイルとプログラムのロールを持たない・`CREATEDB` を持つことを確かめる。
- DB のエラーは SQLSTATE だけを報告し、サーバのメッセージ (値を引用しうる) を出さない。

### Postgres

| 関数 | すること |
|---|---|
| `createTestDatabase({ template? })` | `t_<時刻>_<pid>_<乱数>` の DB を作り、`{ name, url, drop }` を返す。`template` が無ければ `TEMPLATE template0`・builtin `C.UTF-8` で空の DB を作る。ひな形の使用中 (SQLSTATE 55006) は少し待って作り直す |
| `ensureTemplate({ key, migrate })` | `tpl_<key>` が無ければ作って `migrate(url)` を 1 回だけ当て、`COMMENT` で完成の印を付ける。並んだ呼び出しは advisory lock で待つ。印の無い作りかけは消して作り直す。key は migration のハッシュにする (スキーマが変われば新しいひな形になる) |
| `drop()` / `dropTestDatabase(name)` | `DROP DATABASE ... WITH (FORCE)` (開いている接続を切る)。道具が作った名前 (`t_`・`tpl_`) だけを消せる |
| `sweepStaleDatabases({ olderThanMs })` | 強制終了などで残った `t_` の DB を、名前の時刻から既定 6 時間を過ぎたものだけ消す。ひな形は残す |

### KVS

| 関数 | すること |
|---|---|
| `createKeyPrefix({ namespace? })` | `test:[<namespace>:]<時刻>:<pid>:<乱数>:` の接頭辞と `cleanup` を返す。テストのキーはすべてこの下に置く |
| `cleanup()` | 接頭辞の下のキーを `SCAN` + `UNLINK` で消して接続を閉じる。道具の接頭辞 (`test:`) 以外は断る |

接続は `enableReadyCheck: false` (Garnet はテスト用のユーザーにも `INFO` を断る)。

### テストの枠からの使い方

```js
// vitest
import { useKeyPrefix, useTestDatabase } from '@ludiars/test-db/vitest';
// node:test
import { useKeyPrefix, useTestDatabase } from '@ludiars/test-db/node-test';

const db = useTestDatabase({ template: { key: MIGRATIONS_HASH, migrate: applyMigrations } });
const kvs = useKeyPrefix({ namespace: 'revisor' });
// テストの中で db.url / db.name / kvs.url / kvs.prefix を使う
```

- ファイルごとに before で作り、after で消す (vitest は `beforeAll`/`afterAll`、node:test は `before`/`after`)。
- before が失敗した (env が無い・繋がらない) ときに `db.url` を読むと、理由の付いたエラーになる。
- ファイルごとに DB を作るか、スキーマで分けるかは速さを測って使う側が決める (移行の段階 B のタスク)。

### 取り込み方

Concordia の `lib/` の中のパッケージと同じく、使う側のリポジトリに写して `file:` で入れる。

```
node <Ars>/Excubitor/packages/test-db/vendor.mjs <使う側のリポジトリ>          # lib/test-db へ写し、VENDORED.json (元の commit と各ファイルの SHA-256) を書く
node <Ars>/Excubitor/packages/test-db/vendor.mjs <使う側のリポジトリ> --check  # 写しが元と同じか (違えば exit 1)
```

- 使う側の `package.json` の devDependencies に `"@ludiars/test-db": "file:lib/test-db"` と、`postgres`・`ioredis` を入れる。
- 直すのは Excubitor の `packages/test-db/` だけ。写しは直さず、もう一度写す。
- npm は git の依存のサブディレクトリを取り出せないので、git の依存にはしない。

### Revisor の登録テストへの渡し方

- Revisor のワーカーは Excubitor から受け取った `TEST_DATABASE_URL`・`TEST_KVS_URL` を、DB が要る印の付いた登録テストの子プロセスにだけ渡す。
- Augur は bus の `env` に挙げた変数だけを子に渡す (`.augur/tests.config.json` の `buses.<名前>.env`)。DB のテストは 2 つの変数を挙げた bus で走らせ、
  ほかのテストの bus には入れない。この配線は Revisor (R-4)・Concordia (C-7) の作業。

## GitHub Actions の雛形

`packages/test-db/templates/github-actions-db-tests.yml` を使う側の `.github/workflows/` に写す。

- Postgres は `services:` の `postgres:18.x`、Garnet は `ghcr.io/microsoft/garnet:2.2.x` を、どちらも digest で固定する。
  Garnet には引数 (ACL 認証・ACL のファイル) が要り、`services:` では渡せないので、`docker run` で起動する。どちらも `127.0.0.1` にだけ公開する。
- 資格情報はワークフローの中で作る (`packages/test-db/src/ci-prepare.js`)。リポジトリにも GitHub の設定にも秘密を置かない。
  1. テスト用のロールと KVS のユーザーのパスワードを乱数で作り、ログで伏せる (`::add-mask::`)。
  2. service の superuser でロール `ludiars_test` (`CREATEDB` だけ、SCRAM の verifier) を作り、superuser のパスワードを誰も持たない乱数に替える。
  3. Garnet の ACL のファイル (default は無効、テスト用のユーザーはハッシュだけ) を書く。
  4. `TEST_DATABASE_URL`・`TEST_KVS_URL` を `$GITHUB_ENV` に足し、後の手順のテストに渡す。
- service の起動に使う superuser のパスワードは、その job のコンテナの中でだけ有効で、手順 2 で替わる。

## 導入の手順 (運用者)

パスワードを入力する手順は無い。管理者の権限は要らない。

1. バイナリ: `npm run local-postgres -- install` と `npm run garnet-app -- install` (済んでいれば何もしない)。
2. `npm run test-clusters -- credentials` — パスワードを作って Vault に入れ、verifier を `pg-test` に、ハッシュを `garnet-test` に、URL を `revisor` に紐付ける。
3. Excubitor で `pg-test` と `garnet-test` を起動する (常用するなら catalog の `autostart` を `true` にする)。
4. 応答の `restart` に出た `revisor` を再起動する。

状態は `npm run test-clusters -- status` (ポートと変数の有無。値は出さない)。

## API

ループバックの本体だけに載せる (拠点間のリスナーには載せない)。

- `GET /api/v1/test-clusters` — ポート、Vault の変数名と有無 (値は返さない)
- `POST /api/v1/test-clusters/credentials` — `{ "rotate"?: ["pg-test" | "garnet-test", ...] }`。応答は `{ passwords_set, restart }`

## テスト

- `npm test`:
  - `src/pg-test/pg-test.test.ts`: 置き場、ポート、ロールの文 (CREATEDB だけ、verifier の検査)、設定、起動の前提 (未導入・verifier が無いときはデータに触らない)、前回のデータの消去、契約 C-66・C-67。
  - `src/garnet-test/garnet-test.test.ts`: 置き場 (バイナリは共有、作業フォルダは別)、`garnet-app` と違う名前・変数・ユーザー、ハッシュだけの ACL。
  - `src/test-clusters/test-clusters.test.ts`: Vault への保存・verifier・ハッシュ・URL・紐付け (`revisor` だけ)、2 回目は何もしない、ローテーション、
    途中停止からの回復、ポートの変更、拠点の上書き、値を出さない状態、API、catalog の宣言。
  - `packages/test-db/test/test-db.test.ts`: 守り (アカウント・loopback・URL を出さない)、名前、env が無いときに失敗すること (枠の hook も)、
    DB の作成・ひな形・削除・掃除・ロールの検査 (偽のドライバ)、キーの接頭辞、ci-prepare、雛形の固定と loopback、写しと `--check`。
- `src/test-clusters/test-clusters.integration.test.ts`: `PG_TEST_BIN_DIR` (展開済みの `pgsql/bin`) と `GARNET_APP_TEST_ROOT`
  (`garnet-app` の導入済みの根) を指すと、使い捨てのポートとフォルダで実際の `pg-test`・`garnet-test` を `run` と同じ経路で起動し、次を確かめてから止めて消す。
  動いている `pg-local`・`garnet-app`・`pg-test`・`garnet-test` には触らない。バイナリが無いと動かないので、指定が無ければ skip する
  (`pg-local`・`garnet-app` の結合テストと同じ。使う側の DB のテストは env が無ければ失敗する)。
  - ロールが `CREATEDB` だけ (superuser でない、事前定義のロールが無い、`pg_read_file`・`COPY TO PROGRAM`・`CREATE ROLE`・自分を superuser にするのが `42501`)、
    違うパスワードは `28P01`、設定の値。
  - パスワード・verifier・ハッシュがどのプロセスのコマンドラインにも出力にも無く、一時ファイルが残らない。
  - 道具で DB を作る・ひな形から写す (migrate は 1 回)・接続中でも消す・古いものを掃除する。builtin `C.UTF-8`。
  - キーの接頭辞の掃除が自分のキーだけを消す。`FLUSHALL` は `NOPERM`。
  - node:test と vitest の両方で、道具が DB とキーを作って消す。env が無いと失敗する (node:test は skip を 0 件、vitest はファイルが失敗)。
  - 再起動すると前の DB もひな形も無く、ロールは使える。
