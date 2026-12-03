#!/bin/sh
# Run as root on QNX 8.0 from the directory containing the binaries.
# usage: sh guest_compare.sh <user> <profile with base_gen=1> <yaw_mdeg> <toff_us>
# Part 1 reviews and applies the given profile. Part 2 sends the same three inputs
# through a plain temporary-file-plus-rename publisher (lines "L|") and through
# /dev/calibswitch (lines "R|"). Every line is printed by the command shown above it.
set -eu
USER_NAME=${1:-qnxuser} PROFILE=$2 YAW=$3 TOFF=$4
W=cmp
rm -rf "$W"; mkdir "$W"
T=$(mktemp -d /tmp/calibcmp.XXXXXX)
D= L= S= P=
cleanup() {
    for p in "$D" "$L" "$S" "$P"; do
        if [ -n "$p" ]; then kill "$p" 2>/dev/null || :; wait "$p" 2>/dev/null || :; fi
    done
    rm -r "$T"
}
trap cleanup EXIT
wait_line() {
    for i in 1 2 3 4 5 6 7 8; do
        if grep -q "$1" "$2"; then return 0; fi
        sleep 1
    done
    cat "$2" >&2; echo "Missing log marker: $1" >&2; exit 1
}
side() {
    tag=$1 dir=$2; shift 2
    printf '%s| $ %s\n' "$tag" "$*"
    rc=0
    out=$(cd "$dir" && sh -c "$*" 2>&1) || rc=$?
    [ -z "$out" ] || printf '%s\n' "$out" | sed "s/^/$tag| /"
    printf '%s| exit=%d\n' "$tag" "$rc"
}
plain() { side L "$W" "$@"; }
device() { side R . "$@"; }

echo "==== CalibSwitch comparison on $(uname -sr); architecture $(uname -m) ===="
./calibswitchd -u "$USER_NAME" > "$T/daemon" 2>&1 &
D=$!
wait_line 'self-check: setuid(0)' "$T/daemon"
./ctrlloop profile 9000 10000 > "$T/loop" 2>&1 &
L=$!
wait_line 'gen=1 ' "$T/loop"

echo '==== PUBLIC KALIBR RESULT: REVIEW AND APPLY ===='
cat "$PROFILE"
set -x
./calibctl diff "$PROFILE"
./calibctl commit "$PROFILE"
set +x
wait_line "gen=2 yaw_mdeg=$YAW toff_us=$TOFF" "$T/loop"
grep 'gen=2 ' "$T/loop"

printf 'yaw_mdeg = 15000\ntoff_us = %s\n' "$TOFF" > "$W/range.prof"
printf 'yaw_mdeg = -380\ntoff_us = 2400\nbase_gen = 2\n' > "$W/runA.prof"
printf 'yaw_mdeg = -510\ntoff_us = 2700\nbase_gen = 2\n' > "$W/runB.prof"
printf 'yaw_mdeg = -300\ntoff_us = 2000\n' > "$W/runC.prof"
printf 'yaw_mdeg=%s toff_us=%s\n' "$YAW" "$TOFF" > "$W/calib.txt"

echo '==== INPUT 1: 15 DEGREE YAW ===='
plain "printf 'yaw_mdeg=15000 toff_us=$TOFF\n' > calib.tmp && mv calib.tmp calib.txt"
plain 'cat calib.txt'
device "./calibctl commit $W/range.prof"
device './calibctl get'

echo '==== INPUT 2: RUN A, THEN RUN B PREPARED BEFORE A ===='
plain "printf 'yaw_mdeg=-380 toff_us=2400\n' > calib.tmp && mv calib.tmp calib.txt"
plain "printf 'yaw_mdeg=-510 toff_us=2700\n' > calib.tmp && mv calib.tmp calib.txt"
plain 'cat calib.txt'
device "./calibctl commit $W/runA.prof"
device "./calibctl commit $W/runB.prof"
device './calibctl get'

echo '==== INPUT 3: WRITER KILLED BEFORE IT PUBLISHES ===='
( cd "$W" && exec sh -c "printf 'yaw_mdeg=-300 toff_us=2000\n' > calib.tmp.C; sleep 30; mv calib.tmp.C calib.txt" ) &
P=$!
./calibctl stage "$W/runC.prof" 30 > "$T/stage" 2>&1 &
S=$!
wait_line 'stage    ok:' "$T/stage"
sed 's/^/R| /' "$T/stage"
kill -9 "$P" "$S"
wait "$P" 2>/dev/null || :
wait "$S" 2>/dev/null || :
P= S=
echo 'L| writer killed (SIGKILL)'
echo 'R| writer killed (SIGKILL)'
wait_line 'discarded uncommitted stage' "$T/daemon"
plain 'ls'
plain 'cat calib.txt'
grep 'discarded uncommitted stage' "$T/daemon" | sed 's/^/R| /'
device './calibctl get'
tail -n 1 "$T/loop"
./calibctl status
echo '==== COMPARISON DONE ===='
