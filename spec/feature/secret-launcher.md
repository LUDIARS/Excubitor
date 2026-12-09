# native exe へ秘密を渡す起動ラッパー

仕様 ID `SPEC-EX-SECRET-LAUNCHER`。実装は `src/secret-launcher/`。

パスワードをファイルで受け取る native exe (Postgres の initdb の `--pwfile`、psql の `PGPASSFILE`、
Garnet の `--config-import-path` など) に、Vault の値を渡すための部品。

## なぜ要るか

catalog の `exec_args` には Vault の値を展開できない。値を catalog に書くと git に平文で残る。
コマンドラインに書くと、同じ PC のどのプロセスからでも `Win32_Process.CommandLine` で読める。
env で渡すと、その exe の子プロセスにも引き継がれる。
そこで、起動ユーザーだけが読めるフォルダに一時ファイルを書き、exe にはそのファイルのパスだけを渡す。

## 決まり

1. **置き場**: 起動ユーザーごとのフォルダ (Windows は `%LOCALAPPDATA%\LUDIARS\secret-launch\<名前>`)。リポジトリの中には置かない。
   起動のたびに ACL を「起動ユーザーだけ・継承なし」に付け直し、`icacls /save` の SID で確かめる。ほかの ACE があれば起動しない。
2. **秘密の受け取り**: 呼び出し側が渡す env (Vault の値) からだけ読む。足りない変数は名前だけを出して止まる。
3. **exe に渡すもの**: 一時ファイルのパス (引数か、`PGPASSFILE` のようなパスだけの env)。exe の env からは秘密の変数を抜く。
   1 回の起動で複数のファイルを渡せる (例: psql に `PGPASSFILE` と SQL のファイル)。
4. **消す時期**:
   - 常駐 (`service`): 起動を確かめた (例: catalog のポートが TCP 接続を受けた) 直後。
   - 一回きり (`once`): exe が終わった直後。
   - 起動に失敗したとき (起動できない、準備の前に終わった、時間切れ、中身の生成の失敗) も必ず消す。
   - 消す前に中身をゼロで上書きする (できる範囲。ファイルシステムが古いブロックを残す分はディスクの暗号化が守る)。
   - 消せなかったら exe を止めてエラーにする。プロセスの `exit` のときにも同期で消す。
5. **次の起動での掃除**: Windows ではサービスを強制終了で止めるので、消す前に殺されることがある。
   起動の最初に、ラッパーの命名 (`secret-<16 桁の 16 進>.<拡張子>`) のファイルだけを消す。消せないときは起動しない。
6. **ログ**: exe の stdout・stderr とラッパー自身のメッセージ・エラーを、秘密の値を `[REDACTED]` に置き換えてから出す。
   チャンクの境目にまたがる値も隠す。
7. **ポート**: 準備の確認に使うポートは catalog から受け取る。ラッパーは既定のポートを持たない。

## 使い方

```ts
import { launchWithSecretFiles } from '../secret-launcher/launch.js';
import { tcpReady } from '../secret-launcher/readiness.js';

await launchWithSecretFiles({
  name: '<名前>',                                    // フォルダ名にもなる。英小文字・数字・'-'
  secretEnv: ['<変数名>'],
  env: { ...process.env, '<変数名>': value },
  files: [{ key: 'config', extension: '.conf', render: (secrets) => '...' }],
  command: '<exe のパス>',
  args: (paths) => ['--config', paths.config!],        // パスだけを渡す
  mode: 'service',                                     // または 'once'
  ready: tcpReady({ port }),                           // service のとき。port は catalog から
});
```

- `once` では `stdin` (標準入力へ流す Readable) と `rawStdout` (標準出力をバイトのまま受ける Writable) も渡せる。
  `rawStdout` はデータを書くプログラム (pg_dump) 用で、伏せ字にしない。標準エラーは今までどおり伏せる。
  流し元・受け手が失敗したらプログラムを止める ([pg-backup](pg-backup.md))。

## テスト

`src/secret-launcher/launch.test.ts`。

- ラッパーを別のプロセスとして起動し、すべてのプロセスの `Win32_Process.CommandLine` にパスワードが無いこと
  (同じ照会で子のコマンドラインが読めることも確かめる)、出力にパスワードが無いこと、子の env に秘密が無いこと、
  準備のあとにフォルダが空であることを確かめる。
- 失敗の各経路 (起動できない、準備の前に終わる、時間切れ、生成の失敗、一回きりの異常終了) でファイルが残らないこと。
- 複数のファイルとパスだけの env を渡し、すべて消えること。
- 前回の残りを次の起動で消すこと、ラッパーの命名でないファイルには触らないこと。
- フォルダの ACL が起動ユーザーの 1 件だけで、継承が無いこと。
