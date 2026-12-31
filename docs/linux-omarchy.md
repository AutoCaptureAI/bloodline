# Bloodline on Omarchy (Linux community port)

**Unofficial community Linux port, not affiliated with or endorsed by The Emonad Foundation.** [Bloodline](https://github.com/LordEmonad/bloodline) is published by **The Emonad Foundation**. This branch adds Wayland and Vulkan support on Omarchy and Arch Linux.

macOS remains the upstream supported platform. Nothing in this document replaces Foundation support, codesigning, or the macOS regression procedure.

## Prerequisites

Omarchy or Arch with:

- `clang`, `curl`, `unzip`, `ffmpeg`
- Vulkan: `vulkan-icd-loader` and a working GPU driver
- Wayland UI stack: `wayland`, `libxkbcommon`, `dbus`, `libxcb`
- Text rendering: `freetype2`, `harfbuzz`, `fontconfig`, `cairo`, `fribidi`
- Media helpers: `libpng`, `zlib`, `libexif`, `glu`
- File and folder dialogs: `xdg-desktop-portal` and `xdg-desktop-portal-gtk` (the GTK backend draws the chooser on Hyprland). `zenity` and `kdialog` are fallback pickers.

Install missing packages (example):

```sh
sudo pacman -S --needed clang ffmpeg vulkan-icd-loader wayland libxkbcommon \
  freetype2 harfbuzz fontconfig cairo fribidi libexif glu libpng zlib dbus libxcb unzip curl \
  xdg-desktop-portal xdg-desktop-portal-gtk zenity
```

## Build

From a fresh checkout:

```sh
bash linux/install-omarchy.sh
```

Or manually:

```sh
./linux/manage-tools fetch
./linux/manage-tools prepare
./linux/manage-tools build
./linux/manage-tools check
```

The product binary is `./Bloodline` (`Linux Vulkan` in `--version`).

## What works on Linux

| Area | Status |
| --- | --- |
| Pinned Blood 0.0.23 + Bloodshot Linux host/renderer | Verified via `linux/manage-tools` pins |
| Native films (Butterfly, Underwater, …) | Render stills and MP4 with Vulkan |
| Bloodline UI (Studio, Media, Native Film) | Wayland window; `--screenshot` for headless proof |
| Native file & folder dialogs | Linux uses the xdg-desktop-portal FileChooser (GTK backend on Omarchy), then zenity or kdialog. Covers Relink / Reconnect media, Import / Open video, cut or EDL, the Blender scene picker, and Choose queue folder. If no picker is available, the status text says to install `xdg-desktop-portal-gtk` or `zenity`. Blood's own `ui.desktop` stub is unchanged. |
| Project CLI | `.engine/target/project-linux` init, probe, render |
| Mediakit / library / worker / dispatch offline tests | In `manage-tools check` |
| macOS MetalRT UI, AppKit drop, AVFoundation audio preview | **Mac only** |
| Director OpenCode pairing, Mac regression shell | **Mac only** |
| Codesigning, notarization, PC pairing | **Mac only** |

Linux replaces macOS host glue with `studio/linux_host.blood` (cwd, counters, stderr alerts). Drag-and-drop is a no-op. Audio preview in the UI is stubbed on Linux in this port (timeline/export audio via Bloodshot still works).

## Hyprland launch

```sh
WAYLAND_DISPLAY=wayland-1 XDG_RUNTIME_DIR=/run/user/$(id -u) ./Bloodline
```

## Proof artifacts (local, not in Git)

After build, typical paths under `.runtime/proof/`:

- UI: `ui-studio.png`, `ui-media.png`, `ui-native.png`
- Films: `Butterfly/`, `Underwater/` stills and MP4
- Timeline: `timeline-export.mp4`

Frame comparisons against Mac gallery JPEGs in `docs/images/` run in `linux/parity_tests.blood` during `manage-tools check`. Metrics (SSIM and PSNR) are written to `.runtime/proof/parity-report.txt` (local, not in Git).

## Regression

Follow [docs/regression.md](regression.md) on macOS. Linux uses `./linux/manage-tools check`.