#!/usr/bin/env bash
# Install win-clip-history-lvgl: optionally install distro build dependencies,
# fetch LVGL, build with CMake, install binary + desktop entry + autostart.
#
# This is the LVGL/C recreation alongside the Rust+Slint original in
# ../win-clip-history. It does NOT touch any existing Super+V binding
# (xfconf/gsettings) — bind `win-clip-history-lvgl --toggle` yourself if
# you want this edition on Super+V instead of the Rust app.
#
# Usage:
#   ./install.sh                  build + install everything
#   ./install.sh --install-deps   also install build/runtime deps (apt/dnf/pacman/zypper)
#   ./install.sh --no-build       reuse existing build/win-clip-history-lvgl
#   NO_AUTOSTART=1 ./install.sh   skip autostart entry
set -euo pipefail
cd "$(dirname "$0")"

INSTALL_DEPS=0
NO_BUILD=0
for arg in "$@"; do
  [[ "$arg" == "--install-deps" ]] && INSTALL_DEPS=1
  [[ "$arg" == "--no-build" ]] && NO_BUILD=1
done

install_build_deps() {
  local id="" id_like=""
  if [[ -r /etc/os-release ]]; then
    . /etc/os-release
    id="${ID:-}"; id_like="${ID_LIKE:-}"
  fi
  local sudo=""
  if [[ "$EUID" -ne 0 ]] && command -v sudo >/dev/null 2>&1; then sudo="sudo"; fi
  case "$id $id_like" in
    *ubuntu*|*debian*|*linuxmint*|*pop*|*elementary*|*zorin*|*kali*|*raspbian*)
      echo "==> installing build dependencies with apt (Debian/Ubuntu family)"
      $sudo apt-get update
      $sudo apt-get install -y \
        build-essential cmake pkg-config git \
        libsdl2-dev libfreetype-dev libx11-dev \
        xclip xsel wl-clipboard ;;
    *fedora*|*rhel*|*centos*|*rocky*|*alma*|*nobara*)
      echo "==> installing build dependencies with dnf (Fedora/RHEL family)"
      $sudo dnf install -y \
        gcc gcc-c++ make cmake pkgconf-pkg-config git \
        SDL2-devel freetype-devel libX11-devel \
        xclip xsel wl-clipboard ;;
    *arch*|*manjaro*|*endeavouros*|*garuda*|*cachyos*)
      echo "==> installing build dependencies with pacman (Arch family)"
      $sudo pacman -Syu --needed --noconfirm \
        base-devel cmake pkgconf git sdl2 freetype2 libx11 \
        xclip xsel wl-clipboard ;;
    *opensuse*|*suse*|*leap*|*tumbleweed*)
      echo "==> installing build dependencies with zypper (openSUSE family)"
      $sudo zypper --non-interactive install \
        gcc gcc-c++ make cmake pkg-config git \
        libSDL2-devel freetype2-devel xorg-x11-libX11-devel \
        xclip xsel wl-clipboard ;;
    *gentoo*)
      echo "==> installing build dependencies with emerge (Gentoo)"
      $sudo emerge --ask=n \
        sys-devel/gcc dev-util/cmake virtual/pkgconfig dev-vcs/git \
        media-libs/libsdl2 media-libs/freetype x11-libs/libX11 \
        x11-misc/xclip x11-misc/xsel gui-apps/wl-clipboard ;;
    *)
      echo "error: unsupported distro for --install-deps (ID=${id:-unknown})." >&2
      echo "Install equivalents manually: C compiler, CMake, pkg-config, SDL2," >&2
      echo "FreeType and X11 development files, plus xclip/xsel and wl-clipboard." >&2
      exit 1 ;;
  esac
}

if [[ "$INSTALL_DEPS" == "1" ]]; then install_build_deps; fi

if [[ ! -d lvgl ]]; then
  echo "==> fetching LVGL (see scripts/fetch-lvgl.sh)"
  ./scripts/fetch-lvgl.sh
fi

if [[ "$NO_BUILD" != "1" ]]; then
  if ! command -v cmake >/dev/null 2>&1; then
    echo "error: cmake not found. Install build deps first:" >&2
    echo "  ./install.sh --install-deps" >&2
    exit 1
  fi
  echo "==> cmake -S . -B build && cmake --build build"
  cmake -S . -B build
  cmake --build build -j"$(nproc 2>/dev/null || echo 2)"
fi

BIN_SRC="build/win-clip-history-lvgl"
if [[ ! -x "$BIN_SRC" ]]; then
  echo "error: $BIN_SRC not found — run a build first" >&2
  exit 1
fi

mkdir -p "$HOME/.local/bin" \
         "$HOME/.local/share/applications" \
         "$HOME/.local/share/win-clip-history"

# Stop a running LVGL daemon before replacing the binary.
daemon_pids() {
  local pid exe
  for pid in $(pgrep -f "(^|/)win-clip-history-lvgl( |$)" 2>/dev/null || true); do
    exe="$(readlink "/proc/$pid/exe" 2>/dev/null || true)"
    [[ "$(basename "$exe")" == "win-clip-history-lvgl" ]] && echo "$pid"
  done
}
if [[ -n "$(daemon_pids)" ]]; then
  echo "==> stopping running win-clip-history-lvgl daemon"
  daemon_pids | xargs -r kill || true
  for _ in 1 2 3 4 5 6 7 8 9 10; do
    [[ -z "$(daemon_pids)" ]] && break
    sleep 0.3
  done
  daemon_pids | xargs -r kill -9 2>/dev/null || true
fi

echo "==> installing binary to ~/.local/bin/win-clip-history-lvgl"
install -m 0755 "$BIN_SRC" "$HOME/.local/bin/win-clip-history-lvgl"

echo "==> installing desktop entry"
install -m 0644 win-clip-history-lvgl.desktop \
  "$HOME/.local/share/applications/win-clip-history-lvgl.desktop"

if [[ "${NO_AUTOSTART:-}" != "1" ]]; then
  mkdir -p "$HOME/.config/autostart"
  echo "==> installing autostart entry (~/.config/autostart)"
  install -m 0644 win-clip-history-lvgl.desktop \
    "$HOME/.config/autostart/win-clip-history-lvgl.desktop"
else
  echo "==> skipping autostart (NO_AUTOSTART=1)"
fi

echo
echo "Installed. Next steps:"
echo "  1. Run it now (or log out/in for autostart):"
echo "       win-clip-history-lvgl &"
echo "  2. Toggle the panel with:"
echo "       win-clip-history-lvgl --toggle"
echo "     On X11 the daemon also grabs Super+V itself; if your desktop"
echo "     already owns Super+V (e.g. xfsettingsd on Mint Xfce, or the"
echo "     Rust edition's binding), bind this command manually instead:"
echo "       Settings > Keyboard > Shortcuts > Add custom shortcut:"
echo "         Name: Clipboard History (LVGL)   Command: win-clip-history-lvgl --toggle   Key: Super+V"
echo "  3. Drag the panel by its header area to move it anywhere."
echo
echo "History is stored in ~/.local/share/win-clip-history/history.json"
echo "(same file/format as the Rust edition, unless WIN_CLIP_HISTORY_FILE is set)"
