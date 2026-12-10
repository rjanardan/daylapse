# daylapse

Screenshots of your desktop every N seconds, assembled into one video per day, plus a tray panel to start, pause, stop and browse what was captured.

It answers a simple question at the end of a working day: what did I actually do between nine and six? A day of sixty-second frames becomes roughly a minute of video.

![daylapse control panel](docs/screenshot.png)

## How it works

```
  every 60 s               one directory per day          one video per day
┌──────────────┐  grabber  ┌─────────────────────┐ ffmpeg ┌───────────────────┐
│   desktop    │ ────────► │ frames/2026-12-07/  │ ─────► │ daylapse-2026-…   │
└──────────────┘           │   20261207-090100.jpg│  12fps │      .mp4         │
                           │   20261207-090200.jpg│        └───────────────────┘
                           │   index.tsv          │
                           └─────────────────────┘
```

`daylapse` is a shell script that takes one frame on every wall-clock multiple of the interval, skips frames while the screen is locked, and records the epoch second of each frame in `index.tsv`. `ffmpeg` turns a day of JPEG frames into an H.264 MP4. The optional GUI (`daylapse-gui`) is a small Qt 6 Widgets program with a tray icon that drives the same systemd user unit.

Nothing leaves the machine. There is no network code in either piece.

## Requirements

| Component | Used for | Arch package |
|---|---|---|
| bash, coreutils, `od` | capture loop, frame checks | `bash` |
| `ffmpeg`, `ffprobe` | video build, black-frame detection | `ffmpeg` |
| a screenshot tool | one per desktop session, see the table below | `spectacle`, `grim`, `maim` or `gnome-screenshot` |
| `qdbus6` or `gdbus` | lock-screen detection | `qt6-tools` or `glib2` |
| systemd user units | start at login, restart on failure | `systemd` |
| Qt 6 Widgets and Qt 6 Network, `g++`, `pkg-config` | the tray GUI only | `qt6-base`, `gcc`, `pkg-config` |

The CLI runs on any Linux with bash and ffmpeg. The GUI needs Qt 6 and is optional.

## Install

```bash
git clone https://github.com/rjanardan/daylapse.git
cd daylapse
make                 # builds build/daylapse-gui (Qt 6 Widgets)
make install         # ~/.local/bin, ~/.config/systemd/user, ~/.local/share/applications
```

`make install` puts:

| File | Destination |
|---|---|
| `bin/daylapse` | `~/.local/bin/daylapse` |
| `build/daylapse-gui` | `~/.local/bin/daylapse-gui` |
| `systemd/daylapse.service` | `~/.config/systemd/user/daylapse.service` |
| `desktop/daylapse.desktop` | `~/.local/share/applications/daylapse.desktop` |

Then enable the capture service:

```bash
systemctl --user daemon-reload
systemctl --user enable --now daylapse.service
daylapse status
```

Install elsewhere with `make install PREFIX=/usr/local` (adjust `ExecStart` in the unit to match, since systemd does not read your shell `PATH`).

## Quick start

```bash
daylapse capture                 # foreground loop, Ctrl-C to stop
daylapse status                  # frames today, newest frame age, effective interval
daylapse build                   # today's frames → ~/Videos/daylapse/daylapse-YYYY-MM-DD.mp4
daylapse-gui                     # tray icon plus the control window
```

## Commands

| Command | What it does |
|---|---|
| `daylapse capture` | take a frame every interval, aligned to the wall clock; skips locked screen |
| `daylapse build [YYYY-MM-DD]` | render one day's frames to an MP4 |
| `daylapse status` | today's frame count, age of the newest frame, disk use, settings in effect |
| `daylapse doctor` | check the current session: desktop, grabber candidates, which one produces a usable frame |
| `daylapse size` | disk use per day |
| `daylapse config` | show effective settings and the config file path |
| `daylapse config set <key> <value>` | write one setting to the config file |
| `daylapse help` | short usage |

Flags on `capture` and `build`: `--interval SECS`, `--fps N`, `--grabber TOOL`, `--dir PATH`, `--out PATH`. Flags apply to that run only.

## Configuration

Four layers, each one overriding the one before:

```
built-in defaults  →  ~/.config/daylapse/config  →  DAYLAPSE_* environment  →  command-line flags
```

The config file is `~/.config/daylapse/config` (override with `DAYLAPSE_CONFIG`). It holds `key=value` lines and `#` comments:

```ini
interval=60
fps=12
grabber=auto
# dir=/home/you/Videos/daylapse/frames
# out=/home/you/Videos/daylapse
```

| Key | Default | Meaning |
|---|---|---|
| `interval` | `60` | seconds between frames; whole seconds, minimum 1 |
| `fps` | `12` | playback frame rate for the day video |
| `grabber` | `auto` | `auto`, `spectacle`, `grim`, `maim` or `gnome-screenshot` |
| `dir` | `~/Videos/daylapse/frames` | frame root; one `YYYY-MM-DD` directory per day |
| `out` | `~/Videos/daylapse` | where `daylapse-YYYY-MM-DD.mp4` files go |

Environment variables `DAYLAPSE_INTERVAL`, `DAYLAPSE_FPS`, `DAYLAPSE_GRABBER`, `DAYLAPSE_DIR`, `DAYLAPSE_OUT` and `DAYLAPSE_CONFIG` work anywhere, which is convenient for a one-off run or a container test.

`interval` and `fps` decide both the disk cost and how long the video feels. At sixty seconds between frames, a twelve-hour day is 720 frames, about 0.15 GB, and one minute of playback at twelve frames per second.

| Interval | 8 hours | 10 hours | 12 hours |
|---|---|---|---|
| 5 s | 1.24 GB | 1.54 GB | 1.85 GB |
| 15 s | 0.41 GB | 0.51 GB | 0.62 GB |
| 30 s | 0.21 GB | 0.26 GB | 0.31 GB |
| 60 s | 0.10 GB | 0.13 GB | 0.15 GB |

Measured on 1080p JPEG frames averaging 225 KB.

## The tray panel

`daylapse-gui` shows one window and one tray icon:

```
┌─ Capturing ──────────────── 60 s interval · newest just now ──── Interval [60 s] ┐
│ [Start] [Pause] [Stop]                                                            │
│ Frames: ~/Videos/daylapse/frames  [Frames folder] [Videos folder] [day ▾] [Build] │
├───────────────────────┬──────────────────────────────────────────────────────────┤
│ Frames today          │ Preview                                                  │
│ 22:27:00   280 KB     │   ┌────────────────────────────────────────────┐         │
│ 22:28:00   255 KB  ◄  │   │            selected frame, scaled          │         │
│ 22:29:00   260 KB     │   └────────────────────────────────────────────┘         │
│ 22:30:00   270 KB     │   22:29:00 · 340 of 343 · 260 KB                          │
│ 22:31:00   286 KB     │   Videos: [2026-12-08 · 3.1 MB · 02:06 ▾] [Open video]   │
├───────────────────────┴──────────────────────────────────────────────────────────┤
│ Today — 2026-12-10, first frame 12:10                                            │
│ ▣ captured  ▣ paused  ▣ idle or asleep                                           │
│ ▁▁▁▁▂▂▃▃▃▃▃▃▃▃▁▁▂▂▃▃▃▃▃▃▃▃▃▃▁▁▂▂▃▃▃▃▃▃▃▃▃▃▃▃▃▃▃▃▃▃▃▃▃                          │
│ 00   02   04   06   08   10   12   14   16   18   20   22   24                   │
└──────────────────────────────────────────────────────────────────────────────────┘
```

- **Status line** — Capturing (red), Paused (amber) or Stopped, with the interval, the age of the newest frame and the grabber in use.
- **Transport row** — Start, Pause, Stop. Pause sends `SIGSTOP` to the capture process, resume sends `SIGCONT`, stop shuts the unit down. The frame count for the day lives in the frames header and the day selector.
- **Interval box** — writes `interval` to the config file, then restarts the service so the new value applies.
- **Folder row** — the frames path, buttons that open the frames and videos directories, a day selector and **Build video**.
- **Frames pane** — today's frames with capture time and size. Up and down arrows walk through the day and the preview follows; the list keeps following the newest frame until you move away from it. Double-click opens the file in the image viewer.
- **Preview pane** — the selected frame, scaled to the pane, captioned with its time, position and size. Double-click opens the full image.
- **Videos** — a compact selector under the preview lists the rendered MP4s; **Open video** plays the chosen one.
- **Timeline** — the whole day from midnight to midnight, with the first capture marked in the title. Blue bars are stretches where frames were captured, empty space is time the laptop was idle, asleep or off, and an amber strip underneath marks a deliberate pause. Click anywhere on it to jump to the nearest frame.
- **Tray icon** — dark badge with a red dot while capturing, amber when paused, grey when stopped. A click toggles the window; the menu offers Start, Pause, Stop, Build today's video, Open frames folder, Open videos folder, Show window and Quit. Closing the window leaves it running in the tray.

The panel writes pause and resume stamps to `~/.local/share/daylapse/events.log`, which is where the amber pause strips come from. A pause issued with `systemctl` from a shell leaves no stamp and shows up as an ordinary gap.

Scripts and shortcuts can use the same actions without the window:

```bash
daylapse-gui --action=start|pause|resume|stop
daylapse-gui --hidden        # start minimised to the tray
```

Only one instance runs. A second launch hands its request to the running copy over a local socket, so clicking the launcher brings the window forward instead of starting a duplicate. The GUI costs about 73 MB resident and 0.17 percent of one core while polling once every three seconds.

## Platform support

The grabber is detected from the running session, then proven with a test capture before the loop starts. A tool that exits successfully while writing no file, or that produces an all-black image, is rejected and the next candidate is tried.

| Session | Grabber | Notes |
|---|---|---|
| KDE Plasma, Wayland or X11 | `spectacle -b -n -f` | background mode: no shutter sound, dialog or editor |
| XFCE on X11 | `maim` | reads the X root window |
| XFCE Wayland (labwc) | `grim` | labwc speaks wlroots screen copy |
| Hyprland, Sway, river | `grim` | wlroots screen copy protocol |
| GNOME | `gnome-screenshot` | |

Session variables (`WAYLAND_DISPLAY`, `DISPLAY`, the D-Bus address) are re-read from whichever desktop process is alive at startup, so the service survives a logout and a switch to another desktop. Three failed captures in a row make the process exit; systemd restarts it thirty seconds later with a fresh detection pass.

Locked screens are skipped using `org.freedesktop.ScreenSaver.GetActive` over D-Bus, with `loginctl LockedHint`, `hyprlock` and `swaylock` as fallbacks.

The Plasma path is the one exercised during development. The XFCE, Hyprland and GNOME branches follow each tool's documented behaviour and will be confirmed as reports come in; the startup probe makes a wrong guess fail loudly in the journal at startup.

## Portability

Capture is Linux-only: it drives a systemd user unit and a desktop grabber. The panel builds wherever Qt 6 does, and everything it shows comes from the frame directory. `docs/PORTABILITY.md` has per-distribution install steps, the measured Ubuntu 24.04 result, the Windows assessment and what a port would need.

## Journaling with the video

A day of frames answers "what was on screen at 14:20". A window log answers "how long was I in the editor". [ActivityWatch](https://activitywatch.net/) covers the second question; on Wayland it bundles a watcher that reads the active window through a KWin script on Plasma, a wlroots protocol on Hyprland and Sway, and a GNOME Shell extension on GNOME. Run both and the journal entry writes itself.

## Privacy

A day of frames contains typed passwords, bank pages, private messages and medical results. The frames stay in `~/Videos/daylapse` on your disk, and `daylapse build` output is as sensitive as the frames. Keep a retention window you actually honour: `daylapse size` reports per-day usage and nothing is deleted automatically.

Lock-screen skipping covers the case where you walk away. A screen share during a call still needs a manual stop.

## Troubleshooting

**No frames appear.** Check the unit first:

```bash
systemctl --user status daylapse.service
journalctl --user -u daylapse.service -n 30 --output=cat
```

A wrong grabber shows up as `no working screenshot tool (tried: …) — desktop: …` at startup.

**Frames are black.** The probe rejects them at startup, so a black frame means the grabber worked and then lost permission, usually after a compositor restart. Restart the unit.

**The service runs but captures nothing after switching desktop.** It exits after three failed captures and systemd restarts it within thirty seconds; `daylapse status` shows a fresh frame once the new session is detected.

**Force a specific grabber.** `daylapse capture --grabber maim`, or `daylapse config set grabber maim` to make it permanent.

**Switched desktop and want proof before waiting for a frame?** `daylapse doctor` prints the session it detected, the grabber candidates for it, which one produced a usable frame, and the verdict.

## Repository layout

```
bin/daylapse            the capture loop, frame store and video build
gui/daylapse-gui.cpp    Qt 6 Widgets tray panel (single file, no moc)
desktop/daylapse.desktop launcher entry
systemd/daylapse.service user unit with restart policy
examples/daylapse.conf  annotated settings file
docs/screenshot.png     the panel in use
Makefile                build, install, clean
```

## License

MIT. See [LICENSE](LICENSE).
