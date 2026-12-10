# Portability

daylapse is two programs in one repository, and they travel very differently.

| Part | Written in | Runs on | Tied to |
|---|---|---|---|
| `bin/daylapse` | bash, POSIX tools, `ffmpeg` | Linux | systemd user units, `/proc`, `pgrep`, `loginctl`, `qdbus6`/`gdbus`, a desktop grabber |
| `gui/daylapse-gui.cpp` | C++20, Qt 6 Widgets and Qt 6 Network | any platform Qt 6 supports (builds there) | `systemctl --user`, `/bin/bash`, `ps -o stat=` |

The frame store is plain files: `frames/YYYY-MM-DD/YYYYMMDD-HHMMSS.jpg` plus `index.tsv` of epoch seconds. Anything that writes that layout can feed the panel and the video build, which is why a port only has to replace capture and process control.

## Linux

Requirements in every case: `bash`, `coreutils`, `ffmpeg`, a screenshot tool for the session, and systemd for autostart.

| Distribution | Grabber | State |
|---|---|---|
| Arch Linux / Omarchy | `spectacle` on Plasma, `grim` on wlroots | developed and exercised here |
| Ubuntu 24.04, Kubuntu | `spectacle` on Kubuntu; `gnome-screenshot` on plain Ubuntu | build, install and CLI verified in a clean `ubuntu:24.04` container on 2026-12-10 |
| Debian, Fedora, openSUSE | same split by desktop | expected; untested |

### Ubuntu 24.04 from a fresh install

```bash
sudo apt install git make g++ pkg-config qt6-base-dev ffmpeg
git clone https://github.com/rjanardan/daylapse.git
cd daylapse && make && make install
systemctl --user daemon-reload
systemctl --user enable --now daylapse.service
daylapse doctor
```

Measured in the container: `make` takes 3.8 seconds and produces a 204 KB binary; `make install` writes `~/.local/bin/daylapse`, `~/.local/bin/daylapse-gui`, the launcher entry and the user unit. With no display and no grabber installed, `daylapse doctor` prints `desktop: unknown`, `session: no desktop process found`, `no screenshot tool installed` and exits 1 — a wrong machine fails loudly instead of writing empty frames.

Two Ubuntu specifics:

- `gnome-screenshot` is no longer installed by default (GNOME 42 onwards). `sudo apt install gnome-screenshot` restores it, and version 41.0 in noble works on GNOME 46 under Wayland. Kubuntu needs nothing extra.
- From GNOME 49 (Ubuntu 25.10) `gnome-screenshot` stops working because it still speaks the removed Xorg path. Those releases need a grabber built on the XDG desktop portal, which this repository does not have yet.
- `~/.local/bin` is on `PATH` through Ubuntu's default `~/.profile`, so the commands work without editing shell startup files.

## Windows

No `.exe` can be produced from this tree today, and not for a build-flag reason. Four things are missing:

1. **Capture.** `spectacle`, `grim`, `maim` and `gnome-screenshot` do not exist. Windows Graphics Capture (or `BitBlt` on the desktop window) has to sit behind a small helper that writes the same JPEG frames.
2. **Process control.** The panel starts, pauses and stops a systemd unit; pause is `SIGSTOP`. On Windows that becomes a control flag the capture loop reads, with Task Scheduler or a tray-resident process for autostart.
3. **Lock detection.** `org.freedesktop.ScreenSaver` gives way to `WTSRegisterSessionNotification` and `WTSQuerySessionInformation`.
4. **Packaging.** `windeployqt` for the Qt runtime, a Start menu entry and an icon path replace the `.desktop` file and the hicolor icon.

The panel itself is about ninety percent reusable: window layout, preview, timeline, keyboard walk-through and config handling are all driven by the frame directory. A port keeps `frames/` and `index.tsv` identical so videos, the timeline and old archives stay readable.

Rough shape of the work: `capture/windows.cpp`, a `Scheduler` interface with a systemd and a Windows implementation, and `run(const QString&)` replaced by direct calls. Two to three days, plus testing on a real Windows machine.

## macOS

Milder. `screencapture -x file.jpg` takes a full-screen shot (subject to the one-time Screen Recording permission), `launchd` replaces systemd, and `QSystemTrayIcon` maps to the menu bar. The Qt panel builds against Homebrew Qt 6. The known gap is that the CLI is bash plus GNU-flavoured tools, so the engine would be rewritten as a small Swift or C++ helper as well.

## What ports without changes

- Frame naming, `index.tsv`, the day video command and its `ffmpeg` filter chain.
- The settings file: `interval`, `fps`, `grabber`, `dir`, `out`, and the four-layer precedence.
- The panel's layout, preview, timeline and seek behaviour.
- The pause and resume event log at `~/.local/share/daylapse/events.log`.

## Adding a platform

1. Add or extend the grabber in `pick_grabbers()` and `grab()` in `bin/daylapse`, and let the startup probe prove it.
2. Add lock detection to `screen_locked()`, keeping the "no false positives" rule in mind.
3. Replace the scheduler: the systemd unit and `.desktop` entry for Linux, Task Scheduler and a Start menu shortcut for Windows, `launchd` and a bundle for macOS.
4. Point `dir` and `out` at the platform's video directory; the panel reads both from the settings file.
