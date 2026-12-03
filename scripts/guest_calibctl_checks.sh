#!/bin/sh
# calibctl input/exit-code checks on the QNX guest (daemon must be running).
# Expected exits: 0 ok, 1 usage/I-O, 3 out of range, 4 stale, 5 bad profile.
T=$(mktemp -d /tmp/calibchk.XXXXXX) || exit 1
P=
cleanup() {
    if [ -n "$P" ]; then kill "$P" 2>/dev/null || :; wait "$P" 2>/dev/null || :; fi
    rm -r "$T"
}
trap cleanup EXIT
failed=0
run() {
    exp=$1; shift
    out=$("$@" 2>&1); rc=$?
    result=PASS
    if [ "$rc" -ne "$exp" ]; then result=FAIL; failed=1; fi
    echo "$result exit=$rc want=$exp :: $*"
    echo "$out" | sed 's/^/      /'
}
snapshot_check() {
    ./calibtest hold 3 > "$T/hold" 2>&1 &
    holder=$!
    for i in 1 2 3; do
        grep -q 'first read' "$T/hold" && break
        sleep 1
    done
    grep -q 'first read' "$T/hold" || return 1
    ./calibctl commit "$T/edge_ok.prof" || return 1
    ./calibctl commit "$T/edge_ok.prof" || return 1
    ./calibctl commit "$T/edge_ok.prof" || return 1
    wait "$holder" || return 1
    cat "$T/hold"
    awk '
        NR==1 { split($0, a, "gen="); first=a[2]; generation=first+0 }
        NR==2 { split($0, a, "gen="); retained=a[2] }
        NR==3 { split($0, a, "gen="); fresh=a[2] }
        END { if (NR!=3 || first!=retained || fresh+0!=generation+3) exit 1 }
    ' "$T/hold"
}
printf 'yaw_mdeg = 100\n' > $T/missing_toff.prof
printf 'yaw_mdeg = 1x0\ntoff_us = 0\n' > $T/not_int.prof
printf 'yaw = 100\ntoff_us = 0\n' > $T/unknown_key.prof
printf 'yaw_mdeg = 0\ntoff_us = 100001\n' > $T/toff_high.prof
printf 'yaw_mdeg = 10000\ntoff_us = -100000\n' > $T/edge_ok.prof
printf 'yaw_mdeg = 0\ntoff_us = 0\nbase_gen = 999999\n' > $T/future_base.prof
run 1 ./calibctl
run 1 ./calibctl frobnicate
run 5 ./calibctl diff $T/nonexistent.prof
run 5 ./calibctl commit $T/missing_toff.prof
run 5 ./calibctl commit $T/not_int.prof
run 5 ./calibctl commit $T/unknown_key.prof
run 3 ./calibctl commit $T/toff_high.prof
run 0 ./calibctl commit $T/edge_ok.prof
run 4 ./calibctl commit "$T/future_base.prof"
printf 'yaw_mdeg = -2147483648\ntoff_us = 2147483647\n' > "$T/extreme.prof"
run 3 ./calibctl diff "$T/extreme.prof"
run 0 snapshot_check
slay -f calibswitchd >/dev/null 2>&1; sleep 1
run 1 ./calibctl status
run 1 ./calibswitchd -u root
./calibswitchd -g root > "$T/restricted" 2>&1 &
P=$!
for i in 1 2 3 4 5; do
    ./calibctl get >/dev/null 2>&1 && break
    sleep 1
done
run 0 sudo -n -u qnxuser ./calibctl get
deny_write() {
    out=$(sudo -n -u qnxuser ./calibctl commit examples/cam0_imu_run1.prof 2>&1)
    rc=$?
    printf '%s\n' "$out"
    [ "$rc" -eq 1 ] && printf '%s\n' "$out" | grep -qi 'permission denied'
}
run 0 deny_write
exit "$failed"
