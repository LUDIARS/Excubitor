#!/bin/bash
# クラウドのセッションの中で、台帳の試行を 1 件だけ始める (native/deploy/cloud-session/README.md)。
#   bash cc-run/run.sh <attemptId> <ledgerEpoch>
# ランナーが終わるまで戻らない。終了コードはランナーの物 (5 と 6 は、始める前にここで止めた)。
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
home=${CC_RUN_HOME:-/tmp/cc-run}
stop() { echo "cc-run: $2" >&2; exit "$1"; }

[ $# -eq 2 ] || stop 5 'usage: run.sh <attemptId> <ledgerEpoch>'
for word in "$@"; do
	# 台帳の番号に使う字だけ。JSON にそのまま入れてよい
	[[ ${#word} -le 200 && $word =~ ^[A-Za-z0-9._:/@-]+$ ]] || stop 5 'the numbers have another form'
done
(cd "$here" && sha256sum --check --strict --quiet SHA256SUMS) || stop 6 'the kit is not the one that was made'
if ldd "$here"/bin/* | grep -q 'not found'; then stop 6 'this machine lacks a library that the kit needs'; fi
repository=$(git -C "$here" rev-parse --show-toplevel) || stop 6 'the kit is not in a git clone'
# 1 台で 1 件だけ。前の仕事の頼みや答えと混ぜない
mkdir "$home" 2>/dev/null || stop 6 "$home is there already"
chmod 700 "$home"
REPOSITORY=$repository KIT=$here WORK=$home python3 -I - > "$home/runner.json" <<'PY'
import json, os
kit, work = os.environ['KIT'], os.environ['WORK']
print(json.dumps({
    'runBranch': {'repository': os.environ['REPOSITORY']}, 'logDir': f'{work}/log',
    'products': [{
        'service': 'claude-cloud', 'operation': 'answer', 'profile': 'cpu', 'executable': f'{kit}/bin/excubitor-session-task', 'cwd': work,
        'args': ['--dir', f'{work}/task', '--out', '{filesDir}', '--task-file', '{inputFile.task}', '--item', '{input.item?}', '--previous', '{input.previous?}', '--repository', os.environ['REPOSITORY']],
        'filesDir': f'{work}/files', 'inputDir': f'{work}/input', 'describe': {'claude': 'session'},
    }],
}))
PY
printf '{"schemaVersion":1,"attemptId":"%s","ledgerEpoch":"%s","service":"claude-cloud","operation":"answer","profile":"cpu","target":"%s"}\n' "$1" "$2" "$(cat "$here/target")" \
	| "$here/bin/excubitor-session-runner" --config "$home/runner.json"
