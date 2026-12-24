# 管制の Postgres のバックアップ (`pg-backup`)

仕様 ID `SPEC-EX-PG-BACKUP`。実装は `src/pg-backup/`。catalog は `excubitor.catalog.yaml` の `pg-backup`。

- 対象: [管制の PC の Postgres (`pg-local`)](local-postgres.md) の DB `concordia` と `revisor`
- 関連: [native exe へ秘密を渡す起動ラッパー](secret-launcher.md)、[Vault](vault.md)、
  Concordia の `spec/data/log-retention.md`、Revisor の `spec/feature/state-retention.md`

## 決まり

- 毎晩 1 回、`pg_dump -Fc` で DB ごとに取る。サービスの保存期間の掃除 (01:00〜02:59) の後に取る。
- 保存期間の短い表は **行を入れない** (表の定義は入れる)。
- 置く前に暗号化する。鍵は Excubitor が乱数で作って Vault の secret に入れる (人が鍵を打つ手順は無い)。
- 世代は **経過時間で消す**。バックアップの成否に関係なく、取った時刻から数える (失敗が続いても古い世代が残り続けない)。
- 世代の日数は、バックアップに中身が入るデータの **いちばん短い保存期間以下** でなければならない。超える設定では job が起動しない。
- 保存期間は、バックアップの世代の日数だけ延びる (サービスの保存期間の文書に書く)。
- 戻すときは、サービスへ公開する前に、戻した DB に保存期間の掃除と再消去を走らせる。手順が済むまで公開できない。
- 戻し方の練習 (別の DB へ戻して件数を比べる) の道具を持つ。
- KVS (`garnet-app`) はバックアップしない (メモリだけで、作り直せるものだけを置く)。

## 何を入れ、何を除くか

値は `src/pg-backup/policy.ts` の 1 か所に置く。サービスの保存期間の文書から写した値なので、サービス側が期間や表を変えたら、
同じ変更でこの表も直す。

| DB | 行を入れない表 | 理由 |
|---|---|---|
| `concordia` | `transcript_logs`・`session_messages`・`rules_log`・`session_stats` | 7 日で zip へ退避して消す |
| `concordia` | `conversation_inputs` | 届け終えた入力の本文は 3 日で消す |
| `revisor` | (なし) | — |

- 除くのは `--exclude-table-data-and-children=*.<表>` (どのスキーマでも、パーティションや継承の子も含めて行を除く)。
- 再実行用の消去キュー (Concordia の C-8) を足したら、その表もここで除く (戻した後にその表で削除をやり直すので、
  バックアップに入っていると古い行で上書きされる)。

バックアップに中身が入るデータの保存期間 (起動時の検査に使う):

| DB | データ | 期間 | 短くする env (サービス側) |
|---|---|---|---|
| `concordia` | 発言などの本文 | 30 日 | `CONCORDIA_HUMAN_MESSAGE_BODY_RETENTION_DAYS` |
| `concordia` | `session_events` | 30 日 | `CONCORDIA_PURGE_AFTER_DAYS` |
| `concordia` | `cost_one_shot_calls.prompt` | 30 日 | `CONCORDIA_ONE_SHOT_PROMPT_RETENTION_DAYS` |
| `concordia` | `cost_one_shot_calls` の行 | 180 日 | `CONCORDIA_ONE_SHOT_AUDIT_RETENTION_DAYS` |
| `concordia` | メタデータの platform ID・`privacy_erasure_log` | 180 日 | `CONCORDIA_PERSONAL_METADATA_RETENTION_DAYS` |
| `revisor` | 終わった審査の job・push handoff の中身 | 30 日 | — |
| `revisor` | 大きな塊 | 90 日 | — |
| `revisor` | PR の識別子と本文 | 180 日 | — |
| `revisor` | PR の記録・push handoff の印 | 1 年 | — |

## 世代の日数の検査

- 世代の日数は catalog の `pg-backup` の env `PG_BACKUP_RETENTION_DAYS` (既定 3 日、正の整数)。
- 検査: 世代の日数 ≦ 上の表のいちばん短い期間 (今は 30 日)。満たさなければ `pg-backup` は起動しない (非 0 で終わり、
  `max_restart` で止まる)。本体の `status` も同じ検査の結果を返す。
- サービス側で期間を env で短くしたら、**同じ env を catalog の `pg-backup` の `env` にも書く**。検査はその値を使う。
- 契約 C-69: 検査が ok になるのは、世代の日数がいちばん短い期間以下のときだけ。

## 取り方 (job)

catalog の `pg-backup` は `node dist/pg-backup/run.js` を起動する。catalog には時刻で起動する仕組みが無いので、常駐して 5 分ごとに確かめる。

1. 起動時: 世代の日数の検査、予定の時刻 (`PG_BACKUP_AT`、既定 `03:30`。01:00〜02:59 は拒む)、Vault から渡る鍵と
   backup_reader の URL の形を確かめる。どれかが駄目なら起動しない。メッセージに値を出さない。
2. 毎回: 経過時間を過ぎた世代を消す。
3. 予定の時刻を過ぎていて、その時刻より後に始めた回が無ければ取る (止まっていて逃した夜も、次の確認で取る。ただし 01:00〜02:59 は取らない)。
   失敗した回もその夜の回に数える (5 分ごとに繰り返さない)。
4. 取った後にもう一度、古い世代を消す。

1 回の流れ (DB ごと):

1. backup_reader で接続し、`REPEATABLE READ READ ONLY` のトランザクションで `pg_export_snapshot()` を取る。
2. 同じ snapshot の中で、ユーザーの表すべての行数を数える (除く表とその子は数えない)。
3. `pg_dump --format=custom --snapshot=<id>` を同じ snapshot で走らせ、標準出力を暗号化してファイルへ書く。
   平文の dump はディスクに書かない。
4. DB をすべて取れたら `manifest.json` (表名と行数・暗号化したファイルの大きさと SHA-256・鍵の id。値は持たない) を最後に書く。

- 接続は 127.0.0.1 と `backup_reader` だけを受け付ける (`pg_read_all_data` だけのロール。書けない)。
  別のロールや別のホストの URL が紐付いていても使わない。
- パスワードは起動ラッパーの pgpass の一時ファイルで pg_dump に渡し、pg_dump が終わったら消す。引数・env には出さない。
- pg_dump の失敗は SQLSTATE か接続の失敗の種類だけを報告する (文やパラメータは出さない)。
- 表のロックは最大 10 分待つ (`--lock-wait-timeout`)。
- 同時に 1 つだけ取る (置き場の lock。持ち主のプロセスが居ないか 12 時間を過ぎた lock は取り直す)。
- 契約 C-68: pg_dump の引数は custom 形式・backup_reader・127.0.0.1・catalog のポート・snapshot で、除く表の行を入れず、パスワードや URL を含まない。

## 置き場

- `%LOCALAPPDATA%\LUDIARS\pg-backup\` (env `EXCUBITOR_PG_BACKUP_ROOT` で変えられる)。起動ユーザーだけが読み書きできる ACL にする
  (起動ラッパーの一時フォルダと同じ作り)。
- `generations\<UTC の時刻 YYYYMMDDTHHMMSSZ>\` に `<db>.dump.enc` と `manifest.json`。失敗した回は `failed.json`
  (理由の 1 行だけ) だけを残す。
- `restores\<id>.json` は戻す手順の記録、`last-drill.json` は最後の練習の結果 (どちらも DB 名・表名・行数・時刻だけ)。
- 外部へは出さない。
- Excubitor と同じ OS ユーザーで動くので、そのユーザーで動く AI セッションからファイルは読める。中身は暗号化してあり、
  鍵は Vault にあるので、ファイルだけでは読めない。

## 暗号化

`src/pg-backup/crypto.ts`。AES-256-GCM を 1 MiB ごとの塊に分けて、塊ごとに認証する (戻すときに、認証を通った塊だけを pg_restore へ流すため)。

- 先頭 32 バイト: `LDPGBK01`・鍵の id (8 バイト)・nonce の前半 (7 バイト、乱数)・塊の大きさ。
- 塊: 長さ・暗号文・GCM のタグ。nonce は「前半 + 塊の番号 + 最後の塊か」。先頭は全部の塊の追加認証データ。
- 書き換え・塊の抜け・並べ替え・途中で切れたファイル・最後の塊の後のデータは、どれも認証の失敗として断る。
- 鍵: Vault の secret `PG_BACKUP_ENCRYPTION_KEY` (32 バイト、base64url)。鍵の id は鍵の SHA-256 から作る公開の値で、
  戻すときにどの鍵かを選ぶのに使う。

### 鍵の作り方と回し方

- `npm run pg-backup -- key`: 鍵が無ければ作って Vault に入れ、`pg-backup` に `PG_BACKUP_ENCRYPTION_KEY` と
  `PG_LOCAL_BACKUP_READER_URL` を紐付ける。応答の `restart` に `pg-backup` が出たら再起動する。
- `npm run pg-backup -- key --rotate`: 今の鍵を `PG_BACKUP_ENCRYPTION_KEY_PREVIOUS` に移して新しい鍵を作る。
  前の鍵は、それで書いた世代が経過時間で消えたとき (本体の 1 時間ごとの掃除) に Vault から消す。
  前の鍵が残っている間の 2 回目の回しは断る (前の鍵で書いた世代が読めなくなるため)。
- `npm run local-postgres -- roles` も backup_reader の URL を `pg-backup` に紐付ける (`roles` の `restart` に `pg-backup` が出る)。

## 消し方 (経過時間)

- 世代のフォルダの名前の時刻から数えて `PG_BACKUP_RETENTION_DAYS` 日を過ぎたら、成否に関係なく消す。いちばん新しい世代も特別扱いしない。
- 消すのは job (5 分ごと) と Excubitor の本体 (1 時間ごと) の両方。job が止まっていても世代は消える。
  本体は catalog の `pg-backup` の env から日数を読む。
- 戻した DB の写しも同じ期間で消す (本体の掃除): `<db>_restore_<時刻>` (公開しなかったもの)・`<db>_replaced_<時刻>`
  (公開で入れ替わった前の DB)。練習の `<db>_drill_<時刻>` は練習の終わりに消し、異常終了で残ったものは 1 日で消す。
- 消したファイルはディスク上で上書きされるまで残りうる。ディスクの暗号化を前提にする ([local-postgres](local-postgres.md) と同じ)。

## 戻す練習 (drill)

`npm run pg-backup -- drill [--generation <時刻>] [--database <db>]` (既定は最新の完全な世代の全 DB)。

1. 空の DB `<db>_drill_<時刻>` をアプリのロールの持ち物として作る (PUBLIC は接続できない)。
2. ファイルを復号しながら `pg_restore` の標準入力へ流す (superuser、`--no-owner --role=<アプリのロール> --exit-on-error --single-transaction`)。
3. すべての表の行数を数え、`manifest.json` と比べる。除いた表は 0 行でなければならない。表の過不足も不一致にする。
4. 練習の DB を消す。結果 (DB ごとの一致・不一致の表名と行数) を `last-drill.json` に書き、応答で返す。

月に 1 回と、版を上げたときに走らせる。

## 戻す手順 (運用者)

戻した DB には、バックアップの後に期限で消した本文や、人ごとの削除で消した人のデータが戻ってくる。だから公開の前に掃除と再消去を走らせる。

1. `npm run pg-backup -- restore --database <db> [--generation <時刻>]` — 新しい DB `<db>_restore_<時刻>` に戻し、行数を比べる。
   応答と `restores\<id>.json` に、公開の前に済ませる手順の一覧が出る。この DB はまだサービスから使われない。
2. 一覧の手順を、戻した DB に対して順に走らせ、1 つ済むごとに `npm run pg-backup -- step <id> <手順>` で記録する。
   - `concordia`: `retention-sweep` (T8 の掃除を 1 回)、`re-erasure` (再実行用の消去キューの全行で、人ごとの削除と発言の削除をやり直す)
   - `revisor`: `retention-sweep` (状態 DB の保存期間を 1 回当てる)
   - 戻した DB に向けて掃除を走らせる道具は各サービスが持つ (Concordia は C-8、Revisor は Postgres 版の道具)。
3. サービスを Excubitor から止める。
4. `npm run pg-backup -- publish <id>` — 手順がすべて済み、行数が一致し、どちらの DB にも接続が無いときだけ、
   使っている DB を `<db>_replaced_<時刻>` に、戻した DB を `<db>` に名前を変える (1 つのトランザクション)。
   接続の権利 (PUBLIC を外し、アプリのロールと backup_reader に CONNECT) を付け直す。
   入れ替えの後で途切れたら、もう一度 `publish` する。残り (権利と記録) だけを済ませる。それまで `discard` は断る。
5. 応答の `restart` に出たサービスを起動する。
6. 確かめたら `npm run pg-backup -- discard <id>` で入れ替わった前の DB を消す (消さなくても世代の日数で消える)。

- 公開しないで止めるときは `discard <id>` で戻した DB を消す。
- 契約 C-70: 公開できるのは、公開前で、行数が一致し、手順がすべて済んだときだけ。
- 手順は順に記録する (前の手順が済んでいないと次を記録できない)。
- ロールはバックアップに入れない (`pg_dumpall --globals` は使わない)。別のクラスタに戻すときは、先に
  `npm run local-postgres -- initialize` と `roles` でロールと DB を作り直してから戻す。

## Vault

| 変数 | 種類 | 作る人 | 紐付け |
|---|---|---|---|
| `PG_BACKUP_ENCRYPTION_KEY` | secret | `npm run pg-backup -- key` | `pg-backup` |
| `PG_BACKUP_ENCRYPTION_KEY_PREVIOUS` | secret | 回したとき。不要になったら本体が消す | — (本体だけが読む) |
| `PG_LOCAL_BACKUP_READER_URL` | secret | `npm run local-postgres -- roles` | `pg-backup` |
| `PG_LOCAL_POSTGRES_PASSWORD` | secret | `npm run local-postgres -- initialize` | — (戻すときに本体だけが読む) |

API と CLI は変数名と有無と鍵の id だけを返し、値を返さない。

## 導入の手順 (運用者)

鍵やパスワードを入力する手順は無い。

1. [local-postgres](local-postgres.md) の導入を済ませる (`roles` まで)。
2. `npm run pg-backup -- key`
3. Excubitor で `pg-backup` を起動する (常用するなら catalog の `autostart` を `true` にする)。
4. 最初の世代ができたら `npm run pg-backup -- drill` で戻せることを確かめる。

## API

ループバックの本体だけに載せる (拠点間のリスナーには載せない)。同時に 1 つの操作だけを受ける (実行中は 409)。

- `GET /api/v1/pg-backup` — 世代の日数の検査、Vault の変数名と有無、鍵の id、世代の一覧、戻す手順の記録、最後の練習
- `POST /api/v1/pg-backup/key` — `{ "rotate"?: boolean }`
- `POST /api/v1/pg-backup/prune`
- `POST /api/v1/pg-backup/drill` — `{ "generation"?, "database"? }`
- `POST /api/v1/pg-backup/restore` — `{ "database", "generation"? }`
- `POST /api/v1/pg-backup/restore/<id>/step` — `{ "step" }`
- `POST /api/v1/pg-backup/restore/<id>/publish`
- `POST /api/v1/pg-backup/restore/<id>/discard`

## 起動ラッパーへの足し

pg_dump の出力 (データ) と pg_restore の入力を流すため、[起動ラッパー](secret-launcher.md) の `once` に 2 つの口を足した。

- `rawStdout`: 標準出力を、伏せ字にせずバイトのまま渡す (データを書くプログラム用)。標準エラーは今までどおり伏せる。受け手が失敗したらプログラムを止める。
- `stdin`: 標準入力へ流す。流し元が失敗したらプログラムを止める (復号の認証が失敗したら pg_restore を止め、何もコミットしない)。

## テスト

- `npm test` (`src/pg-backup/pg-backup.test.ts`): 暗号化 (往復・書き換え・抜け・並べ替え・切れ・後ろのデータ・鍵の選択)、
  除く表と世代の日数の検査 (サービスの env での上書きを含む)、設定と URL の検査 (値を出さない)、pg_dump / pg_restore の引数、
  予定の時刻、経過時間での削除、取り方 (偽の snapshot と pg_dump)・失敗時の `failed.json`・lock、job、
  鍵の作成と回し・前の鍵の削除、練習・戻す手順・公開の条件・接続中の拒否・捨て方、古い写しの DB の削除、API。
  外部のプロセスと DB は偽の実装を注入する。
- 起動ラッパーの `stdin` / `rawStdout` は `src/secret-launcher/launch.test.ts`。
- `PG_TEST_BIN_DIR` に展開済みの `pgsql/bin` を指すと (`src/pg-backup/pg-backup.integration.test.ts`)、一時フォルダの使い捨てのクラスタで、
  backup_reader で取り、除く表 (パーティションの子を含む) の行が入らず、ファイルに平文が無く、練習で件数が一致し、
  戻して手順を記録し、公開でサービスの DB が入れ替わり、前の DB を消せることを確かめる。
