#!/bin/sh
# After install.sh: does what it installed work? Run from anywhere; the source is next to this file.
set -eu
same() { [ "$(cat "$1"; echo x)" = "$(cat "$2"; echo x)" ]; }  # cmp is not everywhere
src=$(cd "$(dirname "$0")/.." && pwd); D=$HOME/.local/bin/ddak; t=$(mktemp -d)
"$D" --version; "$D" "$src/examples/hello.ddak"
n=0
for f in math number numberdec go cpp stl bigint pick; do
  if [ $f = cpp ] && ! ls "$HOME"/.local/share/ddak/lib/ddak/libddak_clang.* >/dev/null 2>&1; then echo "cpp: 없음"; continue; fi
  in=/dev/null; if [ -f "$src/tests/lang/$f.in" ]; then in=$src/tests/lang/$f.in; fi
  for o in --no-jit ''; do
    "$D" $o "$src/tests/lang/$f.ddak" <"$in" >"$t/out" 2>&1 || { cat "$t/out"; echo "FAIL $f $o"; exit 1; }
    same "$t/out" "$src/tests/lang/$f.out" || { echo "FAIL $f $o"; exit 1; }
  done
  n=$((n + 1))
done
"$D" build "$src/tests/lang/math.ddak" -o "$t/math" && "$t/math" >"$t/out" && same "$t/out" "$src/tests/lang/math.out"
echo "$n개 통과, 네이티브 빌드도 통과"; rm -rf "$t"
