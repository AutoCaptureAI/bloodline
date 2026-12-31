# Bloodline on Omarchy (Linux community port)

**Unofficial community Linux port, not affiliated with or endorsed by The Emonad Foundation.** [Bloodline](https://github.com/LordEmonad/bloodline) is published by **The Emonad Foundation**. This branch adds Wayland and Vulkan support on Omarchy and Arch Linux.

macOS remains the upstream supported platform. Nothing in this document replaces Foundation support, codesigning, or the macOS regression procedure.

## Prerequisites

Omarchy or Arch with:

- `clang`, `curl`, `unzip`, `ffmpeg`
- Vulkan: `vulkan-icd-loader` and a working GPU driver
- Audio: PipeWire (with `pipewire-pulse`) or PulseAudio, plus `libpulse` (`libpulse-simple.so.0`)
- Wayland UI stack: `wayland`, `libxkbcommon`, `dbus`, `libxcb`
- Text rendering: `freetype2`, `harfbuzz`, `fontconfig`, `cairo`, `fribidi`
- Media helpers: `libpng`, `zlib`, `libexif`, `glu`
- File and folder dialogs: `xdg-desktop-portal` and `xdg-desktop-portal-gtk` (the GTK backend draws the chooser on Hyprland). `zenity` is the fallback picker and the error dialog; `libnotify` (`notify-send`) is the fallback error notification.

Install missing packages (example):

```sh
sudo pacman -S --needed clang ffmpeg vulkan-icd-loader libpulse wayland libxkbcommon \
  freetype2 harfbuzz fontconfig cairo fribidi libexif glu libpng zlib dbus libxcb unzip curl \
  xdg-desktop-portal xdg-desktop-portal-gtk zenity libnotify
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
| UI audio preview (Studio Preview & Media Monitor) | PipeWire / PulseAudio via `libpulse-simple.so.0` (play, pause, seek, playhead sync) |
| Project CLI | `.engine/target/project-linux` init, probe, render |
| Mediakit / library / worker / dispatch offline tests | In `manage-tools check` |
| Native file & folder dialogs | Linux uses the xdg-desktop-portal FileChooser (GTK backend on Omarchy), then zenity or kdialog. Covers Relink / Reconnect media, Import / Open video, cut or EDL, the Blender scene picker, and Choose queue folder. If no picker is available, the status text says to install `xdg-desktop-portal-gtk` or `zenity`. Blood's own `ui.desktop` stub is unchanged. |
| Shortcut labels | Linux and other non-Mac builds show Ctrl (Ctrl+S, Ctrl+Z, Ctrl+Shift+Z, Ctrl+E, Ctrl+,). macOS keeps Cmd. |
| Error popups | Linux writes the error to stderr and also shows `zenity --error`, or `notify-send` if zenity is missing. The popup is detached, so the editor does not wait for it. With no display, only stderr is used. |
| Window drag-and-drop (`wl_data_device`) | **Mac only** (Blood's pinned `pkg/ui` Wayland shell currently declines drops) |
| macOS MetalRT UI, Director OpenCode pairing, Mac regression shell | **Mac only** |
| Codesigning, notarization, PC pairing | **Mac only** |

Linux replaces macOS host glue with `studio/linux_host.blood` and `studio/linux_host.c` (cwd, counters, PipeWire/PulseAudio WAV playback for Studio and Media slots, desktop error popups, and portal file and folder dialogs).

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
