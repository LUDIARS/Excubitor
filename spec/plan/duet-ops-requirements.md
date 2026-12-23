# Duet がサービス運用を受け持つための要件 (Excubitor C++ 版)

2026-12-19、利用者の決定: Duet がつなぐ窓口 (リモート MCP) と死活監視の Excubitor 本体の両方を、Excubitor の C++ 版 (`native/`) に置き換える。
今の Node 版リモート MCP (`spec/feature/remote-mcp-duet.md`) の公開作業はしない。

この文書は、同日に本社PC の Excubitor を読み取りだけで調べた結果から、C++ 版に入れてほしいことをまとめたもの。

## 調べて分かったこと (2026-12-19 13:18 JST、本社PC)

- `/api/v1/services` から 175 件を読めた。running 26 (autostart 11) / stopped 109 (autostart 4) / crashed 21 / unknown 19。
- health_ok が false は 71 件で、ほとんどは常時止めているサービス。
- autostart なのに停止: garnet、genius、io-camera-relay、villa (24 時間以上)。停止の始まりは API から取れない。
- 12:24:35・12:40:46・12:58:57 に、無関係な十数件の `last_down_at` が同じ時刻にそろっていた。サービスではなく見張り側か PC 全体の一時停止の疑い。Discord のダウン通知が誤報になっている可能性。
- Quaestor・Memoria は `/health` が 404 で、サービスごとに確かめる URL が違う。
- restart_policy が on-failure / always のものは 12 件だけ。
- lictor・glab-bot など 19 件が unknown。
- 本社PCの Excubitor の main は origin より 32 コミット遅れていた (Revisor の反映後の再起動が手動)。

## 要件と、入れる段

| # | 要件 | 理由 | 入れる段 (native-migration.md) |
|---|---|---|---|
| 1 | Duet から直接届く MCP 窓口 (OAuth、本人 1 アカウント、監査ログ) | Duet の定期実行は本社PCのセッションへ依頼を送れない | 6b (済み: `excubitor-remote-mcp`。公開はまだ) |
| 2 | 窓口のツールは最初は読み取りだけ (list / status / overview / 最近の異常)。再起動は 2 段階確認、停止と設定変更は出さない | 誤操作の範囲を小さくする | 6b (済み) |
| 3 | 監視対象を絞る印 (常時稼働・重要度) をサービスごとに持つ | 175 件中 26 件しか常時動かさず、残りの health 失敗が通知を埋める | 5b (済み: catalog の `watch`、応答の `ops`) |
| 4 | 状態に「停止の始まり」「最後の終了理由と終了コード」「ログ最終行の要旨」を含める | 今は API から取れず、原因の見立てができない | 5b / 5d (済み: サービスの応答の `ops`) |
| 5 | health の確かめ方をサービスごとに持つ (HTTP の URL・TCP・プロセス) | /health が無いサービスがある | 5b |
| 6 | 見張り側の一斉ダウンをサービスの停止と区別する (同時刻に多数落ちたら見張り側の異常として 1 件にまとめる) | 12/19 の同時ダウンの誤報疑い | 5b |
| 7 | 自動再起動の方針 (回数上限つき on-failure) を標準にし、再起動の回数と結果を状態に出す | 今は 12 件だけ。夜間は Duet が動けない | 3c-2c の方針を catalog 側で標準化 |
| 8 | unknown を作らない (判定できないときは理由を状態に出す) | 19 件が unknown | 5b |
| 9 | デプロイの最後 (main の反映・再起動・health 復帰) を追える状態 | 反映後の再起動が手動で、遅れに気づきにくい | 5c (済み: `/api/v1/deploy-status`) |
| 10 | 見張り役自身の生存を外から確かめられる (最終更新時刻を返す) | 見張りが止まると全部見えなくなる | 5a-3 |

## Duet 側の使い方 (予定)

- 1 時間おき (9〜22 時) に窓口の list / status を読み、前回との差分だけを 利用者に知らせる。変化がなければ何も出さない。
- 再起動は 利用者の返事を受けた会話の中でだけ行う。定期実行では変更をしない。
- 夜間は Excubitor の自動再起動に任せ、朝のまとめで報告する。

## 未決事項 (2026-12-19 23:00 JST の動作確認から)

本社PCのセッション「C++版 Cr/Cc/Nx/Ho/Li動作確認」の報告 (12/19 23:00 JST) より。どれも人の判断待ちで、変更はしていない。

| # | 内容 | 当たる段・場所 |
|---|---|---|
| A | Concordia C++ 版は、今の catalog の env のままでは起動を拒否する (`CONCORDIA_MODE` が無い、`CONCORDIA_GEN5_MODE=solo` と `CONCORDIA_DISCORD_SUBSIDIARY_AUTOSTART` が拒否条件)。catalog は本番の TS 版用で、入れ替えは人の指示待ち | Ex の移行計画の段ではなく catalog の切り替え (#303 の `runtime: native`)。Duet の監視対象の一覧 (要件3) を決めるときに、どちらの Concordia を見るか決める |
| B | Lictor は Concordia C++ 版に `/v1/sessions` が無いため つながらない | Concordia の移植の残り (Ex の外)。要件8 (unknown を作らない) で、Lictor を「依存先が未対応」と状態に出せるようにする |
| C | Nexus は Excubitor の catalog に定義が無く、接続トークンと組織キーも Vault に未登録 | catalog の追加と Vault への登録 (Vault の書き込みは段5f で C++ へ移した)。値の登録は 利用者の作業 |
| D | Cernere C++ 版は Linux 専用 (PORTING.md の 12/14 の決定) で、WSL の Ubuntu でビルド・テスト18本・起動まで成功。Excubitor から WSL 内のサービスを起動・監視する道は移行計画に無い | 段5b (監視) と段3c-2 (起動) に「WSL 内のサービス」を足すか決める |
