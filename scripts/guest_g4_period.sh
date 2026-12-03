#!/bin/sh
# Run on the QNX 8.0 guest as root. Control-loop timer period with and without
# calibration commits in flight. Meant for a QEMU boot with -icount (virtual
# clock tied to instruction count), so it is emulated time, not a real-time bound.
# usage: sh guest_g4_period.sh [ticks] [period_us]
TICKS=${1:-3000}; PERIOD=${2:-2000}
echo "==== G4 period under commits on $(uname -a) ticks=$TICKS period_us=$PERIOD ===="
slay -f calibswitchd >/dev/null 2>&1; sleep 1
./calibswitchd -q -u qnxuser &
sleep 2
for M in calibswitch notify baseline; do
  [ $M = baseline ] && ./calibtest init baseline
  echo "---- $M idle: no writer"
  ./ctrlloop $M $TICKS $PERIOD 30
  echo "---- $M busy: writer 200 updates every 20 ms"
  W=calibswitch; [ $M = baseline ] && W=baseline
  ./calibtest writer $W 200 20000 0 &
  P=$!
  ./ctrlloop $M $TICKS $PERIOD 30
  wait $P
done
echo "==== end period ===="
