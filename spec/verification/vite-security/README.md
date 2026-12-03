# Vite 8 のセキュリティ更新

関連タスク `actio:a014b93d-17e2-4c7a-93f3-d91c7f736fc9`

ルートの `package-lock.json` で、Log Weaver の Vite を 8.3.4 から
[CVE-2026-140097 の修正版](https://github.com/vitejs/vite/security/advisories/GHSA-p4f5-76q4-ffq7) 8.3.7 に更新する。
Log Weaver の `^8.0.0` と、その Vitest および Vitest Mocker の
`^6.0.0 || ^7.0.0 || ^8.0.0` は 8.3.7 を許容する。
親の依存レンジと lockfile 上の Vite 5.4.21 は既存の指定を使う。

8.3.7 が要求する PostCSS 8.5.32、Rolldown 1.2.18 とその OS・CPU 別バインディング、
Oxc 型定義 0.156.0 も同じメジャー内で更新する。
PostCSS の既存依存と Rolldown の既存プラグインユーティリティはそのまま利用できる。
互換性の異なる Vite の系統は各 Vitest が使用する。
ビルド、変換、ネイティブバインディングは上流パッケージが担う。

## 受け入れ条件 {#SPEC-EX-VITE-SECURITY-LOCK}

C-59 verifyViteLock(before, after, releases): Vite 8.3.7 と必要な推移依存だけを公開 npm 配布情報に一致させる

検証は既存の qs 更新と同様に、ローカルの作業基点と更新後の lockfile を比較し、
固定版の公式メタデータを参照する。
検証コードの通信は公開 npm レジストリへの固定版メタデータの GET に限る。
認証情報、プロジェクトのファイル、環境変数は送信しない。

`node --test spec/verification/vite-security/verify.test.mjs` で、公式配布情報との一致を確認し、
旧版、不正な integrity、親レンジの変更、対象外パッケージの変更を拒否する。
