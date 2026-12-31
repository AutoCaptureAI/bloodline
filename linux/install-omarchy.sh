#!/usr/bin/env bash
# Community Omarchy/Arch bootstrap for the Bloodline Linux port. Not an official Emonad release.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

PACKAGES=(
  clang
  ffmpeg
  vulkan-icd-loader
  libpulse
  wayland
  libxkbcommon
  freetype2
  harfbuzz
  fontconfig
  cairo
  fribidi
  libexif
  glu
  libpng
  zlib
  dbus
  libxcb
  xdg-desktop-portal
  xdg-desktop-portal-gtk
  zenity
  libnotify
  unzip
  curl
)

missing=()
for pkg in "${PACKAGES[@]}"; do
  if ! pacman -Qi "$pkg" &>/dev/null; then
    missing+=("$pkg")
  fi
done

if ((${#missing[@]} > 0)); then
  printf 'Missing Arch packages: %s\n' "${missing[*]}"
  printf 'Install with:\n  sudo pacman -S --needed %s\n' "${PACKAGES[*]}"
  exit 1
fi

BLOOD_URL="https://github.com/anomalyco/blood/releases/download/v0.0.23/blood-0.0.23-linux-x86_64.tar.gz"
BLOOD_ARCHIVE_SHA="22bc7b4896607dfc0d69dab91db54416b94367b81646e77d12054f682866ec9a"
BLOOD_BINARY_SHA="94a976eface5c6d2aa6e47ecc67791e0efbd041c6cc01b56c430428855e3d654"
CACHE="$ROOT/.tools/downloads"
ARCHIVE="$CACHE/blood-linux-x86_64.tar.gz"
BIN="$ROOT/.tools/blood/bin"

mkdir -p "$CACHE" "$BIN"

need_blood=1
if [[ -x "$BIN/blood" ]]; then
  if [[ "$(sha256sum "$BIN/blood" | awk '{print $1}')" == "$BLOOD_BINARY_SHA" ]]; then
    need_blood=0
  else
    printf 'Replacing Blood compiler at %s (digest mismatch)\n' "$BIN/blood"
    rm -f "$BIN/blood" "$BIN/blood-dev" "$BIN/std-store"
  fi
fi

if ((need_blood)); then
  tmp="$ARCHIVE.part"
  if [[ ! -f "$ARCHIVE" ]]; then
    curl -q --proto '=https' --proto-redir '=https' --fail --silent --show-error \
      --location --retry 3 --max-time 600 --output "$tmp" "$BLOOD_URL"
    echo "$BLOOD_ARCHIVE_SHA  $tmp" | sha256sum -c -
    mv "$tmp" "$ARCHIVE"
  else
    echo "$BLOOD_ARCHIVE_SHA  $ARCHIVE" | sha256sum -c -
  fi
  stage="$(mktemp -d "$CACHE/blood-stage.XXXXXX")"
  tar -xzf "$ARCHIVE" -C "$stage"
  for name in blood blood-dev std-store; do
    install -m755 "$stage/$name" "$BIN/$name"
  done
  rm -rf "$stage"
  echo "$BLOOD_BINARY_SHA  $BIN/blood" | sha256sum -c -
fi

if [[ ! -x "$ROOT/linux/manage-tools" ]]; then
  (cd "$ROOT/linux/manage" && "$BIN/blood" build manage.main -o ../manage-tools)
fi
chmod +x "$ROOT/linux/manage-tools"
"$ROOT/linux/manage-tools" fetch
"$ROOT/linux/manage-tools" prepare
"$ROOT/linux/manage-tools" build
"$ROOT/linux/manage-tools" check

cat <<EOF

Bloodline Linux port is ready in:
  $ROOT

Launch on Hyprland/Wayland (adjust XDG_RUNTIME_DIR if needed):
  cd "$ROOT"
  WAYLAND_DISPLAY=wayland-1 XDG_RUNTIME_DIR=/run/user/\$(id -u) ./Bloodline

CLI:
  ./Bloodline --version
  ./Bloodline --screenshot studio .runtime/proof/ui-studio.png

See docs/linux-omarchy.md for prerequisites and Mac-only gaps.
EOF