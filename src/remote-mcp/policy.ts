/**
 * リモートから許す操作の判定 (許可リスト)。書いていないものは拒否する (fail-closed)。
 * サービスごとの指定が無ければ `"*"` の指定 (全サービスの既定) を使う。
 *
 * 設定に関係なく常に拒否するもの: Excubitor 自身とその関連プロセス (excubitor*)、cloudflared。
 * 公開面から監督者や公開経路そのものを止めさせない。
 *
 * @implements SPEC-EX-REMOTE-MCP-DUET
 */

import { ANY_SERVICE, type ControlAction, type RemoteMcpSection } from './config.js';

const ALWAYS_DENIED = [/^excubitor(?:$|[-_.])/, /cloudflared/];

export type PolicyDecision = { allowed: true } | { allowed: false; reason: string };

export function isAlwaysDenied(code: string): boolean {
  return ALWAYS_DENIED.some((pattern) => pattern.test(code));
}

/** そのサービスに書かれた操作、無ければ "*" の操作。どちらも無ければ undefined。 */
function configuredActions(
  config: Pick<RemoteMcpSection, 'allowed_services'>,
  code: string,
): readonly ControlAction[] | undefined {
  return config.allowed_services[code] ?? config.allowed_services[ANY_SERVICE];
}

export function allowedActions(config: Pick<RemoteMcpSection, 'allowed_services'>, code: string): ControlAction[] {
  if (isAlwaysDenied(code)) return [];
  return [...(configuredActions(config, code) ?? [])];
}

export function decideControl(
  config: Pick<RemoteMcpSection, 'allowed_services'>,
  code: string,
  action: ControlAction,
): PolicyDecision {
  if (isAlwaysDenied(code)) return { allowed: false, reason: 'service_always_denied' };
  const actions = configuredActions(config, code);
  if (!actions) return { allowed: false, reason: 'service_not_in_allowlist' };
  if (!actions.includes(action)) return { allowed: false, reason: 'action_not_in_allowlist' };
  return { allowed: true };
}

export function decideSpawn(
  config: Pick<RemoteMcpSection, 'spawn'>,
  template: string,
  project: string,
): PolicyDecision {
  if (!config.spawn.templates.includes(template)) return { allowed: false, reason: 'template_not_in_allowlist' };
  if (!config.spawn.projects.includes(project)) return { allowed: false, reason: 'project_not_in_allowlist' };
  return { allowed: true };
}
