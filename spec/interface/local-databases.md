---
title: この PC のデータベース の API
type: interface
service: excubitor
domain: local-postgres
status: draft
---

# この PC のデータベース の API

Excubitor がこの PC で動かす Postgres と KVS の用意、およびバックアップの口。意味と手順は
[管制の PC の Postgres](../feature/local-postgres.md)、[アプリ用 KVS](../feature/garnet-app.md)、
[テスト用の Postgres と KVS](../feature/test-clusters.md)、[Postgres のバックアップ](../feature/pg-backup.md) に置く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f に、枝 `native/api-1`〜`native/api-12` の直しを足したもの (2026-12-25、コードを読んだだけで、動かしていない)

## この文書で共通のこと

- 使う相手は、書いていなければ `cli` (`ex-native` と `npm run` の運用コマンド) だけ。画面とほかのサービスからの呼び出しは見つからない。
- **パスワード、鍵、接続の URL は、作って Vault に入れるだけで、応答、`trace`、ログに出さない。** 出してよいのは、Vault の変数の名前、
  有無、鍵の ID、DB と表の名前、行数だけとする。
- データベースのプログラムと server の失敗は、SQLSTATE か、決まった短い文だけを伝える。
- 要求の本文が JSON として読めないときは `{}` として扱う。書いていない key は拒否する。
- `entries` は `{name:文字列, set:真偽}[]`。Vault の変数の名前と、値があるか。
- `restart` は、新しい値を使うために起動し直すサービスのコード。並んだ順に起動し直す。この文書の API は、サービスを起動も停止もしない。

### 同時に動かすもの

四つの組 (`local-postgres`、`garnet-app`、`test-clusters`、`pg-backup`) ごとに、変える操作は一度に一つだけ動く。
単発とチェーンは同じ組の中で同じ順番待ちに入る。待たずに断る。状態を読む口は止めない。

### 単発のエラー

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_body` | 不可 | 本文が合わない。詳しい説明は返さない | 要求を直す |
| 409 | `busy` | 可 | 同じ組の操作が動いている | 終わりを待つ |
| 500 | `failed` | 条件による | 前提が足りないか、途中で失敗した。`message` に理由 | `message` に従う。それから送り直す |

### チェーンの共通の項目

| 項目 | 内容 |
|---|---|
| 版 | 共通 |
| 認証と認可 | 共通 |
| `waitMs` | 1000 |
| `timeoutMs` | 21600000 (6 時間)。`ex-native` の全体の待ちに合わせた。短くするのは、単位ごとの上限をコードに足してからとする |
| `retainMs` | 3600000 |
| `durable` | `true` |
| `cancel` | `none`。動いている Postgres のプログラムを止める口が、今は無い |
| 同時に進める数 | 組ごとに 1。超えたら `CHAIN_BUSY` |

| `code` | `retryable` | 条件 | 復旧 |
|---|---|---|---|
| `invalid_body` | 0 | 要求の表に合わない | 要求を直す |
| `CHAIN_BUSY` | 1 | 同じ組の操作 (単発を含む) が動いている | 終わりを待つ |

- 根の失敗は、書いていなければ `child-failed`。どこで失敗したかは `trace` で分かる。`data` は `succeeded` のときだけ入れる。
- 単位の表の時間は、どれも計っていない。
- `pg-unavailable` (Postgres に 10 秒でつながらない、または認証で断られた。再試行可) は、Postgres に触れるどの単位も返す。表では省く。
- 受付、読み直し、期限は [ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md) に従う。
- 今の口は、どれも終わるまで答えない。成功は 200 で `data` と同じ形、失敗は「単発のエラー」と同じ形になる。
  今の相手は `ex-native` (待ちは 6 時間) と `npm run` のコマンド (Node の fetch の既定の待ち)。両方を新しい形に替えるまで今の口を残し、替えたら消す。
  変わるのは、1 秒で必ず答えること、進み具合が見えること、切断しても `ReadChain` で結果を読めることとする。

## local-postgres.read

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、Postgres の導入の進み具合を確かめる |
| 口 | `GET /api/v1/local-postgres` |
| 副作用 | なし |

要求: 無し。
成功の `data`: `installed:真偽`、`cluster:真偽か null` (権限が無くて見えないときは null)、`port:整数か null` (カタログに無ければ null)、`entries`。
固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| データのフォルダの権限をサービスだけにした後 | 200。`cluster` は null |

## local-postgres.initialize

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、空のデータベースを一度だけ作り、設定を書く |
| 口 | `POST /api/v1/local-postgres/initialize`。チェーン (運び方は未確定) |
| 副作用 | あり。Vault に superuser のパスワードを入れ、クラスタを作り、設定ファイルを書き直す |

要求の項目は無い。

```text
postgres-initialize
├─ cluster-create                      無ければ作る
└─ config-write    after cluster-create   設定を書き、ロールの一覧を記録する
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `cluster-create` | - | 必須 | `created:真偽` | `not-installed`、`port-missing`、`folder-not-empty`、`password-missing` (クラスタはあるのにパスワードが無い)。どれも再試行不可、`effect` は `none`。`initdb-failed` (再試行可。パスワードは Vault に残り、次に使う。`effect` は `partial`) | 自分と `initdb` | 未測定、上限無し |
| `config-write` | `cluster-create` | 必須 | なし (書いたことだけで足りる) | `folder-protected` (データのフォルダの権限が無い。再試行不可。クラスタは残る。`effect` は `partial`) | 自分 | 未測定、上限無し |

深さは 2、単位は 3。並列の兄弟は無い。途中の結果は進み具合の表示にだけ使う。
成功の `data`: `status:"initialized"か"configured"`。すでにクラスタがあれば `configured`。

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| クラスタ無し | 導入済みで、フォルダが空 | パスワードを保存してから作る | クラスタ有り | `initialized` | 可。次は `configured` |
| クラスタ有り | パスワードが Vault にある | 設定だけ書き直す | 変更なし | `configured` | 可 |

| 入力・状況 | 期待結果 |
|---|---|
| クラスタがあり、1 秒以内に終わる | `succeeded` の応答一つ。push は無い |
| 作るのに 1 秒より長くかかる | 1 秒で `pending`、その後の push で `initialized` |
| `initdb` が失敗する | `cluster-create` は `failed`、`config-write` は `skipped`。再実行は同じパスワードで続ける |

## local-postgres.roles.update

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、ロール、データベース、パスワード、接続の URL を揃える |
| 口 | `POST /api/v1/local-postgres/roles`。チェーン (運び方は未確定) |
| 副作用 | あり。Postgres のロールと権利、Vault の値と紐付けを変える |

要求: `rotate:文字列[]` 任意。パスワードを作り直すロール。`postgres`、`concordia_app`、`revisor_app`、`backup_reader`、`db_maintainer`。
省くと、パスワードの無いロールの分だけ作る。

```text
postgres-roles
├─ structure-apply                           ロール、DB、権利を揃える
├─ password-apply    after structure-apply   パスワードを変える
└─ url-write         after password-apply    URL を書き、サービスに紐付ける
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `structure-apply` | - | 必須 | なし (書いたことだけで足りる) | `not-initialized` (superuser のパスワードが無い。再試行不可。`effect` は `none`)、`sql-failed` (再試行可。途中まで効く。`effect` は `partial`) | `psql` | 未測定。接続は 10 秒、SQL は上限無し |
| `password-apply` | `structure-apply` | 必須 | `passwords_set:文字列[]` (ロールの名前) | `sql-failed` (再試行可。一つのトランザクションなので変わらない。`effect` は `none`)、`outcome-unknown` (server の返事を確かめられない。再試行可。`effect` は `unknown`) | `psql` と自分 | 同上 |
| `url-write` | `password-apply` | 必須 | `restart:文字列[]` | `vault-write-failed` (再試行可。パスワードは変わっている。`effect` は `partial`) | 自分 | 未測定 |

深さは 2、単位は 4。並列の兄弟は無い。
成功の `data`: `passwords_set:文字列[]`、`restart:文字列[]`。

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| パスワード P1 | 作り直す | 新しい値を `<変数>_PENDING` に置いてから、server に渡す | `_PENDING` あり | - | - |
| `_PENDING` あり | server が受け取る | `_PENDING` を本来の変数に移す | パスワード P2 | 成功 | 可 |
| `_PENDING` あり | server が拒む | `_PENDING` を元に戻すか消す | パスワード P1 | 失敗 | 可 |
| `_PENDING` あり | 途中で Excubitor が止まる | 無し | 変更なし | `interrupted` | 同じ要求をもう一度出すと、`_PENDING` の値で続ける |

| 入力・状況 | 期待結果 |
|---|---|
| すべて揃っていて、1 秒以内に終わる | `succeeded` の応答一つ。`passwords_set` は空 |
| 1 秒より長くかかる | 1 秒で `pending`、その後の push で `succeeded` |
| Postgres が止まっている | `structure-apply` は `failed` (`pg-unavailable`)、残りは `skipped`。Vault は変わらない |
| `url-write` で失敗 | `password-apply` の `passwords_set` は残る。もう一度出せば URL が揃う |

## garnet-app.read

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、アプリ用 KVS の導入の進み具合を確かめる |
| 口 | `GET /api/v1/garnet-app` |
| 副作用 | なし |

要求: 無し。成功の `data`: `installed:真偽`、`port:整数か null`、`entries`。固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 導入前 | 200。`installed` は false、`entries` の `set` はすべて false |

## garnet-app.users.update

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、KVS の利用者のパスワード、ハッシュ、URL を揃える |
| 口 | `POST /api/v1/garnet-app/users` |
| 副作用 | あり。Vault の値と紐付けを変える。動いている KVS には触れない |

要求: `rotate:("concordia"か"revisor")[]` 任意。省くと、足りない分だけ作る。
成功の `data`: `passwords_set:文字列[]`、`restart:文字列[]`。`garnet-app` があれば先頭に来る。
エラーは「単発のエラー」と同じ。カタログに port が無ければ `failed`。Vault の書き込みだけなので、単発とする。

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| 任意 | port がある | 足りない値を作り、変わったものだけ書く | 揃っている | 200 | 可。途中で止まっても、次で揃う |

| 入力・状況 | 期待結果 |
|---|---|
| 揃っているときに `{}` | 200。二つとも空 |
| `{"rotate":["revisor"]}` | 200。`restart` は `garnet-app`、`revisor` の順。起動し直すまで、`revisor` の新しい URL は通らない |

## test-clusters.read

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、テスト用のデータベースの port と資格の有無を確かめる |
| 口 | `GET /api/v1/test-clusters` |
| 副作用 | なし |

要求: 無し。成功の `data`: `ports:{"pg-test":整数か null, "garnet-test":整数か null}`、`entries`。
固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| カタログに `garnet-test` が無い | 200。その port は null |

## test-clusters.credentials.update

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、テスト用のデータベースの資格と URL を揃える |
| 口 | `POST /api/v1/test-clusters/credentials` |
| 副作用 | あり。Vault の値と紐付けを変える。動いているデータベースには触れない |

要求: `rotate:("pg-test"か"garnet-test")[]` 任意。省くと、足りない分だけ作る。
成功の `data`: `passwords_set:文字列[]` (`pg-test`、`garnet-test`)、`restart:文字列[]`。データベースが先、URL を使うサービスが後。
エラーは「単発のエラー」と同じ。どちらかの port がカタログに無ければ `failed` で、何も書かない。Vault の書き込みだけなので、単発とする。
途中で止まっても、次の実行で揃う。

| 入力・状況 | 期待結果 |
|---|---|
| 揃っているときに `{}` | 200。二つとも空 |
| `{"rotate":["pg-test"]}` | 200。`restart` は `pg-test`、`revisor` の順 |

## pg-backup.read

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、世代、戻す手順の記録、最後の練習を確かめる |
| 口 | `GET /api/v1/pg-backup` |
| 副作用 | なし |

要求: 無し。成功の `data`:

| 項目 | 型 | 内容 |
|---|---|---|
| `retention` | object | `{ok, generationDays:整数, shortest:{database, what, days}, violations:[{database, what, days}]}`。設定を読めなければ `{ok:false, error:文字列}` |
| `entries` | 配列 | 上のとおり |
| `keyId` | 文字列か null | 今の鍵の ID。鍵が無いか、形が違えば null |
| `generations` | 配列 | 新しい順。`{stamp, createdAt, state:"complete"か"failed"か"incomplete", keyId, databases:[{name, bytes}], error?}` |
| `restores` | 配列 | [戻した DB の記録](#戻した-db-の記録) |
| `lastDrill` | object か null | [pg-backup.drill](#pg-backupdrill) の `data` |

固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| Postgres が止まっている | 200。ファイルと Vault だけを見る |

## pg-backup.key.update

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、バックアップの鍵を作るか、作り直す |
| 口 | `POST /api/v1/pg-backup/key` |
| 副作用 | あり。Vault の鍵と紐付けを変える |

要求: `rotate:真偽` 任意、既定 false。
成功の `data`: `key_id:文字列`、`generated:真偽`、`reader_url:真偽` (読み取り用の URL があるか)、`restart:文字列[]`。
エラーは「単発のエラー」と同じ。Vault の書き込みだけなので、単発とする。

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| 鍵無し | - | 作る | 今の鍵だけ | `generated:true` | 可。次は何も作らない |
| 今の鍵だけ | `rotate` | 今の鍵を前の鍵に移し、新しく作る | 今の鍵と前の鍵 | `generated:true` | **送り直さない。** 応答を失ったら `pg-backup.read` の `keyId` で確かめる |
| 今の鍵と前の鍵 | `rotate` | 無し | 変更なし | 500 `failed` | 前の鍵を使う世代が消えるのを待つ |

| 入力・状況 | 期待結果 |
|---|---|
| 鍵があるときに `{}` | 200。`generated` は false |

## pg-backup.prune

| 項目 | 内容 |
|---|---|
| 目的 | 期限を過ぎた世代と、戻した DB の写しを消す |
| 口 | `POST /api/v1/pg-backup/prune`。チェーン (運び方は未確定) |
| 副作用 | あり。世代のファイル、DB、前の鍵を消す。元に戻せない |

要求の項目は無い。同じ処理を、Excubitor が 1 時間ごとにも行う。

```text
backup-prune
├─ generation-prune                         期限を過ぎた世代を消す
├─ database-prune                           戻した DB の写しを消す
└─ previous-key-drop  after generation-prune   使わなくなった前の鍵を消す
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `generation-prune` | - | 必須 | `removed:文字列[], failed:文字列[]` | `retention-invalid` (日数の設定が不正。再試行不可。`effect` は `none`) | 自分 | 未測定。消せない世代ごとに 0.3 秒待つ |
| `database-prune` | - | 任意 | `dropped:文字列[]` | `sql-failed` (再試行可。消した分は残る。`effect` は `partial`) | Postgres | 未測定。接続は 10 秒、SQL は上限無し |
| `previous-key-drop` | `generation-prune` | 必須 | `removed:真偽` | `vault-write-failed` (再試行可。`effect` は `none`) | 自分 | 未測定 |

- 深さは 2、単位は 4。`generation-prune` と `database-prune` は並列に進めてよい。失敗しても、もう一方は止めない。
- 成功の `data`: `removed:文字列[]`、`failed:文字列[]`、`droppedDatabases:文字列[]`、`previousKeyRemoved:真偽`。DB の側の片付けができなかったときだけ、`databaseError:文字列` が付く。

固有の状態は無い。何度出してもよい。

| 入力・状況 | 期待結果 |
|---|---|
| 期限を過ぎたものが無く、1 秒以内に終わる | `succeeded` の応答一つ。配列はすべて空 |
| DB の削除に 1 秒より長くかかる | 1 秒で `pending` (世代の結果は入っている)、その後の push で `succeeded` |
| Postgres が止まっている | `database-prune` は `failed` (`pg-unavailable`)、根は `succeeded`。世代は消えている |

変わること: 今の口は、DB の側の失敗を 200 の `databaseError` で伝える。新しい形では単位の失敗として見える。

## pg-backup.drill

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、バックアップから本当に戻せるかを、使い捨ての DB で確かめる |
| 口 | `POST /api/v1/pg-backup/drill`。チェーン (運び方は未確定) |
| 副作用 | あり。使い捨ての DB を作って消し、最後の練習の結果を書く。使っている DB には触れない |

要求: `generation:文字列` 任意 (`YYYYMMDDTHHMMSSZ`。省くと、最新の揃った世代)、`database:"concordia"か"revisor"` 任意 (省くと全部)。

```text
backup-drill
├─ generation-check                          世代を選び、目録を読む
├─ database-drills  after generation-check
│  └─ database-drill × DB の数 (上限 2)       DB ごとの練習
│     ├─ database-restore                    新しい DB に戻す
│     ├─ row-compare     after database-restore   行数を比べる
│     └─ database-drop   after row-compare   使い捨ての DB を消す
└─ result-write     after database-drills    結果を記録する
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `generation-check` | - | 必須 | `generation:文字列, databases:文字列[]` | `generation-not-found`、`key-missing` (どちらも再試行不可。`effect` は `none`) | 自分 | 未測定 |
| `database-drills` | `generation-check` | 必須 | なし (束ねるだけ) | `child-failed` | 自分 | 子の合計 |
| `database-drill`。`key` は DB の名前 | - | 必須 | なし (子の結果で足りる) | `child-failed` | 自分 | 子の合計 |
| `database-restore` | - | 必須 | `target:文字列` | `backup-unreadable` (壊れている、切れている、鍵が違う。再試行不可)、`restore-failed` (再試行可)。どちらも、作った DB を消してから終える。`effect` は `none`、消せなければ `partial` | `pg_restore` | 未測定、上限無し |
| `row-compare` | `database-restore` | 必須 | `matched:真偽, tables:整数, mismatches:{table, expected, restored}[]` | `sql-failed` (再試行可。作った DB を消してから終える) | Postgres | 未測定、上限無し |
| `database-drop` | `row-compare` | 任意 | なし (消したことだけで足りる) | `sql-failed` (残った DB は、1 日の後に `pg-backup.prune` が消す。`effect` は `none`) | Postgres | 未測定、上限無し |
| `result-write` | `database-drills` | 必須 | なし (根の `data` と同じ) | `record-write-failed` (再試行可。`effect` は `none`) | 自分 | 未測定 |

- 深さは 4、単位は 12 まで (根 1、段 3、DB ごとに 4)。DB は一つずつ進めてよい。一つが失敗しても、ほかの DB は最後まで進める。
- 行数が合わないのは、失敗ではなく結果である (`matched:false`)。
- 成功の `data`: `at:文字列 (UTC)`、`generation:文字列`、`databases:{name, matched, tables, mismatches}[]`、`ok:真偽` (すべて一致したか)。

固有の状態は無い。何度出してもよいが、毎回、全部を戻し直す。

| 入力・状況 | 期待結果 |
|---|---|
| 小さい DB で、1 秒以内に終わる | `succeeded` の応答一つ |
| 戻すのに 10 分かかる | 1 秒で `pending`。DB ごとの結果が push で届き、最後に `succeeded` |
| 行数が一つの表で違う | 根は `succeeded`、`ok` は false。`mismatches` に 1 件 |
| `concordia` のファイルが壊れている | その `database-restore` は `failed`、残りの子は `skipped`。`revisor` は最後まで進む。根は `failed`。`result-write` は `skipped` |

変わること: 今の口は、一つの DB が失敗したら、次の DB を試さずに終わる。

## 戻した DB の記録

`restore` が作り、`step`、`publish`、`discard` が変える。`pg-backup.read` の `restores` に出る。

| 項目 | 型 | 内容 |
|---|---|---|
| `id` | 文字列 | `<DB>_restore_<14 桁の時刻>`。戻した DB の名前と同じ |
| `database`、`generation`、`createdAt` | 文字列 | 元の DB、世代、作った時刻 (UTC) |
| `state` | 文字列 | `restored`、`published`、`discarded` |
| `steps` | 配列 | `{id, description, doneAt:文字列か null}`。`concordia` は `retention-sweep`、`re-erasure` の順、`revisor` は `retention-sweep` だけ |
| `countsMatched` | 真偽 | 行数が一致したか |
| `swapStartedAt`、`publishedAt`、`replaced`、`discardedAt`、`replacedDroppedAt` | 文字列 | 済んだ後に足す。`replaced` は、入れ替わった前の DB の名前 (無ければ null) |

**戻す仕事は、一つのチェーンにしない。** 間に、人が戻した DB に掃除を当てる作業と、サービスを止める作業が入る。
チェーンは `restore`、`publish`、`discard` のそれぞれで終わり、次の段は、人の要求が新しく始める。段をつなぐのは `id` と、この記録だけとする。

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| Ø | `restore` | 新しい DB に戻し、記録を作る | `restored` | 記録 | 出すたびに新しい DB ができる。応答を失ったら `pg-backup.read` で確かめる |
| `restored` | `step`。前の手順が済んでいる | 済んだ時刻を書く | `restored` | 記録 | 可。二度目は時刻を変えない |
| `restored` | `publish`。手順がすべて済み、行数が一致し、どちらの DB にも接続が無い | 名前を入れ替え、接続の権利を付け直す | `published` | 入れ替わった前の DB の名前 | 下の「公開の途中」 |
| `restored` | `discard` | 戻した DB を消す | `discarded` | 消した DB の名前 | 可。二度目の `dropped` は null |
| `published`。前の DB が残っている | `discard` | 前の DB を消し、`replacedDroppedAt` を書く | `published` | 消した DB の名前 | 可。二度目の `dropped` は null |
| `published`、`discarded` | `step`、`publish` | 無し | 変更なし | 失敗 | 新しく `restore` する |
| `restored`、`published` | 世代の日数を過ぎる | `pg-backup.prune` が、残った写しを消す | `restored` は `discarded` | - | - |

- 公開の途中: 名前の入れ替えは一つのトランザクションで、全部効くか、何も効かないかになる。入れ替えの前に、記録へ `swapStartedAt` と
  `replaced` を書く。その後で失敗したら、同じ `id` でもう一度 `publish` する。入れ替えが済んでいれば、残り (権利と記録) だけを終える。
  それまで `discard` は断る。

## pg-backup.restore

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、一つの DB を、まだ誰も使わない新しい DB に戻す |
| 口 | `POST /api/v1/pg-backup/restore`。チェーン (運び方は未確定) |
| 副作用 | あり。新しい DB と記録を作る。使っている DB には触れない |

要求: `database:"concordia"か"revisor"` 必須、`generation:文字列` 任意 (`pg-backup.drill` と同じ)。

```text
backup-restore
├─ generation-check                          世代を選び、目録を読む
├─ database-restore  after generation-check  新しい DB に戻す
├─ row-compare       after database-restore  行数を比べる
└─ record-write      after row-compare       記録を作る
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `generation-check`、`database-restore`、`row-compare` | 図のとおり | 必須 | [pg-backup.drill](#pg-backupdrill) と同じ | 同じ | 同じ | 同じ |
| `record-write` | `row-compare` | 必須 | `id:文字列` | `record-write-failed` (DB だけが残る。期限で `pg-backup.prune` が消す。再試行可。`effect` は `partial`) | 自分 | 未測定 |

- 深さは 2、単位は 5。並列の兄弟は無い。
- 行数が合わなくても成功する。`countsMatched` が false の DB は、公開できない。
- `succeeded` は「戻した DB ができた」ことだけを示す。公開してよいことは示さない。
- 成功の `data`: 記録に、`comparison:{matched, tables, mismatches}` を足したもの。

| 入力・状況 | 期待結果 |
|---|---|
| 小さい DB で、1 秒以内に終わる | `succeeded` の応答一つ。`state` は `restored` |
| 戻すのに 10 分かかる | 1 秒で `pending`。単位ごとの push の後に `succeeded` |
| ファイルが途中で切れている | `database-restore` は `failed` (`backup-unreadable`)。DB も記録も残らない |
| 接続が切れた | 仕事は続く。`ReadChain` で結果を読む。新しい `restore` は出さない |

## pg-backup.restore.step

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、戻した DB に手順を当て終えたことを記録する |
| 口 | `POST /api/v1/pg-backup/restore/:id/step` |
| 副作用 | あり。記録だけを変える。手順そのものは行わず、行われたかも確かめない |

要求: `id` は `<英小文字と _>_restore_<数字 14 桁>`。`step:文字列` 必須、`[a-z0-9-]` の 64 文字まで。
成功の `data`: 記録。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_id` | 不可 | `id` の形が違う | `pg-backup.read` で確かめる |
| 500 | `failed` | 不可 | 記録が無い、`restored` でない、前の手順が済んでいない、知らない手順 | `message` に従う |

| 入力・状況 | 期待結果 |
|---|---|
| `concordia` で、先に `re-erasure` を記録する | 500。`retention-sweep` が先だと伝える |

## pg-backup.restore.publish

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、戻した DB を、使う DB と入れ替える |
| 口 | `POST /api/v1/pg-backup/restore/:id/publish`。チェーン (運び方は未確定) |
| 副作用 | あり。使っている DB を入れ替える。前の DB は `<DB>_replaced_<時刻>` の名前で残る |

要求: `id` は `pg-backup.restore.step` と同じ。違えば `invalid_body`。本文の項目は無い。サービスは先に止めておく (この API は止めない)。

```text
restore-publish
├─ blocker-check                       公開してよいかを確かめる
├─ database-swap   after blocker-check   名前を入れ替える
├─ access-apply    after database-swap   接続の権利を付け直す
└─ record-write    after access-apply    記録を変える
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `blocker-check` | - | 必須 | なし (進めてよいことだけ) | `restore-not-found`、`not-publishable` (状態、行数、手順のどれか。再試行不可)、`database-in-use` (接続が残っている。再試行可)。`effect` は `none` | 自分と Postgres | 未測定、上限無し |
| `database-swap` | `blocker-check` | 必須 | `replaced:文字列か null` | `sql-failed` (再試行可。`effect` は `none`。確定の返事を失ったら `unknown`) | Postgres | 同上 |
| `access-apply` | `database-swap` | 必須 | なし (権利は決まっている) | `sql-failed` (入れ替えは済んでいる。`effect` は `partial`。再試行可。残りだけをする) | Postgres | 同上 |
| `record-write` | `access-apply` | 必須 | なし (根の `data` と同じ) | `record-write-failed` (入れ替えは済んでいる。`effect` は `partial`。再試行可。残りだけをする) | 自分 | 未測定 |

- 深さは 2、単位は 5。並列の兄弟は無い。`database-swap` の結果が見えたら、もう入れ替わっている。根の終わりを待ってからサービスを起動する。
- 成功の `data`: `database:文字列`、`replaced:文字列か null`、`restart:文字列[]`。

| 入力・状況 | 期待結果 |
|---|---|
| 条件が揃い、1 秒以内に終わる | `succeeded` の応答一つ。`restart` にサービスのコード |
| 1 秒より長くかかる | 1 秒で `pending`、その後の push で `succeeded` |
| サービスが動いている | `blocker-check` は `failed` (`database-in-use`)、残りは `skipped`。何も変わらない |
| 入れ替えの後、`access-apply` で失敗 | 根は `failed`。`database-swap` の `replaced` が残るので、前の DB の名前が分かる。新しい `chain` でもう一度出すと、残りだけをして `succeeded` |

## pg-backup.restore.discard

| 項目 | 内容 |
|---|---|
| 目的 | 運用者が、戻した DB か、公開で入れ替わった前の DB を消す |
| 口 | `POST /api/v1/pg-backup/restore/:id/discard`。チェーン (運び方は未確定) |
| 副作用 | あり。DB を消す。元に戻せない。接続が残っていても切って消す |

要求: `pg-backup.restore.publish` と同じ。どの DB を消すかは、記録の状態で決まる。

```text
restore-discard
├─ database-drop                       DB を消す
└─ record-write    after database-drop   記録を変える
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `database-drop` | - | 必須 | `dropped:文字列か null` | `restore-not-found` (再試行不可。`effect` は `none`)、`sql-failed` (再試行可。`effect` は `none`) | Postgres | 未測定。接続は 10 秒、SQL は上限無し |
| `record-write` | `database-drop` | 必須 | なし (根の `data` と同じ) | `record-write-failed` (DB は消えている。再試行可。`effect` は `partial`) | 自分 | 未測定 |

深さは 2、単位は 3。並列の兄弟は無い。
成功の `data`: `dropped:文字列か null`。消すものが無ければ null で成功する。

| 入力・状況 | 期待結果 |
|---|---|
| `restored` の記録で、1 秒以内に終わる | `succeeded` の応答一つ。戻した DB が消える |
| 1 秒より長くかかる | 1 秒で `pending`、その後の push で `succeeded` |
| `published` で、前の DB が残っている | 前の DB が消える。使っている DB には触れない |
| Postgres が止まっている | `database-drop` は `failed` (`pg-unavailable`)、`record-write` は `skipped`。記録は変わらない |
