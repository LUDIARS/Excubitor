# サービスの作業チェーン {#SPEC-EX-SERVICE-CHAIN}

ほかのサービスと画面が Excubitor に頼む仕事を、AIFormat の
[ステートフルプロセスチェーン](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md) として
受け付け、答え、残す部分。C++ 版 (`native/src/chain/`) だけにある。使っているのは、画面からの起動、停止、再起動と、まとめての起動と停止。
Concordia からの起動、停止、再起動は、[設定](#サービスへの口)があるときだけ受ける。

どの操作がどの単位を持つかは [定義書](../interface/README.md) に、状態と番号の決まりは上の正本にある。ここには、Excubitor が決めたことだけを書く。

## 分担

| 持ち主 | 持つこと |
|---|---|
| Portus (`portus::ChainHost`) | 何を、いつ、誰に答えるか。同じ要求の識別、規定時間、push、期限、保持 |
| `ServiceChains` | 排他、時計、保存の順、自分のスレッド 1 本 |
| `ChainLedger` | 表 `process_chains`。1 行が 1 チェーン |
| `LedgerLock` | 台帳の持ち主を一つのプロセスに決める lock |
| 接続の側 | 相手の確認、権限、`params` の検査、送信。Celeritas、HTTPS、WebSocket のどれでも同じ。HTTPS は `HttpChains`、Celeritas は `NodeChains` |
| 仕事の側 | 単位を足し、進み具合を `change()` で知らせる。サービスの操作は `ServiceLifecycle` |
| `ServiceExecutions` | Concordia の `Execute` などを、チェーンの受付と読み直しに直す。`ExecutionStore` は、表 `service_executions` に、チェーンごとに `kick` と `idem` を持つ |
| `ServiceNode` | Celeritas の `Node` と、Cernere の一覧で相手と資格を確かめる部品 |

## 受け付けてから答えるまで

1. 接続の側が、相手、権限、`params` を確かめてから `accept()` を呼ぶ。
2. 残す操作 (`durable`) は、受け付けたことを保存してから仕事を始める。保存の前に終わったもの (取消、期限) は始めない。
3. 答えと push には、保存した所までを入れる。取消の答えも、保存してから返す。
4. 送る、始める、止めるは、どれも `ServiceChains` のスレッドから、起きた順に出る。接続の側と仕事の側を、排他を持ったまま呼ばない。

保存できない間は、仕事を始めず、答えも送らない。1 秒ごとにやり直し、記録には最初の失敗だけを残す。

## 台帳

- 表は台帳が自分で作る。Node 版には無いので、両方の版が同じに作る表 (`db/excubitor_schema`) には入れない。
- 結果は 1 時間 (操作ごとに変えられる)、識別の記録は終わってから 24 時間残し、その後で行を消す。
- 起動の時は、受付の前に全部の行を戻す。途中だったチェーンは `failed` (`interrupted`) で終え、続きは進めない。番号は、前に送ったものより小さくならない。
- 読めない行と、もう無い操作か版の行は、仕事をした後かもしれない。同じ識別の要求を `CHAIN_UNAVAILABLE` で断り、記録に残す。
  どちらも、もう誰も問い合わせられない時間 (期限と識別の 24 時間。読めない行は合わせて 48 時間) を過ぎたら、次の起動で消す。

## 記録の持ち主

台帳を開くのは、一つのプロセスだけとする
([呼ばれた側が再起動したとき](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md#呼ばれた側が再起動したとき))。

- lock は、台帳と同じ `data/` の `chains.lock` を SQLite のファイルとして開き、`BEGIN EXCLUSIVE` のまま持ち続ける。中身は書かない。
  持っているプロセスが落ちると、OS が外す。`excubitor.sqlite` には掛けないので、ほかの読み手は今のまま読める。
- lock を取ってから、行を読み戻す。取れなくても本体の起動は進み、3 秒ごとに取り直す。その間は、チェーンを始める要求、`ReadChain`、
  `CancelChain` だけを `CHAIN_UNAVAILABLE` (503) で断る。
- 止まるときは、最後の保存が済んでから外す。待っていた側は、そこから読み戻して受け始める。
- 保存と送信のたびに、まだ持っているかを確かめる。失っていたら、保存も送信もせず、次に起動するまで断る。ファイルを消すか置き換えると
  こうなる。Windows では、開いているファイルは消せない。
- ファイルは残してよい。消すのは、本体が動いていない間だけにする。

## 画面への運び方

- HTTPS の要求は、一つずつ別の接続として扱い、自分の答えを待つ。push の届け先にはならない。
- 保存が間に合わず、規定時間に 5 秒を足しても答えが無ければ `CHAIN_UNAVAILABLE` (503) で返す。チェーンは残っていて、同じ要求で読める。
- 呼び出し元は `browser`、利用者は空とする。理由は[認証と認可](../interface/common.md#認証と認可)に書く。

## サービスへの運び方

- Celeritas の `Reply` 一つを、一つの接続として扱う (`NodeChains`)。番号は画面の要求と重ならない所から付ける。
- 途中なら `pending` で答え、続きは相手が読む速さに合わせて一つずつ渡す。読まれるまでの間の変化は、次の一つにまとまる。
- 接続が切れても仕事は続く。続きは、つなぎ直した相手の `ReadChain` で渡す。
- Celeritas の `ChainService` は使わない。台帳は画面と共用の一つで、保存してから始めることと、持ち主でない間は断ることを、`ServiceChains`
  が既に決めているため。

## サービスへの口

- 名前は `excubitor`。同じ PC からだけ受け、port は使わない。
- だれを通し、どの資格を認めるかは、Cernere の[サービス間の接続](https://github.com/LUDIARS/Cernere/blob/main/spec/interface/service-link.md)の
  とおりにする。確かめるのは Portus の `ServiceTrust`、一覧を受け取り続けるのは `ServiceSession`。一覧が届くまでは、Cernere のほかを通さない。
- 利用者の証明 (`subjectAuth`) が付いた要求は断る。ここの操作に、利用者のものは無い。
- `browser` と `browser-guest` は画面のチェーンの名前なので、Cernere に登録があっても通さない。
- 設定は、暗号化した[サービスの実行時設定](service-runtime-config.md)の `excubitor` の `serviceLink` に置く。無いか、足りなければ開かず、理由を記録に残す。
  鍵か名前が使えずに開けないときも、本体のほかの仕事は続ける。変えたら、本体を起動し直す。

| `serviceLink` の項目 | 必須 | 内容 |
|---|---|---|
| `privateKey` | 必須 | Excubitor の Ed25519 の秘密鍵 (PEM)。動かす PC で作り、ほかへ写さない |
| `cernereKey` | 必須 | Cernere の公開鍵の指紋 (SHA-256 の小文字 hex)。Cernere の起動の記録に出る |
| `cernereUrl` | 別の PC に居るとき | `wss://…`。同じ PC に居れば使わない |
| `clientId`、`clientSecret` | 必須 | Cernere の登録 `excubitor` の資格 |

- Cernere の側には、Excubitor と Concordia の公開鍵、`concordia` から `excubitor` への組、`concordia` の `service_scopes` の `service:control` が要る。
- 止める順は、口、仕事、台帳。口を先に閉じるので、止まりかけの本体は新しい要求を受けない。

## Concordia からの実行

形は[定義書](../interface/service-execute.md)に書く。ここには、Excubitor の中の決め方だけを書く。

- `Execute` は一つずつ受ける。`kick`、`idem` と `attempt`、`chain` と `call` のどれかが同じ行を探し、全部が同じ内容なら今の封筒を返し、
  違えば `IDEM_CONFLICT` にする。
- `service_executions` の行は、チェーンを受け付ける前に書く。行だけがあってチェーンが無ければ、何も始まっておらず、誰にも答えていないので、
  新しい要求と同じに期限と前提を確かめて受ける。受け付けなかったときは行を消す。
- 封筒の `data` (`snapshot` と `result`) は、送る時に、根の行と保存した記録から作る。台帳には入れない。
- `GetStatus` と `GetResult` は、保存した記録から答える。封筒で見た状態より戻ることは無い。
- 行は、チェーンの行が消えた後、次の受付のときに消す。

## サービスの操作

- 仕事をするのは監督役で、[単位ごとの答え](service-units.md)を受け取って木に写す。単位の `after` は一つ前の単位、値の名前は `git_hash` から `gitHash` のように変える。
- 監督役への操作の名前は、呼び出し元、`chain`、`call` から作る。つなぎ直しても、同じ仕事の続きが返る。
- 監督役が何も始めずに断った理由と、接続が切れたときの扱いは[定義書](../interface/service-control.md#画面からの始まり方)に書く。
- 本体を止めるときは、監督役の仕事を待たない。

## まとめての起動と停止

- 段は順に、段の中は並べて進める (`ServiceLaunch`)。同じ checkout のサービスだけは順番にする。監督役が同時の二つを断るため。
- 一つの失敗は、ほかのサービスも次の段も止めない。段と根が、何が動かなかったかを持つ。
- `unitLimit` に収まらない数なら、サービスの下の単位を省く。それでも収まらなければ、始める前に断る。

## 更新と配備

- 仕事は、前からある操作の列 (`OperationRunner`) がする。チェーンは、列が今どの単位にいるかを木に写すだけで、二つ目の実行経路は作らない。
  列の行は残るので、`operation.list` と `operation.read` からも同じ仕事が見える。
- 受け付ける前に、対象、checkout、場所の空きを調べ、始まらない要求は木を作らずに断る。受け付けたら、単位を全部足してから列へ入れる。
- 違うサービスは並べて進める (拠点で 4、ビルドは 2)。同じサービスか同じ checkout は重ねない。Excubitor 自身への操作は、ほかが全部終わってから一つだけで動く。
  場所は `WorkSlots` が一か所で数え、今の口の更新、チェーン、ほかの拠点からの依頼が同じ枠を使う。
- 仕事が中で決まる段の名前 (`dirty_check` など) から、単位の失敗の種類を選ぶ。子プロセスの出力は `outputTail` だけに入れる。
- チェーンで始めた行は、本体が再起動したら続けず、`interrupted` で終える。木も同じに終わるので、二つの答えは食い違わない。
- Concordia の拠点の設定に使う `token` は、同じ要求かを比べる値からも、台帳からも、列の行からも除く。

## ほかのサービスへの自分の契約

- `Execute` は、宣言した操作を Concordia が頼む形なので、ほかのサービスが使う物には契約 `0x0d` を使う。番号は[一覧](../interface/service-link.md)に置く。
- 操作は一つずつ、相手に要る権限を持つ。接続できることと、頼めることは別にする。
- 待つ仕事は `ChainWork` の糸でする。`ServiceChains` の糸と、接続の働き手を止めない。

## 秘密の値

- 操作は `status-only`。台帳には、単位の名前と終わり方だけが残る。再起動の後は、同じ要求に `CHAIN_GONE` か `interrupted` で答え、二度は動かない。
- HTTPS で始めたチェーンは、画面の名前ではなく、示した token の持ち主の名前で台帳に置く。画面の `GET /api/chains/…` は、あることも示さない。
- 値を渡すのは、全部の単位が成功し、頼まれた名前が全部そろったときだけにする。
- 失敗の理由は決まった語だけにする。中のエラーの文には、置き場や変数の名前が入ることがあるため。

## 受け入れ条件

- 保存より先に、仕事が始まらず、答えも push も出ない。
- 同じ識別の二度目は仕事をせず、残した結果で答える。内容が違えば `CHAIN_CONFLICT`。
- 再起動の後、終わっていた結果は同じに読め、途中だったものは `interrupted` で、番号は前より大きい。
- 識別の記録は、終わってから 24 時間を過ぎると行ごと消える。
- 台帳に書けない間は何も始まらず、書けるようになると自分で続く。
- 本体が動いている間に、同じ `data/` で別の本体を起動すると、後の側はチェーンの口だけを 503 で断り、ほかの口は答える。前の側の
  チェーンは最後まで進む。前の側が止まると、後の側が読み戻して受け始める。

- 画面からの起動は規定時間で `pending` を返し、`GET` で単位ごとに読め、死活確認が通ってから `succeeded` になる。
- `ctx` の無い要求の答えは、前と変わらない。

- Concordia からの `Execute` は、規定時間を過ぎたら `pending` で答え、単位が進むたびに push が届き、最後の封筒に結果が入る。
- 接続が切れても、本体が再起動しても、同じ `Execute` で二度は動かない。
- 登録していない鍵と画面の名前では、つながらない。

- 配備は、済んだ単位から順に読め、`restart` の下に監督役の単位が付く。ビルドが失敗したら再起動せず、後の単位は `skipped` になる。
- 同じ識別の配備は一度しか動かない。同じ checkout への二つ目は断り、違う checkout の配備は並んで進む。

- 秘密の値は、台帳とログに一文字も残らず、token の違う相手には、チェーンがあることも示さない。
- 本社の答えが遅いとき、規定時間で `pending` を返し、同じ要求で続きを受け取れる。

試験は `native/tests/chain_test.cpp`、`native/tests/service_chain_routes_test.cpp`、`native/tests/service_node_test.cpp`、
`native/tests/operation_chains_test.cpp`、`native/tests/secret_chains_test.cpp`。鍵は試験の中で作り、残さない。
