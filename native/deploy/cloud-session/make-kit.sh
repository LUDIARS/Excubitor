#!/bin/bash
# クラウドに置く 1 組を作る (native/deploy/cloud-session/README.md)。Ubuntu 24.04 の x86_64 で動かす。何も送らず、どこにも置かない。
#   bash native/deploy/cloud-session/make-kit.sh --build <組み立てたフォルダ> --out <新しいフォルダ> [--target <起動先の名前>]
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
build= out= target=claude-cloud-b
while [ $# -gt 1 ]; do
	case $1 in --build) build=$2 ;; --out) out=$2 ;; --target) target=$2 ;; *) break ;; esac
	shift 2
done
[ $# -eq 0 ] && [ -n "$build" ] && [ -n "$out" ] || { echo 'usage: make-kit.sh --build <folder> --out <new folder> [--target <id>]' >&2; exit 2; }
[[ $target =~ ^[A-Za-z0-9._-]{1,64}$ ]] || { echo 'make-kit: the target has another form' >&2; exit 2; }
[ "$(uname -m)" = x86_64 ] && . /etc/os-release && [ "$ID $VERSION_ID" = 'ubuntu 24.04' ] || { echo 'make-kit: cloud sessions run Ubuntu 24.04 on x86_64; build it there' >&2; exit 1; }
mkdir "$out"
mkdir -p "$out/cc-run/bin" "$out/register"
for name in excubitor-session-runner excubitor-session-task; do
	strip -o "$out/cc-run/bin/$name" "$build/$name"
	chmod 755 "$out/cc-run/bin/$name"
done
install -m 755 "$here/run.sh" "$out/cc-run/run.sh"
printf '%s\n' "$target" > "$out/cc-run/target"
# CLI から始める時は、頼みの文が番号だけを言い、することはこのファイルを読む。中身はルーティンに保存する文と同じ
{ echo '試行の番号と世代は、頼みの文に書いてある。'; echo; sed -n '/^1\. /,$p' "$here/prompt.md"; } > "$out/cc-run/steps.md"
(cd "$out/cc-run" && sha256sum bin/excubitor-session-runner bin/excubitor-session-task run.sh steps.md target > SHA256SUMS)
cp "$here/prompt.md" "$out/prompt.md"
# 台帳に登録する形。上限と時間は、登録する人が決めてよい
SHA=$(cd "$out/cc-run" && sha256sum bin/excubitor-session-task | cut -d' ' -f1) TARGET=$target OUT=$out python3 -I - <<'PY'
import hashlib, json, os
sha = os.environ['SHA']
operation = {
    'service': 'claude-cloud', 'operation': 'answer', 'kind': 'one-shot', 'profiles': ['cpu'], 'targets': [os.environ['TARGET']],
    'inputKeys': ['task', 'item', 'previous'], 'textKeys': ['task'], 'requires': {'executableSha256': sha, 'claude': 'session'},
    'timeLimitSec': 3600, 'cleanupSec': 60, 'automatic': True, 'effects': [],
    'eligibility': {'repositoryBytes': 10_000_000, 'standardEnvironment': True, 'largeDependencyClone': False, 'heavyWork': True, 'needsLlm': True, 'capture': False},
}
form = {
    'schemaVersion': 1, 'id': 'claude-cloud-answer', 'name': 'クラウドの Claude に答えさせる', 'version': sha[:12],
    'definitionHash': hashlib.sha256(json.dumps(operation, sort_keys=True).encode()).hexdigest(), 'contract': 'personal', 'ownerWork': True,
    'operations': [operation], 'limits': {'maxConcurrent': 1, 'maxPerDay': 5, 'maxConsecutiveFailures': 2},
}
with open(os.path.join(os.environ['OUT'], 'register', 'workflow.json'), 'w', encoding='utf-8') as file:
    json.dump(form, file, ensure_ascii=False, indent=2)
    file.write('\n')
PY
echo "made: $out"
