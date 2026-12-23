#!/bin/sh
# Installs Ddak for the current user on Linux or macOS:
#   curl -fsSL https://raw.githubusercontent.com/onecu-21/ddak/main/install.sh | sh
# Takes the ready-made program when there is one for this machine, and builds from source when there is not.
#   DDAK_VERSION=v0.1   this release (default: the latest; a build takes the main branch)
#   DDAK_HOME=dir       where to put it (default: ~/.local/share/ddak)
#   DDAK_BUILD=1        build even if there is a ready-made one
#   DDAK_SOURCE=dir     build from this copy of the source
#   DDAK_NO_PATH=1      leave the shell settings alone
# To uninstall, delete ~/.local/share/ddak and ~/.local/bin/ddak.
set -eu
repo=https://github.com/onecu-21/ddak

say() { printf '%s\n' "$*"; }
die() { printf '%s\n' "$*" >&2; exit 1; }
has() { command -v "$1" >/dev/null 2>&1; }

# get url file: 0 when it came, 1 when there is no such file. Anything else ends the script.
get() {
  code=$(curl -L --progress-bar -w '%{http_code}' "$1" -o "$2") || die "받지 못했습니다: $1"
  case $code in 200) return 0;; 404) return 1;; *) die "받지 못했습니다 (HTTP $code): $1";; esac
}
sha() { if has sha256sum; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -d' ' -f1; }

# Leaves the program in $new, or says why it has to be built and returns 1.
ready_made() {
  if [ -n "${DDAK_BUILD:-}${DDAK_SOURCE:-}" ]; then return 1; fi
  if [ -z "$cpu" ]; then say "이 CPU($machine)용으로 미리 만든 것이 없습니다."; return 1; fi
  if [ $os = linux ]; then
    libc=$(getconf GNU_LIBC_VERSION 2>/dev/null | cut -d' ' -f2) || libc=
    if ! printf '%s\n' "$libc" | awk -F. '{exit !($1 > 2 || ($1 == 2 && $2 >= 39))}'; then
      say "미리 만든 것은 glibc 2.39 이상에서 됩니다 (여기: ${libc:-glibc 아님})."; return 1
    fi
  fi
  name=ddak-$os-$cpu
  if [ -n "${DDAK_VERSION:-}" ]; then base=$repo/releases/download/$DDAK_VERSION; else base=$repo/releases/latest/download; fi
  say "받는 중: $base/$name.tar.gz"
  get "$base/$name.tar.gz" "$tmp/ddak.tar.gz" || { say "$os $cpu 용으로 미리 만든 것이 아직 없습니다."; return 1; }
  get "$base/SHA256SUMS" "$tmp/sums" 2>/dev/null || die "SHA256SUMS가 없습니다"
  [ "$(awk -v f="$name.tar.gz" '$2 == f {print $1}' "$tmp/sums")" = "$(sha "$tmp/ddak.tar.gz")" ] || die "받은 파일이 깨졌습니다. 다시 실행해 주세요"
  tar -C "$tmp" -xzf "$tmp/ddak.tar.gz"
  "$tmp/$name/bin/ddak" --version >/dev/null || { say "미리 만든 것이 여기서 실행되지 않습니다."; return 1; }
  new=$tmp/$name
}

as_root() {
  if [ "$(id -u)" = 0 ]; then "$@" </dev/null
  elif has sudo; then say "필요한 패키지를 설치합니다 (sudo): $*"; sudo "$@" </dev/null
  else die "관리자 권한으로 이것을 실행한 뒤 다시 해 주세요: $*"; fi
}

packages() {
  no_llvm="LLVM 19 이상이 이 배포판의 저장소에 없어서 빌드할 수 없습니다. 배포판을 올리거나 https://apt.llvm.org 를 참고해 LLVM 19를 설치하고 다시 해 주세요."
  if [ $os = macos ]; then
    has brew || die "빌드하려면 Homebrew가 필요합니다: https://brew.sh"
    for p in cmake ninja pkgconf llvm@19 bdw-gc gmp openssl@3; do brew list --versions "$p" >/dev/null 2>&1 || brew install "$p" </dev/null; done
  elif has apt-get; then
    set -- cmake ninja-build pkg-config g++ libgc-dev libgmp-dev libcurl4-openssl-dev libssl-dev libsqlite3-dev
    have_llvm() { apt-cache policy "llvm-$1-dev" 2>/dev/null | grep -q 'Candidate: [^(]'; }
    if ! have_llvm 19; then as_root apt-get update; fi
    v=; for n in 19 20 21 22 23; do if have_llvm $n; then v=$n; break; fi; done
    [ -n "$v" ] || die "$no_llvm"
    set -- "$@" "llvm-$v-dev"
    if [ $v = 19 ]; then set -- "$@" clang-19 libclang-19-dev; fi
    if ! dpkg -s "$@" >/dev/null 2>&1; then as_root env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends "$@"; fi
  elif has dnf; then
    set -- cmake ninja-build pkgconf-pkg-config gcc-c++ gc-devel gmp-devel libcurl-devel openssl-devel sqlite-devel tar gzip
    if dnf -q list llvm19-devel >/dev/null 2>&1; then set -- "$@" llvm19-devel clang19-devel clang19; else set -- "$@" llvm-devel; fi
    rpm -q "$@" >/dev/null 2>&1 || as_root dnf install -y "$@"
  elif has pacman; then
    set -- cmake ninja pkgconf gcc gc gmp curl openssl sqlite
    if pacman -Si llvm19 >/dev/null 2>&1; then set -- "$@" llvm19 clang19; else set -- "$@" llvm; fi
    pacman -Q "$@" >/dev/null 2>&1 || as_root pacman -S --needed --noconfirm "$@"
  elif has apk; then
    set -- cmake samurai pkgconf g++ gc-dev gmp-dev curl-dev openssl-dev sqlite-dev
    v=; for n in 19 20 21 22 23; do if [ -n "$(apk search -x "llvm$n-dev" 2>/dev/null)" ]; then v=$n; break; fi; done
    [ -n "$v" ] || die "$no_llvm"
    set -- "$@" "llvm$v-dev" "llvm$v-static" "llvm$v-gtest"
    if [ $v = 19 ]; then set -- "$@" clang19 clang19-dev; fi
    as_root apk add "$@"
  elif has zypper; then
    set -- cmake ninja pkgconf-pkg-config gcc-c++ gc-devel gmp-devel libcurl-devel libopenssl-devel sqlite3-devel llvm19-devel clang19-devel clang19
    rpm -q "$@" >/dev/null 2>&1 || as_root zypper --non-interactive install "$@"
  else
    say "모르는 배포판이라 패키지는 설치하지 않습니다. cmake, ninja, C++ 컴파일러, LLVM 19, bdw-gc, gmp, curl, openssl, sqlite가 있어야 합니다."
  fi
}

# The directory of LLVMConfig.cmake. C/C++ import needs exactly 19; the rest works with later ones.
llvm_dir() {
  if [ $os = macos ]; then say "$(brew --prefix llvm@19)/lib/cmake/llvm"; return; fi
  for v in 19 20 21 22 23; do
    for d in /usr/lib/llvm-$v/lib/cmake/llvm /usr/lib/llvm$v/lib/cmake/llvm /usr/lib64/llvm$v/lib64/cmake/llvm /usr/lib64/llvm$v/lib/cmake/llvm; do
      if [ -f "$d/LLVMConfig.cmake" ]; then say "$d"; return; fi
    done
  done
  for d in /usr/lib64/cmake/llvm /usr/lib/cmake/llvm /usr/local/lib/cmake/llvm; do if [ -f "$d/LLVMConfig.cmake" ]; then say "$d"; return; fi; done
}

build() {
  if [ "$(getconf LONG_BIT 2>/dev/null || echo 64)" != 64 ]; then die "Ddak은 64비트에서만 됩니다"; fi
  say "소스에서 빌드합니다. 몇 분 걸립니다."
  packages
  src=${DDAK_SOURCE:-}
  if [ -z "$src" ]; then
    ref=${DDAK_VERSION:-main}
    get "$repo/archive/$ref.tar.gz" "$tmp/src.tar.gz" || die "$ref 라는 버전이 없습니다"
    mkdir "$tmp/src"; tar -C "$tmp/src" --strip-components=1 -xzf "$tmp/src.tar.gz"; src=$tmp/src
  fi
  # A compiler can take over 1 GB, so small machines get fewer at a time.
  if [ $os = macos ]; then n=$(sysctl -n hw.ncpu); gb=$(($(sysctl -n hw.memsize) / 1073741824))
  else n=$(getconf _NPROCESSORS_ONLN); gb=$(awk '/^MemAvailable/ {print int($2 / 1048576)}' /proc/meminfo); fi
  jobs=$((gb * 2 / 3)); if [ $jobs -gt "$n" ]; then jobs=$n; fi; if [ $jobs -lt 1 ]; then jobs=1; fi
  dir=$(llvm_dir)
  case $dir in ''|*19*) ;; *) say "LLVM 19가 없어서 C/C++ 헤더 import는 빠집니다.";; esac
  cmake -S "$src" -B "$tmp/build" -G Ninja -DDDAK_LLVM_VERSION= ${dir:+"-DLLVM_DIR=$dir"} -DCMAKE_INSTALL_LIBDIR=lib >"$tmp/log" 2>&1 || { tail -n 30 "$tmp/log" >&2; die "빌드 준비에 실패했습니다"; }
  cmake --build "$tmp/build" -j $jobs || die "빌드에 실패했습니다"
  cmake --install "$tmp/build" --prefix "$tmp/new" >/dev/null
  "$tmp/new/bin/ddak" --version >/dev/null || die "빌드했지만 실행되지 않습니다"
  new=$tmp/new
}

# Adds ~/.local/bin to PATH in the files that the user's shell reads, once.
add_path() {
  case ":$PATH:" in *":$bin:"*) return;; esac
  [ -z "${DDAK_NO_PATH:-}" ] || { say "PATH에 $bin 을 추가하세요."; return; }
  # shellcheck disable=SC2016
  line='case ":$PATH:" in *":$HOME/.local/bin:"*) ;; *) export PATH="$HOME/.local/bin:$PATH";; esac  # ddak'
  shell=$(basename "${SHELL:-sh}")
  login=$HOME/.profile
  case $shell in
    fish) files=${XDG_CONFIG_HOME:-$HOME/.config}/fish/conf.d/ddak.fish
          # shellcheck disable=SC2016
          line='contains -- "$HOME/.local/bin" $PATH; or set -gx PATH "$HOME/.local/bin" $PATH  # ddak';;
    zsh) files=${ZDOTDIR:-$HOME}/.zshrc;;
    bash) for f in "$HOME/.bash_login" "$HOME/.bash_profile"; do if [ -f "$f" ]; then login=$f; fi; done
          files="$HOME/.bashrc
$login";;
    *) files=$login;;
  esac
  printf '%s\n' "$files" | while IFS= read -r f; do
    if grep -q '# ddak$' "$f" 2>/dev/null; then continue; fi
    mkdir -p "$(dirname "$f")"
    printf '\n%s\n' "$line" >>"$f" && say "PATH 등록: $f"
  done
  say "새 터미널을 열면 ddak을 쓸 수 있습니다. 지금 이 터미널에서 쓰려면:"
  if [ "$shell" = fish ]; then say "  set -gx PATH $bin \$PATH"; else say "  export PATH=\"$bin:\$PATH\""; fi
}

main() {
  case "$(uname -s)" in Linux) os=linux;; Darwin) os=macos;; *) die "Linux와 macOS용입니다. Windows에서는: powershell -c \"irm https://raw.githubusercontent.com/onecu-21/ddak/main/install.ps1 | iex\"";; esac
  machine=$(uname -m)
  if [ $os = macos ] && [ "$(sysctl -n hw.optional.arm64 2>/dev/null)" = 1 ]; then machine=arm64; fi  # a shell under Rosetta
  case $machine in x86_64|amd64) cpu=x64;; arm64|aarch64) cpu=arm64;; riscv*) die "RISC-V는 지원하지 않습니다.";; *) cpu=;; esac
  has curl || die "curl이 필요합니다"
  home=${DDAK_HOME:-$HOME/.local/share/ddak}; bin=$HOME/.local/bin
  if [ -e "$home" ] && [ ! -f "$home/lib/ddak/libddakrt.a" ]; then die "$home 에 다른 파일이 있어 멈춥니다. DDAK_HOME으로 다른 폴더를 고르세요"; fi
  tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
  new=
  if ! ready_made; then build; fi  # not ||: that would switch set -e off inside build
  mkdir -p "$(dirname "$home")" "$bin"
  rm -rf "$home"; mv "$new" "$home"
  ln -sf "$home/bin/ddak" "$bin/ddak"
  say "설치했습니다: $("$bin/ddak" --version) ($home)"
  add_path
}
main  # last, so that a download cut short does nothing
