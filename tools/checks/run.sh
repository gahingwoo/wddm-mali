#!/usr/bin/env bash
#
# Every check that needs neither Windows nor a board.
#
#   tools/checks/run.sh             all of them, about a minute
#   tools/checks/run.sh inf script  those whose name has one of the words
#
# Needs bash, python3, make and gcc. The same script runs for every push and pull
# request (.github/workflows/quick-checks.yml).
#
# SPDX-License-Identifier: GPL-2.0-only
#
set -uo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/../.." || exit 1
export PYTHONDONTWRITEBYTECODE=1
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
WORDS=("$@")
names=() results=() times=() failed=0

run() {     # name, command...
    local name="$1" start result=ok w hit=0
    shift
    for w in ${WORDS[@]+"${WORDS[@]}"}; do [[ "$name" == *"$w"* ]] && hit=1; done
    [ "${#WORDS[@]}" -eq 0 ] || [ "$hit" = 1 ] || return 0
    start=$(date +%s%N)
    "$@" >"$OUT/log" 2>&1 || { result=FAIL; failed=1; }
    names+=("$name") results+=("$result")
    times+=("$(( ($(date +%s%N) - start) / 1000000 ))")
    echo "== $name: $result"
    if [ "$result" = FAIL ]; then
        tail -n 200 "$OUT/log"
        echo "   again: tools/checks/run.sh $name"
    else
        grep -E '^known:' "$OUT/log"
    fi
    return 0
}

both() { python3 "$1" --selftest && python3 "$@"; }

K="--known tools/checks/known.txt"
# shellcheck disable=SC2086
{
run inf-files   both tools/checks/inf.py $K drivers
run scripts     both tools/checks/scripts.py $K tools drivers
run interrupts  both tools/checks/isr.py $K --root MwInterruptRoutine drivers
run cert-dates  python3 tools/checks/cert.py
}
# Every host test there is. A new one is found by itself: tests/<name>-host
# with a Makefile that has a "run" target. Four need files from elsewhere,
# Arm's firmware or Mesa's sources: ci.yml and mesa.yml fetch those and run
# them.
for mk in tests/*-host/Makefile; do
    dir="$(dirname "$mk")"
    case "$dir" in
        tests/g610-host | tests/panthor-shim-host | tests/umd-lost-host | tests/sm5-host) continue ;;
    esac
    run "$(basename "$dir")" make -s -C "$dir" run
done

{
    echo
    echo "| test | result | seconds |"
    echo "| --- | --- | --- |"
    for i in "${!names[@]}"; do
        printf '| %s | %s | %d.%d |\n' "${names[$i]}" "${results[$i]}" "$((times[i] / 1000))" "$((times[i] % 1000 / 100))"
    done
} | tee -a "${GITHUB_STEP_SUMMARY:-/dev/null}"
[ "${#names[@]}" -gt 0 ] || { echo "no test of that name"; exit 1; }
exit "$failed"
