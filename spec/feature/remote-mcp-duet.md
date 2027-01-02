# Duet 向けリモート MCP サーバ (OAuth) {#SPEC-EX-REMOTE-MCP-DUET}

- 状態: **初版を実装 (未公開)**。認証は案 B (§5) で実装した (2026-12-11、K.M. さんが別セッションで
  「Access でログイン → token を自動更新 → サーバは毎回 token を確かめ本人の email だけ通す」方式を了承)。
  実装との差分と、まだ入れていないものは §12、公開手順は §13。人間の判断が要る点は §10。
- 作成: 2026-12-11
- 関連: [`admin-caller-auth.md`](admin-caller-auth.md) (管理 API の主体と scope) /
  [`intrusion-monitor.md`](intrusion-monitor.md) (17336 の公開入口、国の制限) /
  [`intrusion-origin-adoption.md`](intrusion-origin-adoption.md) /
  [`cf-tunnel-routes.md`](cf-tunnel-routes.md) / 既存 MCP `src/mcp/` (stdio と backend 直載せの `/mcp`)
- 方針との関係: AIFormat `RULE_AI_SECURITY.md` §3.1.2 は「管理者権限は loopback の直接操作に限る」。
  本設計はその **例外を新たに作る**。K.M. さんが 2026-12-11 に例外を認めた (§10-1)。

## 1. 何を解くか

Duet (claude.ai のクラウド側で動く Claude) から、本社 PC の Excubitor にサービスの一覧・状態確認・
起動・停止・再起動を依頼し、Concordia 経由で grok / Gemini のセッションを起動したい。

- Duet は Anthropic のクラウドから接続する。本社 PC の loopback (Ex 本体 17332) には届かない。
- 届くのは **443 番で HTTPS 公開された Streamable HTTP の MCP サーバ** だけ (§2.2)。
- 使うのは K.M. さん本人だけ。他人・他の claude.ai アカウント・他のクライアントからは使えないようにする。

扱わないこと: 既存の `/mcp` (backend 直載せ、未認証、terminal / aws-compute / cf-tunnel / federation /
update ツールを含む) の公開。既存 `/mcp` は loopback 専用のまま変えない。

## 2. 外部仕様の確認結果 (2026-12-11 に読んだもの)

### 2.1 MCP 認可仕様

読んだ版: 2025-06-18 と 2025-11-25 (https://modelcontextprotocol.io/specification/2025-11-25/basic/authorization)。
それ以降の版は未確認。

- MCP サーバ (resource server) は RFC 9728 の Protected Resource Metadata (PRM) を出し、
  `authorization_servers` を示す。未認証には 401 + `WWW-Authenticate: Bearer resource_metadata="..."`
  (2025-11-25 では well-known だけでも可だが、claude.ai は 401 の header を求める。§2.2)。
- access token は **自分宛て (audience) のものだけ受ける** (RFC 8707)。受けた token を下流へ
  そのまま渡す (token passthrough) のは禁止。token を query string で受けない。
- 認可サーバ (AS) は RFC 8414 か OIDC Discovery のメタデータを出す。OAuth 2.1、PKCE S256 必須。
  `code_challenge_methods_supported` が無いとクライアントは先へ進まない。
- クライアント登録は 2025-11-25 で CIMD (Client ID Metadata Document) が推奨 (SHOULD)、
  DCR は MAY に格下げ、事前登録も可。
- transport (Streamable HTTP): `Origin` header を必ず検証する。クライアントは
  `MCP-Protocol-Version` を送る。`Mcp-Session-Id` は任意。

### 2.2 claude.ai の custom connector

出典: https://support.claude.com/en/articles/11175166-getting-started-with-custom-connectors-using-remote-mcp 、
https://claude.com/docs/connectors/building/authentication 、 https://platform.claude.com/docs/en/api/ip-addresses

- 登録欄は URL と「サインイン方法」。OAuth のときは「Claude の OAuth client (CIMD)」
  「自動登録 (DCR)」「自分の OAuth client (client ID と、あれば secret)」から選ぶ。
- **任意ヘッダーは足せる** (依頼時の見込みと違う)。「API key」方式で `Authorization: Bearer` /
  任意 header、「Other options → Add extra header」で追加 header も足せる。ただし
  `authorization` / `x-api-key` / `x-auth-token` 以外の名前は Anthropic の承認が要る。
  本設計は OAuth を前提とし、固定 header は使わない (漏れたときに失効・期限の管理ができないため)。
- callback URL は `https://claude.ai/api/mcp/auth_callback`。
- **443 番以外の URL には接続できない**。
- 接続元は Anthropic のクラウド。発信元 IPv4 は `160.79.104.0/21` と `153.61.208.0/20`
  (MCP の tool 呼び出しに使うと明記)。**AS のメタデータ取得・token 交換も Anthropic 側から届く**
  (AS の前段の WAF でフローが壊れることがあると明記)。
- 401 + `WWW-Authenticate: Bearer resource_metadata="..."` を要求。200 応答の `WWW-Authenticate` は見ない。
  PRM の `resource` は URL と完全一致。`authorization_servers` は先頭 1 件だけ使う。
- PKCE は常に S256。token endpoint は `application/x-www-form-urlencoded` を受けること。
  無効な refresh token には `invalid_grant`。`scopes_supported` に `offline_access` があれば要求する。
- 時間制限: discovery / 登録 / token は 10 秒、refresh は 30 秒。tool 1 回は 240 秒、結果は約 15 万文字。
- transport は Streamable HTTP (HTTP+SSE は廃止予定)。
- 未確認: 「自分の OAuth client」で secret を入れたときの token endpoint 認証方式
  (`client_secret_basic` か `client_secret_post` か)。§6.3 の国の例外に影響する。

### 2.3 Cloudflare Access

出典: https://developers.cloudflare.com/cloudflare-one/access-controls/ai-controls/secure-mcp-servers/ 、
同 `mcp-portals/`

- MCP サーバ向けの型は 2 つ。(a) Access を OIDC プロバイダ (SaaS アプリ) にし、MCP サーバが
  その OAuth client になる型。(b) MCP portal。portal の `/mcp` は Access の OAuth discovery を
  指す 401 を返す。
- MCP クライアント (claude.ai) に対して Access が DCR / CIMD を出すかは **未確認** (文書に記載なし)。
- 「OAuth の authorize / token endpoint は公開インターネットから届く必要がある」(要約の抽出で原文未確認)。

### 2.4 Tailscale Funnel

出典: https://tailscale.com/kb/1223/funnel (2026-01-20 検証の版)

- 待ち受けは 443 / 8443 / 10000 のみ (claude.ai に使えるのは 443 だけ)。ドメインは `*.ts.net` のみ。
- 帯域制限あり (値は非公開)。Funnel の層に認証は無い (文書に記載なし)。

## 3. 構成

```
Duet (claude.ai, Anthropic egress)
  │ HTTPS 443  https://<mcp 用 hostname>/mcp
  ▼
Cloudflare (Tunnel。Access は §5 の案による)
  │ cloudflared
  ▼
Ex intrusion gateway (catalog: excubitor / role public-ingress, loopback)
  │ 国・exploit path・burst の判定、Vg security_access 記録 (既存)
  ▼
excubitor-remote-mcp (新規プロセス, loopback)      ← 本設計の対象
  │ ① OAuth (resource server、案によって AS も)
  │ ② 許可リスト・監査・確認 token
  ├─► Ex backend (catalog: excubitor / port, loopback)  … 主体 `remote:duet` の exma1 token
  └─► Concordia (catalog: concordia / port, loopback)    … spawn-session (§7.3)
```

- **新規プロセスに分ける**。Ex backend (17332) に載せない。理由: (1) intrusion 仕様が「管理ポートを
  tunnel の転送先にしない」と定めている (intrusion-rollout.md)。(2) admin-caller-auth §4 の
  `forwarded_to_loopback` 検査と衝突しない。(3) 公開面のコード (OAuth・許可リスト) を管理 API と
  分けて、落ちても Ex 本体に響かない。
- catalog: `Excubitor/excubitor.catalog.yaml` に service `excubitor-remote-mcp` を足す
  (`tier: personal`、`autostart: false`、health は `/health`)。**port 番号は catalog で採番する**
  (本書に番号を書かない。port-source-rule)。起動・停止は Ex (supervisor) が行う。
- gateway の route に `excubitor-remote-mcp` を origin として載せる (intrusion-rollout.md の手順。
  cloudflared の ingress は gateway を向いたまま、hostname を 1 つ足す)。hostname は
  `EXCUBITOR_CF_TUNNEL_ALLOWED_HOSTNAMES` の allowlist に載せる。**本書の作成では設定を変えていない**。
- Ex backend への接続: loopback HTTP + `Authorization: Bearer exma1.remote:duet.<mac>`
  (admin-caller-auth §1 の主体を 1 つ足す)。named pipe (local-control) は `excubitorctl` の OS アカウント
  境界で、サービス制御そのものを担う。remote-mcp は Ex の control route を通すことで既存の queue・
  監査・reconcile に乗せ、pipe を直接叩かない。
- Duet から受けた OAuth token は **下流へ渡さない** (token passthrough 禁止)。下流には remote-mcp
  自身の主体の token を使う。

### 3.1 公開経路の比較

| 観点 | Cloudflare Tunnel + 17336 gateway (第一候補) | Tailscale Funnel |
|------|------|------|
| 443 / 任意 hostname | 可 (自ドメイン) | 443 可、`*.ts.net` のみ |
| 既存の防御 | 国制限・exploit path・burst・Vg 記録・Discord 通知・Access | 無し (自前で全部) |
| 認証の前段 | Access を使える | 無い。MCP サーバの OAuth のみ |
| 運用実績・管理 | Ex の cf-tunnel ブローカーと adoption で管理済み | Ex の管理外 (admin-caller-auth §4 で点検するだけ) |
| 課題 | 国制限の例外が要る (§6.3) | 帯域制限、`tailscale serve` 誤設定で 17332 を晒す危険 |

結論: Cloudflare 経路を採る。Funnel は Cloudflare 側が使えない間の代替としてだけ記録し、採らない。

## 4. ツール

| tool | 下流 | scope | annotations | 備考 |
|------|------|-------|-------------|------|
| `ex_list_services` | Ex `GET /api/v1/services` | read | readOnly | 許可リスト外のサービスも見えるが、操作可否 (`controllable`) を付けて返す |
| `ex_service_status` | Ex `GET /api/v1/services/:code` | read | readOnly | |
| `ex_start_service` | Ex `POST /api/v1/services/:code/control` `{action:start}` | control | idempotent | |
| `ex_stop_service` | 同 `{action:stop}` | control | destructive | §6.2 の確認 token 必須 |
| `ex_restart_service` | 同 `{action:restart}` | control | destructive | §6.2 の確認 token 必須 |
| ~~`ex_operation_status`~~ | — | — | — | 作らない (control API は同期。§12) |
| `cc_spawn_session` | Concordia `POST /v1/admin/spawn-session` | spawn | 非 readOnly | provider は **テンプレート経由のみ** (§7.3) |

- 既存 `src/mcp/tools.ts` の `buildMcpServer` は使い回さない (terminal・update・cf-tunnel・federation・
  aws-compute を含むため)。backend への薄いクライアント部分だけ共通化する (SRP: 公開用ツール定義を
  別ファイル `src/remote-mcp/tools.ts` に置く)。
- ログ参照 (`recent_logs`) は秘密が混ざりうるので初版では出さない (§10-5)。
- 出さないもの: update / branch / vault / catalog・config 編集 / cf-tunnel / federation / terminal /
  aws-compute / kill-port / Ex 自身の再起動。

## 5. 認証方式の比較

### 案 A: Cloudflare Access を認可サーバにする

- Access に SaaS アプリ (OIDC) を作り、PRM の `authorization_servers` に Access の issuer を書く。
  claude.ai は「自分の OAuth client」で Access の client ID / secret を登録、redirect は
  `https://claude.ai/api/mcp/auth_callback`。
- K.M. さんへの限定: Access policy を本人の email 1 件 (+ 必要なら IdP・MFA 必須) に絞る。
- 利点: ログイン・MFA・失効を Cloudflare に任せられる。自前の AS コードが要らない。
- 課題 (未確認が多い):
  - Access が発行する access token の `aud` がこの MCP サーバ (resource) を指すか、RFC 8707 の
    `resource` を扱うかが不明。合わなければ MCP 仕様の audience 検証を満たせない。
  - Access のメタデータが `code_challenge_methods_supported` を出すか不明。
  - hostname 全体に Access (cloudflared の Access 検証) を掛けると、Anthropic からの `/mcp` 呼び出しが
    Access のログイン画面で止まる。`/mcp` と well-known を Access の bypass にし、token の検証は
    MCP サーバで行う形になる (= Access の前段防御は効かない)。
  - Access の SaaS OIDC と MCP portal のどちらを使うか、portal を使うと MCP サーバが Cloudflare の
    portal の後ろに回り構成が変わる。

### 案 B: MCP サーバが自分で OAuth (AS + RS) を持つ

- remote-mcp が PRM、AS メタデータ (RFC 8414)、`/oauth/authorize`、`/oauth/token`、`/oauth/revoke` を持つ。
- client は **事前登録 1 件だけ** (claude.ai の「自分の OAuth client」)。DCR も CIMD も受けない
  (登録口を開けると他人のクライアントが作れるため)。redirect_uri は callback 1 件の完全一致。
- token: access token は 10 分、`aud` = MCP の resource URL、`scope` = `read control spawn`。
  refresh token は 1 回限り (rotation)、30 日。再利用を検知したら系列ごと失効。
  token は乱数で、保存は hash のみ (SQLite)。署名鍵・client secret は KeyStore / Vault に置く。
- **本人確認を `/oauth/authorize` に置く** (ここが本人限定の要):
  - `/oauth/authorize` の path だけ cloudflared の Access を掛ける (本人の email 1 件)。
    remote-mcp は既存の `src/security/cf-access-jwt.ts` で `Cf-Access-Jwt-Assertion` を検証し、
    `email` (または `sub`) が設定の 1 件と一致しないと同意画面を出さない。
  - 同意画面で WebAuthn の user verification (admin-caller-auth §5 と同じ認証器) を要求する。
  - authorize は本人のブラウザ (JP) から開くので、国制限の例外は要らない。
- 利点: MCP 仕様 (audience、PKCE、PRM) を確実に満たせる。claude.ai 側の要件 (401 の形、
  `invalid_grant`、10 秒制限) も自分で合わせられる。Access は「本人のログイン」にだけ使う。
- 課題: OAuth の AS を自前で持つ (実装・テストの量)。暗号処理は Node 標準と既存依存の範囲に限り、
  OAuth ライブラリを足すかは依存追加の審査対象。

### 推奨

**案 B (自前の AS + RS) に、authorize だけ Cloudflare Access + WebAuthn を重ねる。**
案 A は audience 検証と PKCE メタデータが未確認で、合わなければ MCP 仕様を満たせない。
案 A の確認が取れたら §10-2 で再比較する。

### K.M. さん本人に絞る手段 (案 B の場合の多層)

1. Cloudflare Access: `/oauth/authorize` を本人 email 1 件 + MFA の policy に限る。
2. remote-mcp: Access JWT の `email`/`sub` を設定値 1 件と照合 (Access 設定の誤りに備える)。
3. 同意時の WebAuthn (本人の認証器)。
4. client は claude.ai の 1 件だけ、redirect は callback の完全一致、DCR / CIMD 無効。
5. token は `aud` 固定・短命・rotation。`excubitorctl remote-mcp revoke-all` (named pipe 経由、
   OS アカウント限定) で全失効できる。
6. 失効や異常は Discord の security 通知へ (既存の webhook)。

残る弱点: claude.ai アカウント自体が奪われると、そのアカウントのコネクタは使える。claude.ai 側の
MFA は本人の設定に依る (§10-6)。

## 6. サーバ側の安全策

### 6.1 許可リスト

- `excubitor.config.yaml` に `remote_mcp.allowed_services` を置く。サービスごとに許す操作
  (`start` / `stop` / `restart`) を書く。**書いていないサービス・操作は拒否 (fail-closed)**。
  キー `"*"` は個別に書いていない全サービスの既定 (2026-12-12 追加、§14)。
- 設定に関係なく常に拒否: `excubitor` 自身、`excubitor-remote-mcp` 自身、intrusion gateway、
  cloudflared、Vault・secret-agent に関わるもの、`tier: infra` の DB (別途許可しない限り)。
- `cc_spawn_session` は `remote_mcp.allowed_spawn_templates` (Concordia のテンプレ名) と
  `allowed_projects` の組だけ。`cwd` の任意指定は受けない。
- 許可リストの編集は loopback の管理画面か catalog/config の編集だけで、MCP からは変えられない。

### 6.2 停止・再起動の確認

呼び出し側 (Duet) が毎回ユーザに確認する前提だが、サーバ側でも確かめる。

- `ex_stop_service` / `ex_restart_service` は 2 段階: 1 回目は `confirm_token` 無しで呼び、
  サーバは対象・操作・現在の状態と、**60 秒・1 回限り・その (code, action) に束縛された**
  `confirm_token` を返す。2 回目にその token を付けたときだけ実行する。
- token は Duet の会話に残るだけで、人の在席の証明にはならない (Duet が確認を飛ばしても防げない)。
  人の在席を求めるなら §10-4。
- MCP の tool annotations に `destructiveHint: true` を付ける (クライアントが確認を出す手がかり)。

### 6.3 公開入口 (17336 gateway) の国制限

- gateway は既定で JP だけを通す。**Anthropic の発信元は JP 外** と見込まれるので、そのままでは
  `/mcp` も token 交換も止まる。
- `foreignCountryPaths` + `foreignCountryRequiredHeaders` (SPEC-EX-INTRUSION-FOREIGN-PATHS) で
  `/mcp` を `authorization` header 必須で通せる。
- **通せないもの**: PRM (`/.well-known/oauth-protected-resource`) と AS メタデータ
  (`/.well-known/oauth-authorization-server`) は認証 header 無しで Anthropic から取得される。
  現行仕様は「header 無しの国外例外」を schema で禁じている。token endpoint も、claude.ai が
  `client_secret_post` を使うなら header が無い。
- 対応案 (どれも仕様変更で、人間の承認が要る §10-3):
  1. gateway に「Anthropic の発信元 CIDR に限った国外例外」を足す (CIDR は設定で持ち、CF の
     `CF-Connecting-IP` を照合。X-Forwarded-For は使わない)。
  2. well-known の GET だけ header 無しの国外例外を許す (静的・秘密なし・GET/HEAD 限定・本文上限)。
  3. 案 A にして AS を Cloudflare 側に置く (PRM は残るので 1 か 2 は結局要る)。
- 推奨は 1 (経路が狭く、他人の国外アクセスは引き続き止まる)。
- **決定・実装済み (2026-12-11、K.M. さん「IP例外を入れて」)**: 1 を採った。gateway の route に
  `foreignCountrySources` (出典 URL・CIDR・path の 3 つ組) を足した (intrusion-monitor.md
  [SPEC-EX-INTRUSION-FOREIGN-SOURCES](intrusion-monitor.md#SPEC-EX-INTRUSION-FOREIGN-SOURCES))。
  IP 範囲と path の両方に当たるときだけ国の判定を飛ばす。Tor・exploit path・burst は従来どおり。
  CIDR は Anthropic の公式ページ https://platform.claude.com/docs/en/api/ip-addresses の
  「Outbound IP addresses」(2026-12-11 に確認): `160.79.104.0/21`、`153.61.208.0/20`。同ページは
  「Anthropic の全顧客が共有する。これだけをアクセス制御にしない」と明記しているので、認証は OAuth が担う。

### 6.4 監査ログ

- 全 tool 呼び出しを 1 行ずつ記録: 時刻、主体 (token の系列 id、Access の email)、tool、引数
  (code / action / template / project。prompt 本文は長さと hash だけ)、許可リスト判定、下流の
  応答 status、所要時間。
- 書き先: Vestigium JSONL (`${ARS_ROOT}/logs/excubitor-remote-mcp/`) と Ex の DB
  (`x-excubitor-actor: remote-mcp:duet` の注記付きで Ex 側の control 監査にも残る)。
- 記録しないもの: access / refresh token、client secret、Access JWT 本体、prompt 本文。
- 停止・再起動・spawn の実行は Discord の運用通知 (security ではない方) に 1 行出す (§10-7)。

### 6.5 その他

- rate limit: 認証済みでも 1 分あたり読み取り 60、制御 10、spawn 3 (設定値)。超過は 429。
- kill switch: `remote_mcp.enabled: false` で全 tool を 503。named pipe の
  `excubitorctl remote-mcp disable` でも切れる。
- 同時実行: 同じ code への制御は Ex の queue に任せ、remote-mcp では並べない。結果不明のときは
  再送せず `ex_operation_status` を案内する。
- `Origin` 検証: ブラウザ由来 (`Origin` 付き) の要求は拒否 (claude.ai はサーバ間で呼ぶ)。
  `MCP-Protocol-Version` が未対応なら 400。
- stateless 運用 (既存 `src/mcp/http.ts` と同じ。GET/DELETE は 405)。

## 7. 下流との接続

### 7.1 Ex backend

- admin-caller-auth §1 に主体 `remote:duet` を足す。scope は `read` + `control` だが、
  Ex 側でも **remote 用の許可リスト** を引いて control を絞る (remote-mcp の判定だけに頼らない)。
- admin-caller-auth は 2026-12-11 時点で「設計」(observe 前提)。remote-mcp は exma1 token を
  付けるが、Ex が enforce になるまでは Ex 側の主体判定は記録だけ。**公開の開始は Ex 側の enforce
  (少なくとも `remote:*` 主体の enforce) を前提条件にする** (§10-8)。

### 7.2 プロセス間通信の選択

- 案 1 (推奨): loopback HTTP + exma1 token。既存の route・queue・監査に乗る。
- 案 2: local-control の named pipe。OS アカウント境界は強いが、pipe は `excubitorctl` 用の
  全権インターフェースで、scope の概念が無い。公開面から全権の口を持たせない。

### 7.3 Concordia (grok / Gemini)

- Concordia の `POST /v1/admin/spawn-session` は provider をテンプレート (`target_provider`) から決める。
  remote-mcp は `template` (許可リストの名前)・`project`・`prompt`・任意の `model` だけを渡す。
- **この口は現在 bearer 不要 (loopback 信頼)**。remote-mcp から呼ぶと、公開面から Concordia の
  管理口を叩く経路ができる。Concordia 側にも主体付きの token 認証 (admin-caller-auth と同じ型) を
  入れるか、Ex に spawn の中継 route を作り Ex の scope 表で `spawn` を管理するかを決める (§10-9)。
- 起点 (spec/feature/personal-contract-auto-stop.md) は `self` ではなく remote 由来として渡す
  (Concordia 側の分類の追加が要る)。

## 8. 段階

1. 本書の採否と §10 の決定。
2. remote-mcp を loopback だけで実装し、ローカルの MCP クライアントで OAuth・ツール・許可リストを試す。
3. Ex の `remote:*` 主体 enforce、Concordia 側の認証 (§7.3)。
4. gateway の国外例外 (§6.3) の仕様変更と実装。
5. hostname を allowlist に追加、Access policy (authorize のみ)、gateway route 追加 (人が実施)。
6. claude.ai に custom connector を登録し、読み取りツールだけ有効で 1 週間 observe。
7. 制御・spawn ツールを有効化。

## 9. テスト

- OAuth: PKCE 必須、redirect 不一致の拒否、未登録 client の拒否、DCR/CIMD 無効、`aud` 不一致の拒否、
  refresh rotation と再利用時の系列失効、`invalid_grant`、401 の `WWW-Authenticate` の形。
- authorize: Access JWT 無し / 署名不正 / email 不一致で同意画面を出さない。WebAuthn 失敗で拒否。
- 許可リスト: 未記載のサービス・操作の拒否、常時拒否リスト、spawn のテンプレ・project の組。
- 確認 token: 期限切れ・再使用・別 code / 別 action への流用の拒否。
- token passthrough が起きないこと (下流への要求に Duet の token が含まれない)。
- 監査ログに token・prompt 本文が出ないこと。
- gateway: 国外例外が対象 path と CIDR に限られ、他の path は国外から拒否されること。

## 10. 未決事項 (人間の判断が要る)

1. ~~**方針の例外**~~ **決定 (2026-12-11、K.M. さん)**: 「管理は loopback の直接操作に限る」(RULE_AI_SECURITY §3.1.2) に、
   Duet からの control / spawn を例外として認める。
2. 認証方式: 案 B (推奨) か案 A か。案 A は Access の audience・PKCE メタデータ・client 登録の確認が先。
3. ~~国制限の例外 (§6.3) の方式~~ **決定 (2026-12-11)**: Anthropic の発信元 CIDR に限る。実装済み。
   いずれも SPEC-EX-INTRUSION-FOREIGN-PATHS の変更になる。
4. 停止・再起動に人の在席確認 (WebAuthn やスマホへの承認通知) を毎回求めるか。求めると Duet 単独では
   完結しない。
5. ログ参照ツールを出すか (秘密の混入対策が要る)。
6. claude.ai アカウント側の MFA を前提にしてよいか。
7. 実行通知の宛先 (Discord の運用チャンネル)。
8. Ex の admin-caller-auth enforce を公開開始の前提にするか (推奨: する)。
9. ~~Concordia spawn-session の認証~~ **決定 (2026-12-12、K.M. さん)**: Concordia 側の token で持つ。実装は Concordia の別 PR。
10. ~~公開 hostname~~ **決定 (2026-12-12)**: `ex-mcp.ai-run-do.com`。Access は既存の再利用 Allow ポリシーを使う (MFA は公開前に確かめる)。
11. ~~許可リストの初期値~~ **決定 (2026-12-12、K.M. さん)**: 全サービスを操作してよい (`"*": [start, stop, restart]`)。
    excubitor* と cloudflared は設定に関係なく拒否のまま。
12. ~~PDF の保存~~ **決定 (2026-12-12、K.M. さん)**: 保存の窓口は Excubitor ではなく Concordia に置く (§14)。

## 11. 未確認のまま残っている外部仕様

- claude.ai の「自分の OAuth client」での token endpoint 認証方式 (basic / post)。
- Cloudflare Access が MCP クライアントに DCR / CIMD を出すか、token の `aud` と RFC 8707 の扱い。
- MCP 認可仕様の 2025-11-25 より新しい版の有無 (Cloudflare の文書は 2026-07-28 版に触れているが未読)。
- Anthropic の発信元が実際に JP 外か (IP の地理情報は見込み。gateway の `CF-IPCountry` で確認する)。

## 12. 実装 (初版) {#SPEC-EX-REMOTE-MCP-DUET-IMPL}

コードは `src/remote-mcp/`。catalog は `excubitor-remote-mcp` (`autostart: false`)、設定は
`excubitor.config.yaml` の `remote_mcp:` (例をコメントで置いた。宣言しないと起動を拒否する)。

| ファイル | 役割 |
|---|---|
| `config.ts` | `remote_mcp:` と env の読み込み・検証 (欠けたら起動拒否)。下流 URL は Ex が注入する `EXCUBITOR_URL` / `CONCORDIA_URL` |
| `token-store.ts` | SQLite (`data/remote-mcp.sqlite`)。code / access / refresh を hash で保存、refresh の rotation と再使用時の系列失効、停止スイッチ |
| `oauth-metadata.ts` | PRM (path 付きと無し)、AS メタデータ、401 の `WWW-Authenticate` |
| `access-identity.ts` | `Cf-Access-Jwt-Assertion` を Ex 既存の `cf-access-jwt.ts` で検証し、email を許可リストと照合 |
| `authorize-router.ts` / `consent-requests.ts` / `consent-page.ts` | `/oauth/authorize` の検証・同意画面・code 発行 |
| `token-router.ts` / `client-auth.ts` | `/oauth/token` (code / refresh)、`/oauth/revoke`、client 認証 (basic / post) |
| `mcp-route.ts` | `/mcp` (stateless Streamable HTTP)。bearer と audience の確認、Origin 付き要求の拒否 |
| `tools.ts` / `service-view.ts` | ツール 6 つ。scope → 回数制限 → 許可リスト → 確認 token → 下流 → 監査 |
| `policy.ts` / `confirm-tokens.ts` / `rate-limit.ts` | 許可リスト、2 段階確認、回数制限 |
| `downstream.ts` | Ex / Concordia への loopback HTTP (Duet の token は渡さない) |
| `audit-log.ts` | 監査ログ (pino、1 行 1 JSON。prompt は長さと SHA-256 のみ) |
| `app.ts` / `main.ts` / `ctl.ts` | 組み立て、起動口 (127.0.0.1 のみ)、ローカル CLI (`status` / `disable` / `enable` / `revoke-all`) |

設計 (§4〜§7) からの差分:

- `ex_operation_status` は作らない。Ex の `POST /api/v1/services/:code/control` は同期で結果を返すため。
  通信が切れて結果が分からないときは、再送せず `ex_service_status` で確かめるよう tool の応答で促す。
- 同意時の WebAuthn (§5 の 3) は **未実装**。本人確認は Cloudflare Access (policy 側で MFA を必須にする) と
  email の照合の 2 段。WebAuthn は別 PR (§10-4 と合わせて判断)。
- 停止スイッチと全失効は named pipe ではなく、同じ PC の OS アカウントから SQLite を直接操作する CLI
  (`npm run remote-mcp:ctl -- disable` / `revoke-all`)。停止は再起動なしで即効く (要求ごとに DB を見る。
  `/health` は DB を見ない)。
- 下流への主体 token (§7.1 の `remote:duet`) は未実装。Ex の admin-caller-auth が未実装のため、今は
  `x-excubitor-actor: remote-mcp:<email>` の注記だけ。
- 国外例外 (§6.3) は gateway に実装した (`foreignCountrySources`、`src/intrusion/foreign-country-sources.ts`)。
  有効にするのは `data/intrusion-config.json` への route 追加 (§13 手順 7)。
- Concordia の spawn-session は無認証のまま (§10-9)。spawn は `remote_mcp.spawn.templates` が空なら使えず、
  そのとき `CONCORDIA_URL` も要らない。

テスト: `src/remote-mcp/*.test.ts` (25 件)。OAuth の一連 (PKCE、code の 1 回限り、redirect 不一致、
refresh の再使用)、scope、許可リスト、確認 token の束縛、Origin 拒否、停止スイッチ、prompt が監査に
出ないこと。下流と Access 検証は fake。

## 13. 公開と Duet 登録の手順 (未実施)

本書の作成・実装では、次のどれも行っていない。順番に人が行う。

1. **判断**: §10-9 (Concordia の認証) を決める (§10-1・§10-3 は決定済み)。
2. **IP 範囲の再確認**: 公開の直前に https://platform.claude.com/docs/en/api/ip-addresses の
   「Outbound IP addresses」を読み直し、手順 7 の `cidrs` と一致することを確かめる。
3. **client secret と本人の email**: email は Vault の `EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS` (カンマ区切り) に
   登録する (git 管理の YAML に個人データを書かない)。client secret は 32 文字以上の乱数を作り、Ex の Vault (WebUI「環境変数」) に
   `EXCUBITOR_REMOTE_MCP_CLIENT_SECRET` として登録する。どちらも `excubitor-remote-mcp` に紐付ける (`PUT /api/v1/vault/bindings/:code` は一覧を
   丸ごと置き換えるので、両方の名前を 1 回で渡す)。
4. **Cloudflare Access**: 公開 hostname の `/oauth/authorize` だけを守る Access アプリを作る
   (ブローカー `POST /api/v1/cf-access/apps` に `path: "/oauth/authorize"`、`service: "excubitor-remote-mcp"`。
   team domain と AUD はブローカーが runtime-config の `cloudflareAccess` に書き、起動時に env で届く)
   (policy は本人の email 1 件 + MFA)。他の path (`/mcp`、`/.well-known/*`、`/oauth/token`、`/oauth/revoke`)
   には Access を掛けない (Anthropic のサーバから届く必要がある。認証は OAuth の token で行う)。
5. **設定**: main checkout の `excubitor.config.yaml` に `remote_mcp:` を書く (例はファイル末尾のコメント)。
   `public_base_url` は公開 hostname、`client_id` は任意の 8 文字以上。`allowed_emails` と `access` は書かない
   (手順 3・4 で env から届く)。`allowed_services`・`spawn` は §10-11・§14 のとおり。
6. **起動**: マージ後に Ex 経由で build・起動する (`npm run ctl -- service excubitor-remote-mcp start --json`
   か WebUI)。`/health` が 200 になること、ログに `remote-mcp listening on loopback` が出ることを確かめる。
7. **公開経路**: hostname を `EXCUBITOR_CF_TUNNEL_ALLOWED_HOSTNAMES` (cf-tunnel の allowlist) に足し、
   intrusion gateway の route に `excubitor-remote-mcp` (catalog の port) を origin として足し、
   cloudflared の ingress は gateway (catalog の `public-ingress`) を向ける (intrusion-rollout.md の手順)。
   **管理ポート (17332) を tunnel に向けない。** route には国外例外を付ける (例は intrusion-monitor.md
   の SPEC-EX-INTRUSION-FOREIGN-SOURCES)。`paths` は `/mcp`、`/.well-known/oauth-protected-resource`、
   `/.well-known/oauth-authorization-server`、`/oauth/token`、`/oauth/revoke` だけにし、`/oauth/authorize`
   は入れない (本人のブラウザから JP で開く)。`data/intrusion-config.json` の変更は Ex の再起動で反映される。
8. **外からの確認** (認証なしで見えるもの): `https://<hostname>/.well-known/oauth-protected-resource/mcp` が
   JSON を返す。`POST https://<hostname>/mcp` が 401 と `WWW-Authenticate: Bearer resource_metadata=...` を返す。
9. **Duet への登録**: claude.ai の Settings → Connectors → Add custom connector。
   - URL: `https://<hostname>/mcp`
   - サインイン方法: OAuth →「自分の OAuth client」。Client ID は手順 5 の `client_id`、Client Secret は手順 3 の値。
   - 接続するとブラウザで `/oauth/authorize` が開く → Access でログイン → 同意画面で「許可する」。
10. **観察**: 最初の 1 週間は `allowed_services` を空 (読み取りだけ) にして監査ログを見る。問題が無ければ
    操作を許すサービスを足す。止めるときは `npm run remote-mcp:ctl -- disable`、token を捨てるときは
    `revoke-all`。

## 14. 追補 (2026-12-12): 許可の既定・個人データの置き場・Access のパス限定

- **許可の既定 `"*"`**: `allowed_services` のキー `"*"` は、個別に書いていない全サービスに効く。
  個別の指定があればそちらを使う (例: `"*": [start, stop, restart]` と `actio: [start]` なら actio は start だけ)。
  Excubitor 自身 (excubitor*) と cloudflared は設定に関係なく拒否する (`policy.ts`)。
- **本人の email**: `remote_mcp.allowed_emails` を省くと env `EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS`
  (Vault、カンマ区切り 1〜4 件) から読む。`excubitor.config.yaml` は git 管理なので、本番は env を使う。
- **Access の team / AUD**: `remote_mcp.access` を省くと env `EXCUBITOR_SERVICE_CONFIG_JSON` の
  `cloudflareAccess` から読む。これはブローカーが Access アプリを作ったときに runtime-config へ書き、
  Ex が起動時に注入する値。どちらも無ければ起動を拒否する。
- **Access のパス限定**: ブローカーの `POST /api/v1/cf-access/apps` と `/remove` に `path` を足した
  (cf-tunnel-routes.md)。アプリの domain は `<hostname><path>`。
- **ファイル保存はここに置かない**: Duet から PDF の原本を PC に保存する窓口は、K.M. さんの指示で Excubitor ではなく
  Concordia に置く (責務: Ex はサービス監視、保存は Cc)。リモート MCP の `/mcp` は本文を 1 MiB までに制限した。

## 15. 設計の追補 (2026-12-12): Concordia と Actio もつなぐ {#SPEC-EX-REMOTE-MCP-DUET-SELF-TOOLS}

- 状態: **設計のみ (未実装)**。K.M. さんの依頼 (2026-12-12): 「Cc、Ex、Actio とかの自作ツールを Duet から使いたい。
  設計に入れて」。Tunnel・Access・gateway route など **入口の変更は、作る前に K.M. さんに確認する**。
- **前提 (K.M. さん 2026-12-12)**: 今の Discord 中心の仕掛け (通知・操作) を、**dots と Site / Artifact 中心**に移す。
  役割は、dots が状況を見て動かす側、Site / Artifact が人が見て操作する画面。Discord は移し終えるまで残し、
  止めるときは二重通知にならない順で止める (別途)。本節のツールは Duet・dots が動かす口であり、人の画面は
  Site / Artifact が持つ (画面からの操作も、このリモート MCP か各サービスの loopback を通す。新しい入口は作らない)。
- **役割分担 (K.M. さん 2026-12-12、そのまま)**:

  | 役割 | 担当 |
  |------|------|
  | インタフェース | Site / Artifact と dots / Duet |
  | 管制と管理 | Concordia / Actio |
  | サービス死活監視 | Excubitor |
  | 個々のセッション連携やサポート | Lictor |

  補足 (K.M. さん 2026-12-12、そのまま): 「インタフェースとLictor(ランナー)は個別環境です。」
  インタフェース (Site / Artifact、dots / Duet) と Lictor (ランナー) は、それぞれ個別の環境で動く前提にする。
  Concordia / Actio / Excubitor はそれらから呼ばれる側で、インタフェースやランナーの中には置かない。
  リモート MCP はインタフェースの環境 (claude.ai・ChatGPT) と本社 PC の管制・監視をつなぐ口であり、
  ランナー (Lictor) への指示は Concordia を経由する (リモート MCP から Lictor を直接呼ばない)。
  この読み方は K.M. さんが確認した (2026-12-12「その読み方で合ってる」)。

  この分担から、リモート MCP の各ツールの「正本の判断」は下流に置く: 起動の可否・起点は Concordia
  (`CONCORDIA_REMOTE_CALLER_TOKEN`、Concordia の personal-contract-auto-stop.md)、タスクの正本は Actio、サービスの
  状態と起動・停止は Excubitor。リモート MCP 自身は Duet / dots への口 (認証・許可リスト・監査) だけを持つ。
- **置き場所 (論点 15.3-5)**: 今の実装は Excubitor のリポジトリ・プロセス (`excubitor-remote-mcp`) にある。
  分担に合わせるなら、Duet / dots の口は「管制」側として Concordia の持ち物 (`concordia-remote-mcp`) に移し、
  Excubitor は死活監視の API を下流として出すだけにする案がある。移しても公開の入口 (hostname・Access・gateway) は
  同じ 1 つ。移すかどうかは K.M. さんが決める。決まるまでは今の場所で進め、ツールの下流呼び出しは移しても
  変わらない形 (各サービスの loopback API + 主体 token) にしておく。

### 15.1 つなぎ方の比較

| 観点 | 案 1: このリモート MCP に相乗りさせる (推奨) | 案 2: サービスごとに別の connector |
|------|------|------|
| 公開の入口 | 1 つのまま (`ex-mcp.ai-run-do.com`、§10-10) | Cc・Actio それぞれに hostname・Access・gateway route が要る |
| 認証 | OAuth・Access・email 許可リスト・監査・国外例外を共用 | サービスごとに OAuth を作り直す |
| 下流 | remote-mcp から loopback で Cc / Actio を呼ぶ (§7 と同じ形) | 各サービスが公開面を持つ (今は全部 loopback 専用) |
| 責務 | remote-mcp は「Duet 向けの公開窓口」。Ex 本体の監視とは分かれている (§3) | 各サービスに公開面のコードが散る |
| Duet 側の見え方 | connector 1 つにツールが並ぶ。ツール名の頭 (`ex_` / `cc_` / `actio_`) で分ける | connector が増える |

結論: 案 1。入口を増やさないので、公開時の確認は §13 の 1 回で済む。プロセス名と hostname は Ex の
ままだが、役割は「本社 PC の自作ツールを Duet へ出す窓口」と読み替える (名前の付け替えは別途)。

### 15.2 足すツール (案)

Concordia (catalog `concordia`、loopback):

| tool | 下流 | scope | 備考 |
|------|------|-------|------|
| `cc_spawn_session` | 既存 (§4・§7.3) | spawn | Cc 側の token 認証 (§10-9) が前提。Duet からの起動は本人の直接操作として扱う (K.M. さん 2026-12-12「1 扱う」) |
| `cc_list_sessions` | Cc のセッション一覧 | read | 名前・状態・project だけ。会話本文は返さない |
| `cc_save_document` | Cc の保存窓口 (§14) | write | PDF 原本の保存。Cc 側の新設 API。大きさの上限・保存先は Cc の仕様で決める |

Actio (catalog `actio`、loopback):

| tool | 下流 | scope | 備考 |
|------|------|-------|------|
| `actio_list_tasks` | `GET /api/tasks` (`category` で絞る) | read | 期限・状態・category |
| `actio_add_task` | `POST /api/tasks` | write | 担当は `category` (`owner:duet` / `owner:dots`) で表す (Actio に担当欄が無いため) |
| `actio_update_task` | `PATCH /api/tasks/:id` | write | 完了・期限変更 |
| `actio_delete_task` | `DELETE /api/tasks/:id` | write / destructive | §6.2 と同じ確認 token |

- scope に `write` を足す (§4 の `read` / `control` / `spawn` と並べる)。許可リストはサービスごとに
  ツールを列挙する (`remote_mcp.allowed_tools`、既定は読み取りだけ)。
- 下流の主体: Cc・Actio にも remote-mcp 自身の主体 (`remote:duet`) の token で入る。Duet の token は渡さない (§3)。
  Actio は今 `actio-local` の loopback 信頼で書けるので、公開面から呼ぶ前に Actio 側に主体付きの認証を入れる
  (Cc と同じ型。§10-9 と同じ判断)。
- 監査: 件名・メモの本文は残さず、長さと hash だけ (§6.4 と同じ)。

### 15.3 論点 (K.M. さんの判断が要る)

1. **dots の扱い**: Concordia の決まり (cdgd-management.md「dots は各サービスへ直接書き込まない」「依頼は Cc が持つ」) と、
   Actio のタスクを dots と共有したい件がぶつかる。候補:
   - (a) dots は読み取りだけ。dots の書き込みは Cc への依頼として出し、Cc が Actio に書く (決まりを保つ)。
   - (b) 決まりを改め、dots に `actio_*` の write を許す (dots 用の OAuth client を別に作り、`owner:dots` の行だけに限る)。
   - (c) dots は今回つながない (Duet だけ)。
   dots は ChatGPT 側から来るので、つなぐなら client と許可リストを Duet と分け、§2.2 と同じ確認
   (ChatGPT の connector の認証方式) が要る。
   上の前提 (dots が動かす側) からは (a) では足りない場面が多く、(b) か、(a) の「Cc 経由の依頼」を
   dots の主な書き口として整える形が候補になる。どちらでも dots の書き込みは Cc の判断記録に残す。
2. **Actio の認証**: 公開面から書くなら Actio 側に主体付き token を入れるか (推奨: 入れる)。
3. **Cc のツールの範囲**: `cc_list_sessions` や `cc_save_document` を出すか。会話本文・ログは出さない前提。
4. **入口**: 案 1 なら新しい hostname・Access アプリ・gateway route は増えない。ただし公開そのもの (§13 の手順 4・7) は
   まだ実施しておらず、実施の前に K.M. さんの確認を取る。
5. **リモート MCP の置き場所**: Excubitor に残すか、管制側の Concordia に移すか (上の「置き場所」)。

### 15.4 段階

1. 本節の論点 (15.3) の決定。
2. Cc の spawn 認証 (§10-9) と Actio の主体認証を、それぞれのリポジトリの PR で入れる。
   Cc 側は 2026-12-12 に実装して提出 (env `CONCORDIA_REMOTE_CALLER_TOKEN`、ヘッダー `x-concordia-remote-caller`、
   `/v1/admin/spawn-session` だけで `self`)。remote-mcp の `downstream.ts` はこのヘッダーを付けて呼ぶ (Vault に同じ値を
   `excubitor-remote-mcp` と `concordia` の両方へ紐付ける)。
3. remote-mcp に `cc_*` / `actio_*` を足す (loopback だけで試す)。
4. §13 の公開 (K.M. さんの確認後)。最初の 1 週間は読み取りだけ。

## 16. C++ 版 (2026-12-31) {#SPEC-EX-REMOTE-MCP-DUET-NATIVE}

[duet-ops-requirements.md](../plan/duet-ops-requirements.md) の決定 (12/19) に沿って、窓口を C++ の別プログラム
`excubitor-remote-mcp` (native/) にした。段6b の枝 (`native/6b`) の `native/src/remote_mcp/` を土台に、今の main の部品へ
つなぎ替えたもの。作り直していない。

| 項目 | 内容 |
|---|---|
| 待ち受け | `127.0.0.1` だけ。`EXCUBITOR_REMOTE_MCP_PORT`。backend の 17332 とは別のリスナー (lapilli::http::Server) |
| 認可 | §12 と同じ (OAuth の AS 兼 RS、PKCE S256、事前登録の client 1 件、refresh rotation、token は hash だけを SQLite に保存) |
| 本人確認 | `/oauth/authorize` の Cloudflare Access JWT と email 許可リスト。検証は main の `backend/access_jwt` を使う。email の claim が無い (service token の sub だけの) assertion は通さない |
| ツール | 読み取り (一覧・状態・概要・最近の異常)、再起動は確認 token の 2 段階。停止と設定変更は出さない (要件 2)。Concordia の起動は spawn templates が空なら出さない |
| 下流 | backend の loopback API (`EXCUBITOR_URL`) の `/api/v1/services`・`/api/v1/overview`・`/api/v1/error-tasks`・`/api/v1/services/:code/control`。actor は `remote-mcp:<email>` |
| 拒否 | Excubitor 自身と cloudflared は許可リストに何を書いても拒否 (§6.1)。全部の口を持つ本体 (main の既定) では、`runtime: node` などのサービスも監督役が起動し直す (2027-01-01 のクラウドでの通し: node の無い所では 502 と `spawn node` の失敗)。501 `runtime_not_migrated` は、操作の口が分離の口 (`native_local`) だけの構成で返る |
| 制限モード | `EXCUBITOR_RESTRICTED` (0 以外) では起動を拒否する。制限モードは操作 API を拒否するので、窓口を並べても Duet は拒否しか受けない。制限モードと窓口を両立させる経路は未決 |
| 停止・失効 | `excubitor-remote-mcp status|disable|enable|revoke-all` (同じ PC で、再起動なしに効く) |

段6b との違い:

- `/mcp` の応答は event stream を 1 回で返す (途中の keep-alive コメントを送らない)。再起動は最長 200 秒待つので、
  前段 (トンネルや CDN) のアイドル切断はそれより長くする。
- 設定の検査は zod の形の検査の後に同じ規則 (https・URL・email・サービス名) を手で確かめる (main の zod に refine が無いため)。

catalog の `excubitor-remote-mcp` は C++ の実行ファイル (`stage/bin/excubitor-remote-mcp`) を指す (2027-01-01 の枝)。
catalog は全拠点で共有するので、Node 版の Excubitor の拠点 (本社 PC) はこの項目を起動できなくなる。もともと
`autostart: false` で、本社 PC には `dist/remote-mcp/main.js` が無いので、今も起動できない。配布物 (install) にも
`excubitor-remote-mcp` を入れた。

Linux の本体は listen の確かめに `/usr/bin/ss` (iproute2) を使う。無い機械では一覧の準備が終わらず、`/health` の
`native_ready` が false のままになる (2027-01-01 のクラウドで見つけた。窓口の通しは、入れてから通った)。

まだ無いもの: 公開の入口 (§17)、Duet への登録、制限モードとの両立。

## 17. AWS の入口: CloudFront と Cernere (2027-01-01) {#SPEC-EX-REMOTE-MCP-DUET-CERNERE}

K.M. の決定 (2027-01-01):「CloudFront と Cr」。Concordia の AWS 版 (12/30 に入口 CloudFront・認証 Cr と決定、
Concordia の `spec/feature/worker-gate.md`) とそろえる。

### 17.1 本人確認を Cernere で

Duet との OAuth の形は変えない (§12・§16 の AS 兼 RS、client 1 件、PKCE S256)。変わるのは、同意画面を開ける人の確かめ方だけ。

```
Duet ──GET /oauth/authorize──▶ 窓口 ──302──▶ Cernere /oidc/authorize (state・nonce・PKCE、client は窓口)
          (このブラウザに __Host-exrm_login)      │ パスキーでログイン、Cernere の同意画面
                                                  ▼
窓口 /oauth/cernere/callback?code&state ◀──302──┘
   │ POST /oidc/token (client_secret_basic、code_verifier) ── backchannel_url があれば同じ機械の中で
   │ id_token (RS256) を確かめる: 署名 (JWKS)・iss・aud が自分だけ・exp・iat が 10 分以内・nonce
   │ sub が allowed_subjects にある (または allowed_emails にあり email_verified が true)
   ▼
窓口の同意画面 ──許可──▶ Duet へ code (今までどおり)
```

- 使う Cernere の口は C++ 版の標準の OIDC (`/oidc/authorize`・`/oidc/token`・`/.well-known/jwks.json`)。
  discovery は読まない: C++ 版の Cernere は全部の口を issuer + 決まったパスに置く (Cernere の `app/oidc_scopes.cpp`)。
- 同意画面の答え (POST) は、Cernere から戻ったブラウザの cookie が要る。Access のように毎回の署名が無いので、
  ログインの往復と同意画面を、同じブラウザに結び付けて確かめる。cookie は `__Host-`・Secure・HttpOnly・SameSite=Lax・10 分、
  許可のあとで消す。state は 1 回限りで、別のブラウザが使った state は本人も使えない。
- 許されていない人には、Cernere の利用者 ID (sub) を画面に出す。持ち主が自分の ID を読んで設定に書くため。監査記録にも残す。
- 窓口が Duet に出す token の subject は `cr:<sub>` (メールで通したときはメール)。actor は `remote-mcp:cr:<sub>`。

設定 (`excubitor.config.yaml` の `remote_mcp:`):

```yaml
remote_mcp:
  identity: cernere              # 既定は access (Cloudflare Access、本社の Tunnel 用に残す)
  cernere:
    issuer: https://<Cernere の公開の名前>     # Cernere の CERNERE_OIDC_ISSUER と同じ
    client_id: <Cernere に登録した client>
    allowed_subjects: [<K.M. さんの Cernere の利用者 ID>]
    backchannel_url: http://127.0.0.1:<Cernere の port>   # 同じ機械なら。無ければ issuer へ公開の番地だけで出る
  control_timeout_sec: 55        # CloudFront の応答待ち (§17.2) より短く
```

秘密は `EXCUBITOR_REMOTE_MCP_CERNERE_CLIENT_SECRET` (Vault) だけ。Cernere 側の client は、redirect_uri
`https://<窓口の公開の名前>/oauth/cernere/callback`、scope `openid email`、`client_secret_basic` で登録する
(Cernere の管理の口。動的登録は MCP 用の client だけなので使えない)。

Cloudflare Access の部品は消さない。`identity: access` (既定) のときだけ使い、`cernere` のときは
`cf-access-jwt-assertion` を読まず、Access の設定も要らない。前段の nginx はこの見出しを落とす。

前提の課題: ログインはブラウザが Cernere の公開の名前 (`/oidc/authorize` と Cernere の画面の `/oidc/consent`) に届くことが要る。
2026-12-31 の確認では、AWS の Cernere は本体が 200、公開の番地と画面が 503。これが直るまで、この入口ではログインできない。

### 17.2 CloudFront の構成

Concordia の worker-gate と同じ形: CloudFront → 同じ機械の nginx (443、TLS) → 窓口 (127.0.0.1)。nginx のひな形は
`native/deploy/remote-mcp-entrance.conf.in`。Concordia と同じ nginx に server を 1 つ足す。

| 項目 | 内容 |
|---|---|
| 公開するパス | `/mcp` (POST)、`/oauth/token`・`/oauth/revoke` (POST)、`/.well-known/oauth-authorization-server`・`/.well-known/oauth-protected-resource[/mcp]` (GET)、`/oauth/authorize` (GET・POST)、`/oauth/cernere/callback` (GET)。ほかは nginx が 404。`/health` は出さない |
| キャッシュ | どのパスもしない。CloudFront は管理ポリシーの CachingDisabled。窓口も全部の応答に `cache-control: no-store` |
| 転送する見出し | origin request policy は AllViewerExceptHostHeader 相当で、`authorization`・`content-type`・`accept`・`cookie`・`mcp-protocol-version`・`mcp-session-id` とクエリ全部を渡す。Host は nginx が公開の名前に固定する。`X-Forwarded-*`・`Forwarded`・`X-Real-IP`・`Cf-Access-Jwt-Assertion` は nginx が落とす (窓口は読まない) |
| 直の接続を断る | ① セキュリティグループで 443 を CloudFront の managed prefix list (`com.amazonaws.global.cloudfront.origin-facing`) だけに開ける。② CloudFront の origin custom header に合言葉 (`X-Origin-Verify`、64 文字) を付け、nginx が無いものを 403。③ 窓口は loopback だけで待つ。別案として CloudFront VPC origin (公開の口を開けない) もある |
| 機械の口 | 外から開けるのは 443 だけ (上の prefix list)。窓口の port・17332 は開けない |
| 証明書 | CloudFront 側は ACM (us-east-1、無料)。CloudFront → nginx も HTTPS で、nginx に公開の名前の証明書 (Let's Encrypt など)。origin protocol policy は HTTPS only |
| 応答の待ち時間 | 窓口は event stream を 1 回で返す (§16)。CloudFront の origin response timeout は既定 30 秒、設定で 60 秒まで (それ以上はクォータの申請)。60 秒にして、`control_timeout_sec` を 55、nginx の `proxy_read_timeout` を 65 にする。それより長い再起動は「結果が分からない」と返り、状態を見直す |
| Anthropic からだけに絞る | Duet の呼び出し (`/mcp`・`/oauth/token`・`/oauth/revoke`・`/.well-known/*`) は Anthropic の公開する送信元 (`160.79.104.0/21`、`153.61.208.0/20`) から来る。AWS WAF の IP セットでこれらのパスだけ絞れる。`/oauth/authorize` と callback は持ち主のブラウザから来るので絞らない。送信元は全利用者で共通なので、絞っても認証の代わりにはならない |
| 費用の見込み | CloudFront は無料枠 (月 1 TB・1,000 万要求) の中に収まる量。ACM は無料。WAF を使うなら Web ACL 月 $5 + ルール 1 つ月 $1 + 要求 100 万あたり $0.60 で、月 $6〜7 ほど。nginx は Concordia と共有なら増えない。どの数字も今回は料金表で確かめていない |

### 17.3 確かめたこと (2027-01-01、クラウドの Linux)

- `native/tests/remote_mcp_cernere_test.cpp`: 偽の Cernere で、本人・別の人・期限切れ・署名違い・nonce 違い・aud 違い・iss 違い・
  別のブラウザ・state の使い回し・期限切れの state・Cernere でのログイン中止・設定の誤り。
- `native/tests/remote_mcp_cernere_e2e.py`: 本物の `excubitor-remote-mcp` のプロセスと loopback の偽の Cernere で同じ確かめと、
  Duet の token と MCP の `tools/list` まで。Cernere のパスキーと画面の部分は飛ばした。
- 本物の Cernere (C++ 版) とも、CloudFront・nginx とも、まだつないでいない。
