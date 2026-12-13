# Excubitor native (C++)

Excubitor の中核を C++ へ移すためのツリー。計画は [`spec/plan/native-migration.md`](../spec/plan/native-migration.md)。
Node 版は段6まで残し、各段は Node 版との突き合わせで「同じ答え」を確かめてから使う。

| 物 | 段 | 中身 |
|---|---|---|
| `ex-native` | 段0 | 共通部品 (段2) の置き場。今は `ex-native version` で OpenSSL・SQLite・yaml-cpp のリンクと動作だけを確かめる |

## 依存

- C++20、CMake 3.24 以上 (MELPOT PC は 4.4)、VS2022 BuildTools または GCC / Clang
- OpenSSL 3 以上の開発版 (DEV-DT-123 は ShiningLight の 4.1.1。4 の非推奨警告は `OPENSSL_SUPPRESS_DEPRECATED` で抑える)
- Lapilli native: `lib/lapilli` サブモジュール (Node 側と同じ固定先) を `add_subdirectory` する。Lorica・nlohmann_json はそこから取得
- SQLite 3.47.2 (amalgamation)・yaml-cpp 0.8.0: FetchContent で SHA-256 固定

## ビルドとテスト

```sh
git submodule update --init lib/lapilli
npm run native:configure      # cmake -S native -B build-native
npm run native:build          # Release, parallel 3 (大きくすると MSVC が C1060 になることがある)
npm run native:test           # ctest
```

Git Bash から `CMAKE_CXX_FLAGS` を渡すときは `/DWIN32` がパス変換されるので `-D` 形式で書く。

## Node 版との突き合わせ

```sh
# 段2以降の「正解」: PC の実データから catalog・環境変数 (値は sha256)・IPC・HTTP を読むだけで取る
cd <動いている Excubitor のチェックアウト>
node <このリポ>/node_modules/tsx/dist/cli.mjs <このリポ>/scripts/native/dump.ts all --out <出力先>

# 復号テスト用の暗号化ファイル (固定のテスト鍵) を作り直す
npm run native:crypto-fixtures
```

`dump.ts env` は Vault の鍵ファイルが揃っていないとき・拠点 (本社から値を受け取る設定) のときは何もしない
(鍵の新規作成やピアからの取得・控えの書き込みを起こさないため)。

