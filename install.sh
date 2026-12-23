#!/bin/sh
# Installs Ddak for the current user on Linux or macOS:
#   curl -fsSL https://raw.githubusercontent.com/onecu-21/ddak/main/install.sh | sh
# DDAK_VERSION=v0.1 picks a release, DDAK_HOME another directory. To uninstall, delete ~/.local/share/ddak and ~/.local/bin/ddak.
set -eu
case "$(uname -s)" in Linux) os=linux;; Darwin) echo "macOS 버전은 아직 릴리스되지 않았습니다. 소스에서 빌드하세요: https://github.com/onecu-21/ddak" >&2; exit 1;; *) echo "이 스크립트는 Linux용입니다. Windows는 설치 파일을 받으세요: https://github.com/onecu-21/ddak/releases" >&2; exit 1;; esac
case "$(uname -m)" in x86_64|amd64) cpu=x64;; arm64|aarch64) cpu=arm64;; *) echo "지원하지 않는 CPU입니다: $(uname -m)" >&2; exit 1;; esac
if [ "$os$cpu" = macosx64 ]; then echo "Intel Mac용은 아직 없습니다. 소스에서 빌드하세요" >&2; exit 1; fi
name=ddak-$os-$cpu
home=${DDAK_HOME:-$HOME/.local/share/ddak}
if [ -n "${DDAK_VERSION:-}" ]; then url=https://github.com/onecu-21/ddak/releases/download/$DDAK_VERSION/$name.tar.gz
else url=https://github.com/onecu-21/ddak/releases/latest/download/$name.tar.gz; fi
if [ -e "$home" ] && [ ! -f "$home/lib/ddak/libddakrt.a" ]; then echo "$home 에 다른 파일이 있어 멈춥니다. DDAK_HOME으로 다른 폴더를 고르세요" >&2; exit 1; fi
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
echo "받는 중: $url"
curl -fL --progress-bar "$url" -o "$tmp/ddak.tar.gz"
tar -C "$tmp" -xzf "$tmp/ddak.tar.gz"
"$tmp/$name/bin/ddak" --version >/dev/null
mkdir -p "$(dirname "$home")" "$HOME/.local/bin"
rm -rf "$home"; mv "$tmp/$name" "$home"
ln -sf "$home/bin/ddak" "$HOME/.local/bin/ddak"
echo "설치했습니다: $("$HOME/.local/bin/ddak" --version)"
case ":$PATH:" in *":$HOME/.local/bin:"*) ;; *) echo "PATH에 ~/.local/bin 을 추가하세요: export PATH=\"\$HOME/.local/bin:\$PATH\"";; esac
