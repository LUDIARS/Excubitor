# サービスデプロイ検知イベント

`service-startup` はサービスの起動時に解決した Git hash を SQLite の
`service_deployments` へサービスコードごとに1行で記録する。前回 hash が存在し、かつ今回と
異なるときだけ、Concordia の `/v1/events/service-deployed` へ `service.deployed` 相当の
`code`、前後 hash、version、startedAt、restartCount を POST する。

初回起動、同一 hash の再起動、Git hash を解決できないサービスは通知しない。Concordia URL と
timeout は既存 crash dispatch と同じ `EXCUBITOR_CONCORDIA_URL` と
`EXCUBITOR_CONCORDIA_TIMEOUT_MS` を使う。

## 届くまで送る (C++ 版)

知らせは、hash の記録と同じ取引で表 `deploy_notices` に書き、監督役の専用の糸が古い順に送る
(`native/src/supervisor/deploy_notice.*`)。サービスの起動は、送り終わるのを待たない。

| Concordia の答え | 扱い |
|---|---|
| 2xx (`{"pending": true}` も同じ) | 受け取られた。行を消す |
| つながらない、時間切れ | 残りも送らずに、間を置いて始めからやり直す。順番は変わらない |
| 400 | 同じ本文は後でも受け取られないので、警告を残して行を消す |
| そのほか (401、5xx など) | 行を残して次の知らせへ進み、間を置いて送り直す |

- 間は 5 秒から始めて倍にし、5 分で止める。新しい知らせが増えたら、すぐに送って 5 秒へ戻す。
- 監督役が止まっても行は残り、次の起動で続きを送る。止まるときは、送っている途中の通信を打ち切る。
- 書いてから 7 日を過ぎた知らせは、警告を残して諦める。
- 警告は、同じ知らせの同じ失敗について一度だけ残す。通知の失敗は起動の結果を変えない。
- 答えを受け取る前に切れると、同じ知らせをもう一度送る。Concordia は `code` と `currentHash` の組を一度しか
  配らないので、投稿は一度になる。
