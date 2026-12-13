# Excubitor の C++ 移行 (native/)

検討と根拠は計画書「ExcubitorのNode版をC++へ移す移行計画」(https://claude.ai/artifact/HhZ7io63nawf486tCrZHd8、2026-12-13)。
この文書はリポ内の正本として、決まったことと各段の完了条件だけを置く。

## 決まったこと (2026-12-13)

1. 移す順番は excubitorctl → 共通部品 → 常駐の監督役 → 本体の前段 (API を群ごと)。
2. C++ のコードは Excubitor リポの `native/` に置く。
3. Lapilli にない部品 (YAML・名前付きパイプ・AES-GCM・DPAPI など) はまず Ex 側で作り、動いてから Lapilli `native/` へ移す。
4. C++ にするのは中核 (local-control・process・control・catalog・db・secrets・vault、次に scanner・log など) だけ。MCP・remote-mcp・auto_fix・release・aws-compute・colab・各種インストーラーは Node の別プロセスとして残す。

外部契約 (catalog・IPC v1・excubitorctl・HTTP 17332・子プロセスの環境変数・データファイル・暗号化ファイル・常駐の登録) は変えない。
Node 版は段6まで消さず、各段は Revisor のローカル PR に分ける。

## 段と完了条件

| 段 | 中身 | 完了条件 | 状態 |
|---|---|---|---|
| 0 土台と物差し | `native/` (CMake・C++20・Lapilli・OpenSSL・SQLite・yaml-cpp)、`ex-native`、CI (`.github/workflows/native.yml`)、ダンプ用スクリプト `scripts/native/dump.ts`、暗号化ファイルの見本 `native/tests/fixtures/crypto/` | 空の exe が Windows と Linux でビルドでき、ダンプ一式が PC で取れている | Windows は MELPOT PC で確認。Linux は CI で確認する。ダンプは 2026-12-13 に取得 (93 サービス、catalog 34 ファイル、環境変数 92 件 + 失敗 1 件、IPC と HTTP は全件) |
| 1 excubitorctl | `native/src/local_control/` と `excubitorctl` | 全コマンドで Node 版と出力が一致 (operation_id を除く) | `native/tests/parity/ctl-parity.mjs` の 61 件が一致。稼働中の監督役への `status` も一致 |
| 2 共通部品 | catalog・excubitor.config.yaml・SQLite の表・config.enc・vault.json・DPAPI・`exsa1` トークン・子の環境変数。`ex-native dump catalog` / `dump env <code>` | PC 上の全 catalog で正規化 JSON が一致、全サービスの環境変数の名前と値のハッシュが一致、今の config.enc と vault を読める | catalog・config.enc・Vault・子の環境変数は `native/tests/parity/common-parity.mjs` で PC の実データと一致 (2026-12-13: yaml 35 ファイル・catalog・環境変数 95 サービス、キーの順番まで)。SQLite の表は段3で使う分と一緒に別 PR。下の「段2で後に回したもの」 |
| 3 監督役 | `excubitor-supervisor.exe` (IPC サーバー、起動・引き取り・再起動方針・健康監視) | 黒箱テスト、監督役だけを落としても子は再起動ゼロで引き取る、PC で 24 時間常用 | 未着手 |
| 4 本体の前段 | 17332 を C++ が受け、移していないルートは Node 本体へ転送 | 群ごとにダンプと応答が一致し、実運用で 1 週間エラーがない | 未着手 |
| 5・6 | 周辺の要否判断と Node 本体の退役 | — | 未着手 |

## 段2で後に回したもの

- SQLite の表 (service_prefs など): 読む側を段3の監督役と一緒に入れる。
- catalog の監視 (file watch・polling) と last-known-good の控え: 常駐する段3で入れる。今は 1 回読むだけ。
- Vault の取得元ピア (拠点が本社から値を受け取る設定): C++ はピアから取らず、取得元ピアがある Vault では環境変数の組み立てを `vault_source_peer_not_supported_by_native` で止める (控えだけで黙って起動しない)。
- 鍵・config.enc・Vault は読むだけ。鍵の新規作成・書き込み・古い鍵からの付け替えは Node 版が受け持つ。

## 運用の決まり

- 動いている Excubitor の停止・差し替え (タスクの起動先の付け替えなど) は利用者の指示があるまで行わない。段1の `excubitorctl` も、呼び出し側 (start-excubitor.bat・手順書) の付け替えは別の判断とする。
- C++ に移した部分の Node 側を変えるときは、同じ PR で C++ 側か突き合わせの正解も直す。
- ダンプは機械ごとの情報なので `data/` (git 管理外) に置き、リポには入れない。
