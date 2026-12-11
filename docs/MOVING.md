# Moving daylapse to another machine

The screenshots are one folder. Everything that makes them searchable — window titles,
OCR text, your notes, the planner, the task list — lives in a SQLite database, and every
row in it points at a screenshot by **absolute path**. A move has to carry both and keep
those paths honest.

`bin/daylapse-move` does that. It is part of the program, installed as `daylapse-move`.

## What lives where

| Path | Holds | Needed on the new machine |
|---|---|---|
| `~/Videos/daylapse/frames/` | the screenshots, one folder per day | yes — 344 MB for 1 348 frames (≈ 255 kB each at 1920 px) |
| `~/.local/share/daylapse/daylapse.db` | frames, titles, OCR, FTS index, notes, planner entries, tasks | yes — 2.1 MB |
| `~/.config/daylapse/config` | capture interval, video fps | yes, two lines |
| `~/.config/daylapse/gui.ini` | frames column width | optional |
| `~/Videos/daylapse/collages/` | one PNG per day | optional, 8 MB, rebuilt on demand |
| `~/Videos/daylapse/daylapse-*.mp4` | built videos | optional, rebuilt with `daylapse build` |
| `~/.local/share/daylapse/focus.log` | window titles from the compositor | optional; feeds titles for future days |
| the program itself | `bin/`, `gui/`, `systemd/`, `kwin/` | from the repository, not copied |

## The trap

`cp ~/.local/share/daylapse/daylapse.db` on a machine where the panel is running **loses
recent rows**: SQLite keeps them in `daylapse.db-wal` until a checkpoint. Measured while
writing this: a plain `cp` of a live database carried 1 334 of 1 348 frames; the other 14
were in a 4.2 MB write-ahead log that did not come along.

`daylapse-move export` copies through SQLite's backup API, which reads through the log, so
the snapshot is complete and `pragma integrity_check` is recorded in the archive.

## Moving

On the old machine:

```sh
daylapse-move export daylapse-portable.tar.gz              # text, config, collages: 9 MB
daylapse-move export daylapse-everything.tar.gz --with-frames   # …and all screens: ~353 MB
```

On the new machine, from a clone of the repository:

```sh
make && make install                                       # binaries, units, icon, KWin script
daylapse-move import ~/daylapse-portable.tar.gz            # text lands in place
# screens: either copy ~/Videos/daylapse/frames across yourself, or
daylapse-move import ~/daylapse-everything.tar.gz
```

`import` prints the table counts it restored and then opens the database and checks that
frame paths resolve on disk. If they do not, it says so and tells you which root to fill.

Then start it:

```sh
systemctl --user daemon-reload
systemctl --user enable --now daylapse.service daylapse-gui.service
```

Plasma only: add the KWin script for window titles (`make install` puts it in
`~/.local/share/kwin/scripts/daylapse-focus`; enable it in System Settings → Window
Management → KWin Scripts, then log out and back in).

## A different username or a different disk

The database stores paths like `/home/jana/Videos/daylapse/frames/…`. If the new machine's
home is not the same, tell `import` where the screens are:

```sh
daylapse-move import daylapse-everything.tar.gz --root /home/other/Videos/daylapse
```

It rewrites the stored prefix in both `frames.path` and `notes.frame_path` and reports how
many rows it changed. Measured on a real move: 1 359 rows (1 348 frames + 11 frame notes).

This rewrite exists only because a database row stores an absolute path. A design that
would retire it — a `day.json` per day, with frames identified by folder and timestamp — is
written up in [FUTURE.md](FUTURE.md).

Screens on an external disk that is not always mounted: point `--root` at the mount point
and paste the same path into `~/Videos` as a symlink, or the panel will show an empty
preview while the drive is away.

## What is not carried

- **Video files and collages** are rebuilt from the frames: `daylapse build --day …`,
  `daylapse collage --day …`. They are inside the archive if you export with frames; they
  are never required.
- **The FTS index** travels inside the database, so search answers immediately. If a
  future version changes the schema, `daylapse-index index --force` rebuilds it — reading
  1 348 frames took 71 s on this laptop.
- **Nothing leaves the machine.** The archive is a tar file; there is no upload, no
  account, no server.
