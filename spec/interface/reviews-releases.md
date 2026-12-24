---
title: レビュー記録と配布物の API
type: interface
service: excubitor
domain: release
status: draft
---

# レビュー記録と配布物の API

各リポジトリに保存したレビューの記録を読む API と、配布物 (`releases/*.yaml` で宣言した、展開して起動するだけの一式) を確かめて組み立てる API を定める。
配布物の考え方は [release](../plan/release.md) に置く。
[共通の決まり](common.md) に従う。ここには、それと違う点だけを書く。

確かめた版: e31a69f に、枝 `native/api-1`〜`native/api-11` の直しを足したもの (2026-12-25、コードを読んだだけで、動かしていない)

## review.repo.list

| 項目 | 内容 |
|---|---|
| 目的 | 画面が、レビューの記録があるリポジトリの一覧と、最新の点数を表示する |
| 口 | `GET /api/v1/reviews` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `browser` (Reviews) |

要求: 無し。
成功の `data`: `items` の配列と、`root` (探した作業フォルダの絶対 path)。`items` は、`review` フォルダを持つリポジトリで、要素は次のとおり。

| 項目 | 型 | 内容 |
|---|---|---|
| `repo` | 文字列 | |
| `latest_date`、`weighted_score`、`fix_pr` | `latest.json` の値のまま。無ければ null | 画面は文字列と読む。型は確かめない |
| `critical_count`、`high_count` | `latest.json` の値のまま。無ければ 0 | 画面は数と読む |

固有のエラーは無い。`latest.json` が壊れていれば、無いのと同じに扱う。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| `latest.json` が無いリポジトリ | 一覧に出る。点数は null、数は 0 |

## review.repo.read

| 項目 | 内容 |
|---|---|
| 目的 | 一つのリポジトリの、レビューの日付と最新の中身を読む |
| 口 | `GET /api/v1/reviews/:repo` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `browser` (Reviews) |

要求: `repo` (path、必須)。英数字で始まる、英数字と `.`、`_`、`-` の 64 文字まで。`..` は含めない。
成功の `data`: `repo`、`dates` (`YYYY-MM-DD` の配列。新しい順)、`latest` (`latest.json` の中身か null)。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid repo` (空白を含む) | 0 | 名前の形が違う | 一覧の `repo` を使う |

読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 無いリポジトリ | **200。** `dates` は空、`latest` は null |

## review.file.read

| 項目 | 内容 |
|---|---|
| 目的 | 一つのレビューの本文を読む |
| 口 | `GET /api/v1/reviews/:repo/:date/:file` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | `browser` (Reviews) |

要求: `repo` は上と同じ。`date` は `YYYY-MM-DD` の形。`file` は `REVIEW.md`、`REVIEW_DESIGN.md`、`REVIEW_VULNERABILITY.md`、`REVIEW_IMPLEMENTATION.md`、`REVIEW_MISSING_FEATURES.md`、`REVIEW_QUALITY.md` のどれか。
成功の応答は JSON ではなく `text/markdown; charset=utf-8` の本文そのもの。64 MiB まで。UTF-8 として正しくない所は置き換える。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid path` (空白を含む) | 0 | どれかの形が違う | 一覧の値を使う |
| 404 | `not_found` | 0 | ファイルが無い | ほかの日付かファイルを選ぶ |

64 MiB を超えるファイルは共通の 500 になる。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| `file=latest.json` | 400。決まった 6 つのほかは読めない |

## release.list.read

| 項目 | 内容 |
|---|---|
| 目的 | 宣言してある配布物の一覧を読む |
| 口 | `GET /api/v1/releases` |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない |

要求: 無し。
成功の `data`: `releases` の配列。名前の順。正しい宣言の要素は `name`、`display_name`、`description` (文字列か null)、`primary`、`components` (`{code, role}[]`)、`error` (null)。
読めない宣言の要素は `name` (ファイルの名前) と `error` (理由の文) だけで、全体は 200 のまま。
`role` は `primary`、`lib`、`cli`、`optional`。固有のエラーは無い。読取だけで、状態は変わらない。

| 入力・状況 | 期待結果 |
|---|---|
| 三つのうち一つの YAML が壊れている | 200。三つとも並び、一つだけ `error` に文字列 |

`:name` に渡すのは**ファイルの名前** (拡張子を除く) である。正しい宣言の要素の `name` は YAML の中の名前なので、二つが違う宣言では、一覧の `name` で引けない。

## release.plan.read

| 項目 | 内容 |
|---|---|
| 目的 | 組み立てる前に、部品の場所と commit を確かめる |
| 口 | `GET /api/v1/releases/:name`。チェーン (運び方は未確定) |
| 版 | 1。項目の追加は互換 |
| 認証と認可 | 共通 |
| 副作用 | なし |
| 使う相手 | 見つからない |
| `waitMs` | 1000 |
| `timeoutMs` | 125000。宣言の読み取り 5 秒に、部品 32 件を 4 件ずつ並べた git の 15 秒 × 8 組を足した。32 件と 4 件は目標の値 |
| `retainMs` | 3600000 |
| `durable` | `false`。副作用が無い |
| `cancel` | `cooperative` |
| 同時に進める数 | サービス全体の上限に従う |

要求: `name` (path、必須)。

```text
release-plan
├─ manifest-check                         宣言を読み、部品の場所を決める
└─ component-git × 部品の数 (上限 32、並列)   after manifest-check
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 上限 |
|---|---|---|---|---|---|---|
| `manifest-check` | - | 必須 | `components:整数, errors:文字列[]` | `repo-missing` は失敗にせず `errors` に書く | 自分 | 5 秒 |
| `component-git`。`key` は部品の `code` | `manifest-check` | 任意 | `branch:文字列か無し, commit:文字列か無し, dirty:真偽` | `git-failed`、`git-timeout` (再試行可) | 自分 (git 3 回) | 15 秒 |

- 深さは 2、単位の数は最大 34。部品が 32 件を超える宣言は、受け付けずに `CHAIN_LIMIT_EXCEEDED` とする。
- 一つの部品の git が失敗しても、残りは進める。

成功の `data`:

| 項目 | 型 |
|---|---|
| `manifest` | object。既定値を埋めた宣言の全部 |
| `plan.errors` | 文字列の配列。空でなければ組み立てられない |
| `plan.components` | `{code, role, repoDir, bundleSubdir, git:{branch, commit, dirty}}` の配列。`repoDir`、`branch`、`commit` は文字列か null |

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `not_found` | 0 | その名前のファイルが無い | 一覧で確かめる |
| 400 | `invalid_manifest` | 0 | 宣言が正しくない。`message` に最初の理由 | YAML を直す |

固有の状態は無い。受付、読み直し、取消、期限は[チェーンの状態と操作](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作)に従う。

| 入力・状況 | 期待結果 |
|---|---|
| 部品が 4 件で、git がすぐ終わる | `succeeded` の応答一つ |
| 一つの git に 3 秒かかる | 1 秒で `pending`。残りの部品の結果が入っている。3 秒で push |
| 部品のフォルダが一つ無い | 根は `succeeded`。`plan.errors` に 1 件、その部品の `git` は null と `false` |
| 一つの git が時間切れ | その単位だけ `failed`、根は `succeeded` |

| 切り替え | 内容 |
|---|---|
| 今の口 | 部品を一つずつ順に調べ、全部終わってから 200 |
| 今の相手 | 見つからない |
| 変わること | 1 秒で宣言の確かめが返る |
| 並べて動かす間 | 相手がいないので、新しい口ができたら、使われていないことを確かめて消す |

## release.bundle.build

| 項目 | 内容 |
|---|---|
| 目的 | 部品をビルドし、展開して起動するだけのフォルダと zip を作る |
| 口 | `POST /api/v1/releases/:name/build`。チェーン (運び方は未確定) |
| 版 | 1。項目の追加は互換 |
| 認証と認可 | 共通 |
| 副作用 | あり。宣言の `build` の命令を **各部品の作業中の checkout で** 実行し、`<output_dir>/<name>-<version>` を消して作り直し、zip を上書きする |
| 使う相手 | 見つからない (人は `cli` の `npm run release` を使う) |
| `waitMs` | 1000 |
| `timeoutMs` | 10800000 (3 時間)。命令 1 回と zip の上限が 10 分なので、命令と本番用の導入を合わせて 15 回までの宣言が収まる (160 分)。残りの 20 分は、確かめ、コピー、起動ファイル、部品の git に見る。超える宣言は `plan` で `too-many-steps` とする。今ある宣言は 12 回 |
| `retainMs` | 3600000 |
| `durable` | `true`。再起動で途切れたら `failed` (`interrupted`) で終える |
| `cancel` | `cooperative`。止めると作りかけのフォルダが残る |
| 同時に進める数 | 全体で 1。超えたら `CHAIN_BUSY` |

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `name` | 文字列 (path) | 必須 | 宣言のファイルの名前 |
| `version` | 文字列 | 任意 | 英数字で始まる、英数字と `.`、`_`、`+`、`-` の 64 文字まで。省くと主の部品の `package.json` の版、無ければ `0.0.0` |
| `skipBuild`、`skipInstall`、`skipArchive` | 真偽 | 任意 | 既定 `false` |

```text
release-build
├─ plan                                       宣言、版、部品の場所を確かめる
├─ build          after plan                  主でない部品を先に、順に
│  └─ component-build × 部品の数 (上限 32)      前の部品を after で待つ
├─ assemble       after build
│  └─ component-assemble × 部品の数 (上限 32)   コピーと、本番用の npm ci
├─ launcher       after assemble              起動ファイル、VERSION.json
└─ archive        after launcher              zip
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 上限 |
|---|---|---|---|---|---|---|
| `plan` | - | 必須 | `version:文字列, components:整数` | `repo-missing`、`version-invalid`、`too-many-steps` (再試行不可)。`effect` は `none` | 自分 | 1 分 |
| `build` | `plan` | 必須 | なし (子の行で分かる) | `child-failed` | 自分 | 下の子の合計 |
| `component-build`。`key` は `code` | 前の部品 | 必須 | `steps:{cmd, ok, code}[]` | `step-failed`、`step-timeout` (再試行可)。`effect` は `partial` (checkout の `node_modules` と `dist` が変わる) | 自分 (shell) | 命令 1 回 10 分 |
| `assemble` | `build` | 必須 | `bundleDir:文字列` | `child-failed` | 自分 | 下の子の合計 |
| `component-assemble`。`key` は `code` | - | 必須 | `copied:文字列[], missing:文字列[]` | `copy-failed`、`install-failed`、`install-timeout` (再試行可)。`effect` は `partial` | 自分 (`npm ci`) | 導入 1 回 10 分 |
| `launcher` | `assemble` | 必須 | `bundledNode:真偽` | `runtime-missing`、`write-failed` | 自分 | 5 分 |
| `archive` | `launcher` | 必須 | `zipPath:文字列`。`skipArchive` なら作らずに成功し、`zipPath` は無い | `archive-failed`、`archive-timeout` (再試行可)。`effect` は `partial` | 自分 (zip、PowerShell) | 10 分 |

- 深さは 3、単位の数は最大 70 (根 1、段 5、子 64)。
- `component-build` は前の部品を待つので、一つ失敗したら後ろは `skipped` になる。`component-assemble` は並列に進めてよく、一つが失敗しても残りは最後まで進める。
- 途中の結果は経過の表示にだけ使う。`archive` が終わるまで、フォルダも zip も配らない。
- 命令の標準エラーは、失敗した時だけ末尾 2000 文字を `error` と一緒に残す。秘密が混じりうるので、`trace` には入れず、本体の記録に置く。

成功の `data`: `name`、`version`、`bundleDir`、`zipPath` (文字列か null)、`components` (`{code, role, branch, commit, dirty}[]`)。

| HTTP | `error` | `retryable` | 条件 | 復旧 |
|---|---|---|---|---|
| 404 | `not_found` | 0 | その名前のファイルが無い | 一覧で確かめる |
| 400 | `invalid_manifest` | 0 | 宣言が正しくない | YAML を直す |
| 400 | `invalid_body` | 0 | 型か版の形が違う。`detail` に理由 | 要求を直す |
| 409 | `build_in_progress` | 1 | ほかの組み立てが動いている (名前が違っても)。チェーンでは `CHAIN_BUSY` | 終わるのを待つ |

根の失敗は `child-failed`。今の口の 500 は下の「切り替え」に書く。

| 現在状態 | 操作・事前条件 | 処理と副作用 | 遷移先 | 応答・エラー | 再実行・復旧 |
|---|---|---|---|---|---|
| 同じ版の配布物がある | 新しい `chain` で同じ版 | `assemble` の初めにフォルダを消す | 作り直し中 | `pending` | 古い zip は `archive` が上書きするまで残る |
| 作り直し中に失敗、取消 | - | フォルダは途中のまま残る | 途中 | `failed`、`cancelled` | 新しい `chain` で出す。前の配布物は戻らない |

受付、読み直し、取消、期限は[チェーンの状態と操作](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#状態と操作)に従う。

| 入力・状況 | 期待結果 |
|---|---|
| 部品のフォルダが無い | 規定時間内に `plan` が `failed` (`repo-missing`)、残りは `skipped`、根は `failed`。何も消さない |
| ふつうの組み立て | 1 秒で `pending`。部品が終わるたびに push、最後に `data` |
| 二つ目の部品のビルドが失敗 | その単位は `failed` (`step-failed`)、後ろは `skipped`。前の配布物は残る |
| 本番用の導入が一つ失敗 | `component-assemble` は `failed`、`launcher` と `archive` は `skipped`、根は `failed` |
| 動いている間に、もう一つ頼む | 受け付けない (`CHAIN_BUSY`) |

| 切り替え | 内容 |
|---|---|
| 今の口 | 全部終わるまで答えない。成功は 200、失敗は 500。500 には、段と `errors[]` を持つ結果 (`error` は無い) と、`{"error":"build_failed","message"}` の二つの形がある。`plan` の失敗も 500 になる。導入に失敗しても zip まで作り、`ok` を `false` にする |
| 今の相手 | 見つからない |
| 変わること | 1 秒で受付が分かり、部品ごとに経過が届く。導入に失敗したら zip を作らない |
| 並べて動かす間 | 相手がいないので、新しい口ができたら、使われていないことを確かめて消す |
