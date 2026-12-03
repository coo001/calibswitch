#!/bin/sh
# Run as root on QNX 8.0 from the directory containing the binaries and examples/.
# Optional second argument: a profile with the synthetic run1 values and base_gen=1.
set -eu
PROFILE=${2:-examples/cam0_imu_run1.prof}
T=$(mktemp -d /tmp/calibdemo.XXXXXX)
D= L= W= S=
cleanup() {
    for p in "$D" "$L" "$W" "$S"; do
        if [ -n "$p" ]; then kill "$p" 2>/dev/null || :; wait "$p" 2>/dev/null || :; fi
    done
    rm -r "$T"
}
trap cleanup EXIT
expect() {
    expected=$1; shift
    rc=0
    "$@" || rc=$?
    [ "$rc" -eq "$expected" ]
}
wait_line() {
    pattern=$1 file=$2
    for i in 1 2 3 4 5; do
        if grep -q "$pattern" "$file"; then return 0; fi
        sleep 1
    done
    cat "$file" >&2
    echo "Missing log marker: $pattern" >&2
    exit 1
}
apply() {
    gen=$1 yaw=$2 offset=$3
    wait_line "gen=$gen yaw_mdeg=$yaw toff_us=$offset" "$T/loop"
    grep "gen=$gen " "$T/loop"
    awk -v gen="$gen" -v period_ns=10000000 '
        function value(key,     i, parts) {
            for (i=1; i<=NF; i++) {
                split($i, parts, "=")
                if (parts[1] == key) return parts[2]+0
            }
            return 0
        }
        /commit: now/ && value("gen") == gen { published=value("published_ns") }
        /applied tick=/ && value("gen") == gen { applied=value("applied_ns") }
        END {
            if (!published || applied < published) exit 1
            periods=(applied-published)/period_ns
            printf("[latency] gen=%d publish_to_apply_ms=%.3f nominal_tick_periods=%.3f (guest clock)\n", gen, (applied-published)/1e6, periods)
        }
    ' "$T/daemon" "$T/loop"
}
hold_pair() {
    wanted="gen=$1 yaw_mdeg=$2 toff_us=$3"
    sleep 1
    output=$(./calibctl get)
    case "$output" in
        *"gen=$1 yaw_mdeg=$2 "*"toff_us=$3 "*) ;;
        *) printf '%s\n' "$output" >&2; exit 1 ;;
    esac
    tail -n 1 "$T/loop" | grep "$wanted"
    printf '[retained] %s\n' "$wanted"
}

echo "==== CalibSwitch operator demo on $(uname -sr); architecture $(uname -m) ===="
./calibswitchd -u "${1:-qnxuser}" > "$T/daemon" 2>&1 &
D=$!
wait_line 'self-check: setuid(0)' "$T/daemon"
cat "$T/daemon"
./calibctl status
./ctrlloop profile 3000 10000 > "$T/loop" 2>&1 &
L=$!
./calibctl watch > "$T/watch" 2>&1 &
W=$!
wait_line 'gen=1 ' "$T/loop"
wait_line 'gen=1 ' "$T/watch"

echo '==== PREVIEW AND APPLY ===='
set -x
./calibctl diff "$PROFILE"
./calibctl commit "$PROFILE"
set +x
apply 2 -1240 5600

echo '==== RANGE REFUSAL ===='
expect 3 ./calibctl commit examples/cam0_imu_bad_yaw.prof
hold_pair 2 -1240 5600
echo '==== PLAIN RENAME WITH SAME 15 DEGREE INPUT ===='
printf 'yaw_mdeg=15000 toff_us=5600\n' > "$T/calib.txt.tmp"
mv "$T/calib.txt.tmp" "$T/calib.txt"
printf 'rename exit=0; final file: %s\n' "$(cat "$T/calib.txt")"


echo '==== STALE REFUSAL ===='
printf 'yaw_mdeg = -1100\ntoff_us = 5200\nbase_gen = 2\n' > "$T/runA.prof"
printf 'yaw_mdeg = -1450\ntoff_us = 6100\nbase_gen = 2\n' > "$T/runB.prof"
./calibctl commit "$T/runA.prof"
apply 3 -1100 5200
expect 4 ./calibctl commit "$T/runB.prof"
hold_pair 3 -1100 5200
echo 'This plain rename demo has no generation check:'
printf 'yaw_mdeg=-1100 toff_us=5200\n' > "$T/calib.txt.A"
mv "$T/calib.txt.A" "$T/calib.txt"
printf 'yaw_mdeg=-1450 toff_us=6100\n' > "$T/calib.txt.B"
mv "$T/calib.txt.B" "$T/calib.txt"
printf 'Both renames succeeded. Final file: %s\n' "$(cat "$T/calib.txt")"

echo '==== WRITER KILLED DURING STAGE ===='
printf 'yaw_mdeg = -900\ntoff_us = 4000\n' > "$T/runC.prof"
./calibctl stage "$T/runC.prof" 30 > "$T/stage" 2>&1 &
S=$!
wait_line 'stage    ok:' "$T/stage"
cat "$T/stage"
kill -9 "$S"
wait "$S" 2>/dev/null || :
S=
wait_line 'discarded uncommitted stage' "$T/daemon"
grep 'discarded uncommitted stage' "$T/daemon"
hold_pair 3 -1100 5200

echo '==== NEXT VALID PROFILE ===='
printf 'yaw_mdeg = -1180\ntoff_us = 5450\n' > "$T/runD.prof"
./calibctl commit "$T/runD.prof"
apply 4 -1180 5450
wait_line 'gen=4 ' "$T/watch"
cat "$T/watch"
./calibctl status
echo '==== OPERATOR DEMO PASS ===='
