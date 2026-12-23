#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
test "$(id -u)" -eq 0 || { echo 'Run as root in the test VM'; exit 2; }
test "$(nproc)" -ge 2
test ! -d /sys/module/sbpipe || { echo 'sbpipe already loaded'; exit 2; }
out=$(mktemp -d "${LOG_DIR:-.}/run-XXXXXXXX")
exec > >(tee "$out/tests.log") 2>&1
echo "Evidence: $out"
uname -a
nproc
cat /etc/os-release
dmesg --follow-new --color=never > "$out/dmesg-test.log" &
watcher=$!
owned=0
finish() {
    status=$?
    trap - EXIT
    if (( owned )) && test -d /sys/module/sbpipe; then rmmod sbpipe || status=1; fi
    sleep 1
    kill -0 "$watcher" || status=1
    kill "$watcher" 2>/dev/null || :
    wait "$watcher" || :
    dmesg --color=never > "$out/dmesg-full.log" || status=1
    if grep -Ei 'Oops:|BUG:|WARNING:|kernel panic' "$out/dmesg-test.log"; then status=1; fi
    echo "SUITE EXIT $status"
    exit "$status"
}
trap finish EXIT
load() {
    insmod "${module:-./sbpipe.ko}" "$@"
    owned=1
    for i in {1..50}; do
        [[ -c /dev/sbpipe0 && -c /dev/sbpipe1 ]] && return
        sleep 0.1
    done
    return 1
}
load
test "$(cat /sys/module/sbpipe/parameters/capacity)" = 4096
test "$(stat -c %t /dev/sbpipe0)" = "$(stat -c %t /dev/sbpipe1)"
test "$(stat -c %T /dev/sbpipe0)" != "$(stat -c %T /dev/sbpipe1)"
./tests/functional default-capacity
exec 3<>/dev/sbpipe0
if rmmod sbpipe; then echo 'FAIL module not pinned'; exit 1; fi
exec 3>&-
rmmod sbpipe
test ! -e /sys/class/sbpipe
test ! -e /dev/sbpipe0
test ! -e /dev/sbpipe1
echo 'PASS default capacity, nodes, module lifetime'
load capacity=128
timeout -k 2 40 ./tests/functional
rmmod sbpipe
load
timeout -k 2 150 ./tests/stress
rmmod sbpipe

module=./tests/control/sbpipe.ko
load capacity=128
rc=0
timeout -k 2 15 ./tests/functional wake-read > "$out/control.log" 2>&1 || rc=$?
cat "$out/control.log"
test "$rc" = 1 && grep -Fxq 'FAIL blocking reader returned EIO after wake' "$out/control.log" || {
    echo 'FAIL suite did not identify expected regression'; exit 1;
}
rmmod sbpipe
sleep 1
grep -Fq 'sbpipe: read guard: mutex acquisition missing after wake' "$out/dmesg-test.log" || {
    echo 'FAIL missing kernel evidence of omitted acquisition'; exit 1;
}
echo 'PASS T15: omitted read mutex detected in test and kernel log'
