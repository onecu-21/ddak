#!/bin/bash
# usage: tools/package.sh <build directory>   makes dist/ddak-<os>-<cpu>.{tar.gz,zip} with every library it needs
set -euo pipefail
cd "$(dirname "$0")/.."
B=$1
case "$(uname -s)" in Linux) OS=linux;; Darwin) OS=macos;; *) OS=windows;; esac
case "${MSYSTEM_CARCH:-$(uname -m)}" in x86_64) CPU=x64;; *) CPU=arm64;; esac
NAME=ddak-$OS-$CPU; D=dist/$NAME
rm -rf "$D"; mkdir -p "$D/bin" "$D/lib/ddak"
cp -r examples README.md LICENSE "$D/"
cp "$B/libddakrt.a" "$D/lib/ddak/"
if [ -f "$B/libddak_clang.so" ]; then
  RES=$(sed -n 's/.*DDAK_CLANG_RESOURCE=\\*"\([^"\\]*\).*/\1/p' "$B/build.ninja" | head -1)
  mkdir "$D/lib/ddak/clang"; cp -rL "$RES/include" "$D/lib/ddak/clang/"
fi
case $OS in
linux)
  cp "$B/ddak" "$D/bin/"; cp "$B"/libddak_*.so "$D/lib/ddak/"
  # The C and C++ libraries stay those of the system. Qt and WebKitGTK do too: qt and webview need them installed.
  ldd "$B/ddak" "$B/libddak_clang.so" | awk '$2 == "=>" && $3 ~ /^\// {print $1, $3}' | sort -u |
    grep -Ev '^(libc|libm|libdl|libpthread|librt|libresolv|libstdc\+\+|libgcc_s)\.so' | while read -r n p; do cp -L "$p" "$D/lib/ddak/$n"; done
  chmod u+w "$D"/lib/ddak/*.so*
  for f in "$D"/lib/ddak/*.so*; do case $f in *libddak_qt*|*libddak_webview*) ;; *) patchelf --set-rpath '$ORIGIN' "$f";; esac; done
  patchelf --set-rpath '$ORIGIN/../lib/ddak' "$D/bin/ddak"
  strip "$D/bin/ddak" "$D"/lib/ddak/libddak_*.so
  tar -C dist -czf "dist/$NAME.tar.gz" "$NAME";;
macos)
  cp "$B/ddak" "$D/bin/"; cp "$B"/libddak_*.so "$D/lib/ddak/"
  X=(-x "$D/bin/ddak"); [ -f "$D/lib/ddak/libddak_clang.so" ] && X+=(-x "$D/lib/ddak/libddak_clang.so")
  L=$(brew --prefix llvm@19)/lib
  dylibbundler -of -b "${X[@]}" -d "$D/lib/ddak/" -p @rpath/ -s "$L" -s "$(brew --prefix)/lib" </dev/null
  install_name_tool -add_rpath @executable_path/../lib/ddak "$D/bin/ddak" 2>/dev/null || true
  codesign -f -s - "$D/bin/ddak" "$D"/lib/ddak/*.dylib "$D"/lib/ddak/*.so
  tar -C dist -czf "dist/$NAME.tar.gz" "$NAME";;
windows)
  cp "$B/ddak.exe" "$D/bin/"
  if [ -f "$B/libddak_qt.dll" ]; then
    cp "$B/libddak_qt.dll" "$B/libddakqt.a" "$D/lib/ddak/"
    for f in platforms/qwindows styles/qmodernwindowsstyle imageformats/qjpeg imageformats/qgif imageformats/qico; do
      p=$MINGW_PREFIX/share/qt6/plugins/$f.dll
      if [ -f "$p" ]; then mkdir -p "$D/lib/ddak/qt/${f%/*}"; cp "$p" "$D/lib/ddak/qt/${f%/*}/"; fi
    done
    [ -f "$D/lib/ddak/qt/platforms/qwindows.dll" ]
    strip "$D/lib/ddak/libddak_qt.dll"
  fi
  OBJDUMP=$(command -v objdump || command -v llvm-objdump); STRIP=$(command -v strip || command -v llvm-strip)
  # Every library they need, read from the files: ldd would load them, and hangs on the plugins
  todo=$(ls "$D"/bin/*.exe "$D"/lib/ddak/*.dll "$D"/lib/ddak/qt/*/*.dll 2>/dev/null || true)
  while [ -n "$todo" ]; do
    names=$(echo "$todo" | xargs "$OBJDUMP" -p | awk '/DLL Name:/ {print $3}' | sort -u); todo=
    for n in $names; do
      if [ -f "$MINGW_PREFIX/bin/$n" ] && [ ! -f "$D/bin/$n" ]; then cp "$MINGW_PREFIX/bin/$n" "$D/bin/"; todo="$todo$D/bin/$n
"; fi
    done
  done
  ls "$D/bin"
  "$STRIP" "$D/bin/ddak.exe"
  (cd dist && zip -qr "$NAME.zip" "$NAME");;
esac
du -sh "$D" dist/$NAME.*
