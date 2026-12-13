/**
 * 同意画面とエラー画面の HTML (外部資源なし、全値を escape)。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import { AUTHORIZE_PATH } from './oauth-metadata.js';

function escapeHtml(value: string): string {
  return value.replace(/[&<>"']/g, (ch) => (
    { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[ch] ?? ch
  ));
}

const STYLE = `body{font-family:system-ui,sans-serif;max-width:32rem;margin:3rem auto;padding:0 1rem;line-height:1.6}
code{background:#f3f3f3;padding:0 .25rem}button{font-size:1rem;padding:.5rem 1.25rem;margin-right:.75rem}`;

/** 同意画面に付けるヘッダ: 埋め込み禁止・外部資源禁止・キャッシュ禁止。 */
export const CONSENT_PAGE_HEADERS: Record<string, string> = {
  'content-type': 'text/html; charset=utf-8',
  'cache-control': 'no-store',
  'x-frame-options': 'DENY',
  'content-security-policy': "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; frame-ancestors 'none'",
  'referrer-policy': 'no-referrer',
};

export function renderConsentPage(input: {
  requestId: string;
  email: string;
  redirectUri: string;
  scopes: readonly string[];
}): string {
  const scopes = input.scopes.map((scope) => `<li><code>${escapeHtml(scope)}</code></li>`).join('');
  return `<!DOCTYPE html><html lang="ja"><head><meta charset="utf-8"><title>Excubitor へのアクセス許可</title>
<style>${STYLE}</style></head><body>
<h1>Excubitor へのアクセス許可</h1>
<p><strong>${escapeHtml(input.email)}</strong> としてログインしています。</p>
<p>次の接続先に、Excubitor の操作を許可しますか。</p>
<p><code>${escapeHtml(input.redirectUri)}</code></p>
<ul>${scopes}</ul>
<form method="post" action="${AUTHORIZE_PATH}">
<input type="hidden" name="request_id" value="${escapeHtml(input.requestId)}">
<button type="submit" name="decision" value="approve">許可する</button>
<button type="submit" name="decision" value="deny">拒否する</button>
</form></body></html>`;
}

export function renderErrorPage(message: string): string {
  return `<!DOCTYPE html><html lang="ja"><head><meta charset="utf-8"><title>Excubitor</title>
<style>${STYLE}</style></head><body><h1>許可できません</h1><p>${escapeHtml(message)}</p></body></html>`;
}
