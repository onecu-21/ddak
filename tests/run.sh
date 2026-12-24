#!/bin/bash
# usage: tests/run.sh [vm|jit|now|aot]   runs every test in parallel
# jit: compiled in the background, as users have it. now: compiled as early as possible, so that the tests get to run it
cd "$(dirname "$0")"; MODE=${1:-jit}; export DDAK=${DDAK:-../build/ddak} MODE; T=$(mktemp -d); export T
[ -x "$DDAK" ] || { echo "$DDAK 가 없습니다. 먼저 빌드하세요"; exit 1; }
one() {
  f=$1; b=${f%.ddak}; n=${b//\//_}; in=/dev/null; [ -f $b.in ] && in=$b.in
  case $MODE in
    vm) timeout 60 $DDAK --no-jit $f <$in >$T/$n 2>&1;;
    now) DDAK_JIT=now timeout 60 $DDAK $f <$in >$T/$n 2>&1;;
    jit) timeout 60 $DDAK $f <$in >$T/$n 2>&1;;
    aot) timeout 100 $DDAK build $f -o $T/$n.exe >$T/$n 2>&1 && timeout 60 $T/$n.exe <$in >$T/$n 2>&1;;
  esac
  rc=$?
  # Noise from Qt's offscreen platform and Mesa, and a message that newer versions of curl changed
  sed -i "/propagateSizeHints/d; /libEGL warning/d; /qt.qpa.fonts/d; s/Couldn't connect to server/Could not connect to server/" $T/$n
  if [ -f $b.out ]; then [ $rc = 0 ] && diff $b.out $T/$n >$T/$n.diff && echo "ok $f" || { echo "FAIL $f (rc=$rc)"; head -20 $T/$n.diff 2>/dev/null || head -5 $T/$n; }
  else want=$(head -1 $f | cut -c4-); [ $rc = 1 ] && grep -qF -- "$want" $T/$n && echo "ok $f" || { echo "FAIL $f (rc=$rc)"; head -5 $T/$n; }; fi
}
export NO_AT_BRIDGE=1 QT_QPA_PLATFORM=${QT_QPA_PLATFORM:-offscreen}
export -f one
# SKIP: tests to leave out, as a regular expression
ls lang/*.ddak errors/*.ddak lib/*.ddak 2>/dev/null | grep -Ev "${SKIP:-^$}" | xargs -P 12 -I{} bash -c 'one {}' >$T/log
grep -v '^ok' $T/log; echo "$MODE: $(grep -c '^ok' $T/log) 통과, $(grep -c '^FAIL' $T/log) 실패"
grep -q '^FAIL' $T/log; r=$?; rm -rf $T; [ $r = 1 ]
