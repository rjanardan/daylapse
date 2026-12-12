# daylapse

Screenshots of your desktop every N seconds, assembled into one video per day, plus a tray panel to start, pause, stop, browse and search what was captured.

It answers two questions. At the end of a day: what did I actually do between nine and six? And across weeks: when did I watch that course, read that document, work on that project? The top strip of every frame — window title, tab title, address bar — is read with OCR into a local full-text index, so a query returns the sittings where it matched, with timestamps. You can also write a note on any frame or on the whole day, and every `- [ ]` line in a note becomes a task. The day video still exists, but it is a command-line tool now, not a panel feature.

![daylapse control panel](docs/screenshot.png)

## How it works

```
 every 60 s            one directory per day          one video per day
┌───────────┐ grabber ┌─────────────────────┐ ffmpeg ┌───────────────────┐
│  desktop  │ ──────► │ frames/2026-12-07/  │ ─────► │ daylapse-2026-…   │
└───────────┘         │   20261207-090100.jpg│  12fps │      .mp4         │
                      │   index.tsv          │        └───────────────────┘
                      └──────────┬──────────┘
                                 │ top strip, OCR
                                 ▼
                      ┌─────────────────────┐   "when did I watch
                      │ daylapse.db  (FTS5) │    platform engineering?"
                      │ frames · text · …   │ ──► Dec 10 17:53–18:23
                      └─────────────────────┘     30 min · 25 frames
```

`daylapse` is a shell script that takes one frame on every wall-clock multiple of the interval, skips frames while the screen is locked, and records the epoch second of each frame in `index.tsv`. `ffmpeg` turns a day of JPEG frames into an H.264 MP4. `daylapse-index` reads the top strip of each frame with `tesseract` and writes titles, addresses and text into a SQLite database with FTS5. The optional GUI (`daylapse-gui`) is a small Qt 6 Widgets program with a tray icon that drives the same systemd user unit.

Nothing leaves the machine. There is no network code in any of the three pieces.

## Requirements

| Component | Used for | Arch package |
|---|---|---|
| bash, coreutils, `od` | capture loop, frame checks | `bash` |
| `ffmpeg`, `ffprobe` | video build, black-frame detection | `ffmpeg` |
| a screenshot tool | one per desktop session, see the table below | `spectacle`, `grim`, `maim` or `gnome-screenshot` |
| `qdbus6` or `gdbus` | lock-screen detection | `qt6-tools` or `glib2` |
| systemd user units | start at login, restart on failure | `systemd` |
| Qt 6 Widgets and Qt 6 Network, `g++`, `pkg-config` | the tray GUI only | `qt6-base`, `gcc`, `pkg-config` |
| `python3`, `imagemagick` (`magick`), `tesseract` | search: OCR the top strip, build the text index | `python`, `imagemagick`, `tesseract` |
| Qt 6 DBus | window titles, Plasma only, optional | `qt6-base` |

The CLI runs on any Linux with bash and ffmpeg. The GUI needs Qt 6 and is optional. Search needs `tesseract` and `imagemagick`; without them capture and video still work and `daylapse search` says so.

The design rationale, the interaction contract, the decision log and the
verification recipes live in [SPEC.md](SPEC.md); the screenshots in `docs/screens/`
come from a synthetic archive (`ci/demo-shots.sh`), so they show the layout without
showing anyone's screen.

![The panel](docs/screens/01-panel.png)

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
| `bin/daylapse-index` | `~/.local/bin/daylapse-index` |
| `bin/daylapse-move` | `~/.local/bin/daylapse-move` — carry a day's text and screens to another machine |
| `build/daylapse-gui` | `~/.local/bin/daylapse-gui` |
| `build/daylapse-focusd` | `~/.local/bin/daylapse-focusd` |
| `systemd/daylapse.service` | `~/.config/systemd/user/daylapse.service` |
| `systemd/daylapse-gui.service` | `~/.config/systemd/user/daylapse-gui.service` |
| `ci/build.yml` | GitHub Actions definition; copy to `.github/workflows/` to activate |
| `systemd/daylapse-focusd.service` | `~/.config/systemd/user/daylapse-focusd.service` |
| `desktop/daylapse.desktop` | `~/.local/share/applications/daylapse.desktop` |
| `kwin/daylapse-focus/` | `~/.local/share/kwin/scripts/daylapse-focus/` |

Then enable the capture service:

```bash
systemctl --user daemon-reload
systemctl --user enable --now daylapse.service daylapse-gui.service
daylapse status
```

Window titles on KDE Plasma are optional but make the index much better. Two commands enable the KWin script and its receiver:

```bash
make enable-kwin-script                       # kwinrc + reconfigure
systemctl --user enable --now daylapse-focusd.service
```

Disable with `kwriteconfig6 --file kwinrc --group Plugins --key daylapse-focusEnabled false && qdbus6 org.kde.KWin /KWin reconfigure`. Other desktops need no equivalent: their titles come from OCR, and the indexer falls back to it automatically.

Install elsewhere with `make install PREFIX=/usr/local` (adjust `ExecStart` in the unit to match, since systemd does not read your shell `PATH`).

## Moving to another machine

Screens are a folder; the titles, OCR, notes, planner and tasks are a SQLite database that
points at them by absolute path. `daylapse-move export` packs the database through
SQLite's backup API — a plain `cp` of a live database drops its write-ahead log, measured
here as 1 334 of 1 348 frames arriving — and `daylapse-move import` unpacks it, rewrites
the path prefix when the new home is different, and checks that frame paths resolve.
Details, including the repository clone you need on the other side and the KWin script for
window titles: [docs/MOVING.md](docs/MOVING.md).

## Quick start

```bash
daylapse capture                 # foreground loop, Ctrl-C to stop
daylapse status                  # frames today, newest frame age, effective interval
daylapse build                   # today's frames → ~/Videos/daylapse/daylapse-YYYY-MM-DD.mp4
daylapse-gui                     # tray icon plus the control window
```

## Exporting a note or a card

**File → Export…** (`Ctrl+E`) lists your notes and cards, newest first. Pick one and a shape:

| Shape | What you get |
|---|---|
| **PDF** | an A4 page per two slides: title, the paragraph that opens the note, then each slide with its sentence. A card becomes one page: the image and its paragraph |
| **HTML** | one self-contained file — the images are embedded, so it opens anywhere with no folder beside it |
| **Markdown** | the note as it stands, or a one-line page for a card |

The destination is shown before anything is written, and the file lands next to its source.

## Menus

There is no button bar: capture, the panes, tasks and the settings all live in these menus, and
the only chrome above the panes is a single row — **the date you are looking at and the find box**. The status bar carries a coloured dot and a word (capturing, paused, stopped) that you
cannot click by accident: pause is `Ctrl+P` or **Capture → Pause**.

The pane shows one action for the mode it is in, so choosing a document is a menu act:

| Menu | What is there |
|---|---|
| **File** | **Export…** (`Ctrl+E`); open the archive or the notes folder; quit |
| **Edit** | **Crop frame…** (`Ctrl+K`); delete frames; clear the selection; **Settings…** (`Ctrl+,`) |
| **Create** | **Note…** (`Ctrl+N`), **Card…** (`Ctrl+Shift+N`) — both open the picker |
| **Capture** | start, pause, stop |
| **View** | frames, collages, **tasks**, zoom |
| **Help** | keyboard shortcuts, about |

## Picking slides from a time range

Choosing slides by scrolling the frames list means clicking each one to see what it holds. Both
documents have a second way in — **Note → New note from a time range…** or **Card → New card from
a time range…** — which is two steps:

1. **A date, a start and a length.** `2026-12-12 · 10:00 · for 60 min` is how a session is
   remembered; the five preset buttons cover 30 to 180 minutes, and a class that runs past
   midnight works because the window counts instants, not days. `max frames` (120 by default,
   up to 300) caps how many thumbnails are drawn; the counter always says how many the range
   really holds. Tick the slides you want.
2. **The document's own fields.** A note shows every chosen slide as a thumbnail with a sentence
   field beside it, **↑ ↓** to change its place on the page, **Crop** to trim that slide for the
   page, and **Annotate** to put an arrow or a label on it. A card asks for a name and the
   paragraph printed under it.
3. **Compose.** For a note: **1, 2 or 3 slides per row**, with one paragraph under each row — course
   slides are made for a phone, so two or three fit side by side and a single paragraph can speak
   for the row. The row text starts from the sentences you already wrote. For a card: the grid as
   it will be drawn, with the numbering and date/time switches.

**Back** returns a step without losing anything you typed.

Cards are made here and only here; the pane no longer carries a card workspace of its own.

The two documents never share step two: their fields and purposes are different, and each will
grow more of its own.

## Settings

**Edit → Settings…** (`Ctrl+,`) holds the values that do not belong in the day-to-day chrome:

| Group | Fields |
|---|---|
| Capture | every N seconds, frame width, archive folder |
| Notes | notes folder, image width, image quality |
| Collages | card width, card quality |

The interval and frame width also sit on row 1, because they change during the day — both write
the same setting, so the two never disagree. Folders are created when you save.

## Making a card of slides

A **card** is one image holding the slides that matter, three per row — a recap of a course or a
session that fits on one screen. Select the slides you want, then **Edit → Create collage from
selection** (`Ctrl+Shift+N`). The preview pane becomes the grid:

```
 Back   [ Name this card ]   ☑ numbers   ☐ times   [ Create collage ]
 ┌────────┬────────┬────────┐
 │ ①      │ ②      │ ③      │   click  → that slide becomes current in the strip
 ├────────┼────────┼────────┤   dbl-click → crop this cell
 │ ④      │ ⑤      │ (blank)│
 └────────┴────────┴────────┘
```

- **Any number of slides works.** 1–3 gives one row of three, 4–6 two rows, 7–9 three rows; cells
  you did not fill are drawn as quiet outlines.
- **Order is the strip's order**, left to right, top to bottom. The numbers in the corners are
  drawn into the image, so "slide five" is unambiguous later.
- **`numbers`** prints that order; **`times`** prints each slide's **date and time** in its
  corner — a card read later still says which day it came from. Both are
  checkboxes because they are states: flip one and the grid updates, flip it again to go back.
- **Double-click a cell to crop it.** The crop applies to the card only; the frame in the archive
  and anything made from it stays whole.
- **Create collage** writes `collages/YYYY-MM-DD <your title>.jpg`, with a `.json` beside it
  holding the cells and crops so the card can be rebuilt at another width. An existing name gets
  `-2` rather than being overwritten.

## Annotating a slide and writing its sentence

Select frames as usual. Under the strip, a row appears for the **current slide**:

```
Slide 2 of 4   [ one sentence for this slide … ]   [ Annotate… ]   [ Paragraph… ]
```

- **The sentence** lands directly under the picture in the note. Blank slides keep the `- `
  line, so you can still write later.
- **Paragraph…** opens the note: a few lines at the top, above the first slide.
- **Annotate…** opens the slide in a window over the whole screen, with the wheel to zoom.

In the annotate window:

| Control | What it does |
|---|---|
| **↗ Arrow** | drag from tail to head; click again to put the tool away |
| **T** | click the spot, then type the label |
| **Hand / Script / Sans** | handwriting, a second hand, or the plain UI face |
| **Text** | colour of the ink — used by arrows too |
| **Plate** / **no plate** | a filled plate behind the writing, or write straight on the slide |
| **↶ Undo** | remove the last mark |
| **Done** / **Cancel** | save, or leave the file untouched (`Esc` cancels) |

After a mark is placed the window returns to **Move** — the hint line in the toolbar says so.
In Move:

- drag a label to reposition it, or **drag the small square at its bottom-right corner to make
  the writing bigger or smaller** (the plate follows the text);
- drag an arrow's white end-handle to aim it again, or its shaft to shift the whole arrow;
- **`←` `↑` `→` `↓` nudge** the selected mark a pixel at a time (hold `Shift` for ten);
- click a mark to select it, then `Delete` to remove it.

Marks are stored as data in `<notes dir>/annotations/<frame>.json`, so nothing is drawn on
the archive frame, a mark can be undone, and the note is rendered fresh from the original. One
slide can carry as many arrows and labels as it needs.

Annotated slides are copied as JPEG at quality 88 (196 kB on a dense 1280-wide screen, against
128 kB for the same slide unmarked). `note_annotated_format=png` keeps the writing perfectly
crisp at about 451 kB a slide.

Two faces, `hand` and `script`, ship in `assets/fonts/` under the OFL licence, and
`make install` puts them in `~/.local/share/daylapse/fonts` so the panel and the note renderer
draw the same glyphs.

## Deleting frames

Press **Edit** on the frames header. Every row grows a **checkbox**, and ticking boxes is how
you pick — **clicking a row's text previews that frame without selecting it**, so you can look
before you choose. `Select all` / `Invert` tick in bulk; `Shift`+click and `Shift`+`Up/Down`
extend a run. `Delete` then asks
once, with two exits:

- **Move to trash** — the default. Files go to `<archive>/.trash/<day>/`, recoverable, and the
  index drops their rows, notes and search text.
- **Delete permanently** — unlink, for something that must not stay: a password on screen, a
  card number. No undo.

The trash folder sits beside `frames/`, never inside it, so a trashed day never shows up in the
day selector. Finish with **Done**.

Edit mode holds its ground while capture continues: a new screenshot arriving does not clear
your ticks, and after a delete the cursor lands on the frame that sat before the one you removed
rather than jumping to the newest.

## Cropping a frame

Press **Crop** in the preview header and a rectangle is already there, sitting on the picture
with **eight handles** — four corners, four edge midpoints. Drag a handle to resize, drag inside
it to move it, drag outside to start a new one. The rest of the frame dims, and a row offers
**Save**, **Save+** or **Cancel** with the size in image pixels. `Esc` clears the selection.

- **Save** replaces the frame in place at quality 92 and reloads the preview. The day's text
  index still describes the old picture, so re-index the day when convenient.
- **Save+** keeps the frame and writes the crop beside it as the next second, ready to label
  immediately (the label command creates the database row from the frame's own name) —
  `20261211-165601.jpg` after `20261211-165600.jpg` — so it lands directly after its source in
  the list without breaking the naming scheme.

## A set of frames, as a page

Select two or more frames and the preview pane offers an ordered filmstrip plus a title
field. Drag the cells (or `Alt`+`Left/Right`) to set the order, and use the `×` in a cell's
corner to drop a frame from the set, `Suggest (beta)` proposes a
spread of six using the collage's selection, and `Create note` writes:

```
04 Notes/2026-12/2026-12-11 1939 Kafka rebalancing.md
04 Notes/2026-12/attachments/kafka-rebalancing-01-1939.jpg
```

The page is a source note: frontmatter, one line asking what you expect to remember, then
per frame a heading with its time and window title, the image, and an empty line for your
own sentence. Images are downscaled copies (about 60 % smaller) so the folder can be
dropped into a vault as it is; `--copy-mode original` keeps the full-size frame instead.

From a shell, without the panel:

```bash
daylapse-index bundle --title "Kafka rebalancing" --day 2026-12-11 \
  --frames f1.jpg,f2.jpg,f3.jpg --out "$HOME/Obsidian/Vault/04 Notes"
```

The set stays open while you look around: clicking a cell or using the arrow keys moves the
picture without dropping the selection. It closes when you pick a single frame in the left
pane, press `Esc`, press `Clear`, or write the page.

Links default to Obsidian's `![[file.jpg]]`; `--link-style markdown` writes
`![](attachments/file.jpg)` for other editors. The folder is configurable as `notes_dir`
in `~/.config/daylapse/config`, or from the panel's menu (`Notes folder…`). If the folder
is not already a `YYYY-MM` directory, the note lands in `<folder>/YYYY-MM/`.

## Commands

| Command | What it does |
|---|---|
| `daylapse capture` | take a frame every interval, aligned to the wall clock; skips locked screen |
| `daylapse build [YYYY-MM-DD]` | render one day's frames to an MP4 |
| `daylapse status` | today's frame count, age of the newest frame, disk use, settings in effect |
| `daylapse search "words"` | when did I…? matching sittings with timestamps, durations and frame counts |
| `daylapse index [--day D \| --all]` | OCR new frames into the text database; `--full` also reads the whole frame |
| `daylapse db` | what the index holds: frames, changed frames, apps |
| `daylapse note [--frame F] [TEXT]` | write, replace or clear a note on a moment (or the day) |
| `daylapse notes [--day D]` | list notes |
| `daylapse todo add "text"`, `daylapse todo done N` | tasks; `- [ ] text` in a note does the same |
| `daylapse todos [--all]` | open tasks |
| `daylapse export [YYYY-MM-DD]` | write the day's markdown log |
| `daylapse collage [YYYY-MM-DD]` | nine distinctive frames of the day in one labelled image |
| `daylapse slot add "09:00-10:00 text"` | a planner entry for a block of time |
| `daylapse slot ls [--day D]`, `done N`, `undone N`, `rm N`, `edit N "10:00-11:00 text"` | the planner from a shell |
| `daylapse label --frame PATH --text "what it was"` | rename one frame's line |
| `daylapse note --day D --text "summary"` | the day's summary, shown on its collage row |
| `daylapse doctor` | check the current session: desktop, grabber candidates, which one produces a usable frame |
| `daylapse size` | disk use per day |
| `daylapse config` | show effective settings and the config file path |
| `daylapse config set <key> <value>` | write one setting to the config file |
| `daylapse help` | short usage |

Flags on `capture` and `build`: `--interval SECS`, `--fps N`, `--grabber TOOL`, `--dir PATH`, `--out PATH`. Flags apply to that run only.

## Search the archive

The top strip of a frame holds what the screen was about: window title, tab title, address bar. That strip is 14 percent of the height, and reading it costs about a third of a second, which is why the index is cheap enough to keep up with capture.

```bash
daylapse search "platform engineering"
daylapse search "thesis" --day 2026-12-10
daylapse search "coursera" --since 1796000000 --limit 30
daylapse search "invoice" --json | jq '.sessions[0]'
```

```
18 sessions, 116 frames match "platform engineering"
  Dec 10 12:48–12:55    7 min    8 frames  university.platformengineering.org/…
  Dec 10 17:53–18:23   30 min   25 frames  university.platformengineering.org/…
```

The answer is sittings, not screenshots: matching frames are grouped into spans, a gap of more than five minutes starts a new one, and the site or application is printed beside it. A query is a list of words; `word*` is a prefix match, `-word` excludes.

The panel does the same query. Type into the search bar, or run `daylapse-gui --search "platform engineering"` from a hotkey: results replace the frame list, each row shows the span, the duration and the frame count, and picking one loads that frame and moves the timeline to its day. **Back to day** or Escape returns.

What the index can and cannot see:

| Indexed by default | Indexed with `--full` | Not indexed |
|---|---|---|
| window title, tab title, browser URL | the text of the whole frame | anything you never had on screen |
| application class on Plasma (focus log) | | text in images, video, or tiny UI fonts |

Full-frame OCR costs about 1.9 s per frame and garbles small interface text, so it is opt-in per day and useful mainly for documents with large type. Titles and URLs carry most of the recall in practice.

Cost measured on this repository's own archive: 363 frames indexed in 88 seconds, of which 120 reused the previous frame's text because the screen had not changed. A day of text is about 1 MB; the database held a year's worth of frames in single-digit megabytes.

The indexer runs inside the capture loop for each new frame, niced, and never fails the capture: if `tesseract` is missing the frame is still recorded and the video still builds.

## Labels and tasks

The archive says what was on screen. The label says what it meant, and it is the only text you type.

- **Rename a frame** — double-click its row: a field opens over the text after the time. Enter or clicking away saves, Esc cancels, an empty field restores the automatic title. The words are stored in `frames.label` and outrank the OCR title, the site and the application everywhere: the list, the preview caption and the day export.
- **A repeated title is written once.** A run of the same label appears at the frame where it starts; the rows under it carry only their time, so a change of window is the only thing that draws the eye.
- **Tasks live in the label.** A line of the form `- [ ] something` inside the label becomes a task, `- [x]` closes it, and **Tasks (N)** lists them with checkboxes. Because the label is one line, one label carries one task; keep the sentence short or add the task to a planner entry instead.
- **✎ Edited** filters the day down to the frames you have written on. Machine titles never appear there, so the filter answers "what did I mark as worth remembering".

```
daylapse label --frame ~/Videos/daylapse/frames/2026-12-11/20261211-114400.jpg --text "Ribbon work: two lanes"
daylapse label --frame PATH --text "- [ ] send the screenshots"
daylapse label --frame PATH --text ""            # clear, back to the automatic title
daylapse todos
daylapse export 2026-12-11        # → ~/.local/share/daylapse/notes/2026-12-11.md
```

The export writes the day note (if one was set from a shell with `daylapse note --day`), the tasks as markdown checkboxes under **Tasks**, the planner entries under **Planner**, and every labelled frame under **Labelled frames** with its time and an embed.

Older archives may carry notes written before this: they still exist in the database, still match search, and the pencil marks the frames that have one. Nothing is deleted, and `daylapse note` remains available for a day-level sentence.

## The collage pane

**Collage** in the control row turns the list into the days you have collages for:

```
Daily collage (5)
2026-12-11  Recap of the day: built the search la…
2026-12-10  Planning day: ribbon, planner state…
2026-12-09  Course day: platform engineering …
2026-12-08  Reading day: papers on knowledge …
2026-12-07
```

- One row per `collages/YYYY-MM-DD.png`, newest first. Selecting a row shows that day's collage in the preview pane.
- **Double-click a row** to write the day's summary in place; the same row text is the day note, so it matches `daylapse note --day`, appears in `daylapse export`, and is searchable. Empty text keeps the old summary; clearing is right-click → **Clear the day summary**.
- **Right-click** a row for **Rebuild this collage** (regenerates the PNG after the day filled up) and **Open the image**.
- **Frames** switches back to the minute-by-minute list, which is the default. The All / Edited filters belong to the frames pane and hide while collages are showing; the day selector stays in place in both panes and picks that day's collage row, so the row of buttons never slides sideways.
- **A day without a collage still has a row.** The list is the union of days with frames and days with collages, so nothing silently disappears. Entering the pane builds the viewed day's collage first, then any other missing one (six at a time, newest first); a remaining unbuilt day shows `no collage yet`, and selecting it builds it before the preview appears.

Scripting: `daylapse-gui --pane=collage|frames`.

## The planner ribbon

The bottom strip carries two lanes on one time axis: what the screen did, and what you meant to do.

```
 day A                     day B (today)
 ├─────────────────────────┼──────────────────────────┤
 │ ▬▬▬▬  ▬▬▬  ▬▬▬▬▬▬▬▬▬▬▬▬  │      ▬▬▬▬▬▬  ▬▬▬     │  capture, 14 px, read only
 ├──┬──┬──┬──┬──┬──┬──┬──┬──┼──┬──┬──┬──┬──┬──┬──┬──┤  30-minute cells
 │  │▭ Udemy course  ▭│    │  │▭ Lunch break ▭│      │  planner, 30 px, editable
 └──┴──┴──┴──┴──┴──┴──┴──┴──┴──┴──┴──┴──┴──┴──┴──┴──┘
     every vertical line is 30 minutes at 60 px per hour
```

- **Hover shows the slot.** The half hour under the pointer is outlined, carries a small dark chip with its range (`12:00–12:30`), and the same range appears in the ribbon's toolbar, so a lane of forty cells can be aimed at without counting grid lines. Hovering an existing entry reports its own span instead.
- **Scroll** with the wheel over the ribbon (one hour per notch), `Shift+wheel` for a day, or drag the scrollbar. Seven days back and seven forward are on the axis, so next week is reachable before it happens.
- **Click an empty cell** to start an entry; **drag across cells** to cover a longer block. The field opens inside the cell you picked, showing the range as its placeholder.
- **Enter** saves, **Esc** cancels, leaving the field saves. An entry with empty text deletes itself, and a click with no drag covers the half hour you clicked.
- **Type the range in the box** if that comes naturally: `06:00 - 06:30 testing slot` sets the block to 06:00–06:30 and keeps `testing slot` as the label. A range with equal ends (`06:00 - 06:00`) is refused rather than stretched across the day; `23:30 - 00:30` is read as crossing midnight.
- **Click an entry** to select it: it takes a highlight ring and the keyboard, and **← / → move it by 15 minutes**. **Double-click** to rewrite its text; anything more precise, or a bigger jump, is a retype of the time: `13:00 - 14:00 lunch` sets it outright.
- **Right-click** an entry to mark it **done**, **missed**, or back to **planned**, to edit, or to delete it. `Ctrl+D` toggles done on the selected entry, and also works while its editor is open. A right-click on empty ribbon offers **New entry here**.
- **Three states, three looks** — planned is a dashed green outline, done is solid green with a check, missed is solid muted red with a cross. Missed is for a plan that did not happen; it is not the same as one still ahead, which is why it has its own state rather than a cleared flag.
- Entries are free text with a time range, so `- 9:05 - 9:50 call with Sheeba` is stored at 09:05, not rounded to the half hour. Overlaps are allowed and nothing complains, which matters when a meeting and a task genuinely run parallel.

Planner entries live in `slots` in the same SQLite file, are indexed for search, and are written into the day export in Day Planner form:

```
daylapse slot add "09:00-10:00 Udemy course"
daylapse slot add "13:00-14:00 Lunch break" --day 2026-12-12
daylapse slot ls --day 2026-12-11
daylapse slot state 4 done       # planned | done | missed
daylapse slot move 4 -15         # shift by minutes; the arrows call this
daylapse export 2026-12-11      # contains "- 09:00 - 10:00 Udemy course ✓"
```

## The day collage

One image, nine moments, so a day can be looked at instead of scrubbed:

```
daylapse collage            # today          → ~/Videos/daylapse/collages/2026-12-11.png
daylapse collage 2026-12-10 --cells 12 --cols 4 --width 800
daylapse collage 2026-12-10 --list     # the picks, no image
```

Selection uses the 16×16 fingerprints already in the database, in three steps: runs of an unchanged screen collapse to one moment, the day splits into equal-count ninths, and each ninth contributes the frame that looks least like the frames already chosen. A tie-break prefers a window or site that has no cell yet, so a varied day does not return nine photographs of the same browser tab. A day genuinely spent in one window will produce nine views of that window, which is the honest answer.

The result is a 3×3 grid with the capture time and the site or window title burned into each cell, and a header carrying the day, the frame count and the span. It takes about 2 s for a 363-frame day.

Two ImageMagick traps, both handled in the script and worth knowing if you port it: version 7 needs `magick`/`magick montage` where version 6 used `convert`/`montage`, and `-annotate` silently draws nothing when the default font cannot be loaded — the script passes a real font file it finds on the system instead of a font name.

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
width=1600
display=current
# notes_dir=/home/you/Videos/daylapse/notes
# note_max_width=1280
# note_quality=75
# dir=/home/you/Videos/daylapse/frames
# out=/home/you/Videos/daylapse
```

| Key | Default | Meaning |
|---|---|---|
| `interval` | `60` | seconds between frames; whole seconds, minimum 1 |
| `fps` | `12` | playback frame rate for the day video |
| `grabber` | `auto` | `auto`, `spectacle`, `grim`, `maim` or `gnome-screenshot` |
| `width` | `1600` | width of each captured frame; `0` keeps the screen's own size. Also on the panel as a dropdown (1280px / 1600px / 1920px / Screen) |
| `display` | `current` | `current` captures the monitor you are working on; `all` captures the whole desktop in one image |
| `notes_dir` | `<archive>/notes` | where note pages and their `attachments/` go |
| `note_max_width` | `1280` | width of the images copied into a note |
| `note_quality` | `75` | JPEG quality of those copies |
| `dir` | `~/Videos/daylapse/frames` | frame root; one `YYYY-MM-DD` directory per day |
| `out` | `~/Videos/daylapse` | where `daylapse-YYYY-MM-DD.mp4` files go |

Environment variables `DAYLAPSE_INTERVAL`, `DAYLAPSE_FPS`, `DAYLAPSE_GRABBER`, `DAYLAPSE_WIDTH`, `DAYLAPSE_DIR`, `DAYLAPSE_OUT` and `DAYLAPSE_CONFIG` work anywhere, which is convenient for a one-off run or a container test.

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
│ [▶ Start] [⏸ Pause] [⏹ Stop] Capturing   60 s · 4 s ago   [Tasks (4)] [Frames] [Collage] [2026-12-11 ▾] [⏱ 60 s] │
│ [📁]  when did I… course, document, site (Ctrl+F)                          [Search] │
│ Search: [ when did I…                    ]              [Search]                  │
├───────────────────────┬──────────────────────────────────────────────────────────┤
│ Frames today    All ✎ │ Preview                                                  │
│   09:14 Hermes — …    │   ┌────────────────────────────────────────────┐         │
│ ✎ 09:15 Konsole — …   │   │            selected frame, scaled          │         │
│   09:16 Chrome — …  ◄ │   └────────────────────────────────────────────┘         │
│   09:17 Chrome — …    │   09:15 · 41 of 63 · Konsole — build log                 │
│                       │ Note for this frame      - [ ] text becomes a task       │
│                       │ [ what happened here…                                 ]  │
├───────────────────────┴──────────────────────────────────────────────────────────┤
│ Today — 2026-12-11, first frame 00:31            [Today] [Fit day] [−] [+]       │
│ 2026-12-10                      2026-12-11                                       │
│ ◀── scroll ──────────────────────────────────────────────────────────────────▶    │
│ ▬▬▬▬▬  ▬▬▬▬▬▬▬▬▬▬  ▬▬▬▬  ▬▬▬▬▬▬▬▬▬    capture, 14 px                           │
│ ▭ Udemy course ▭  ▭  ▭ Lunch break ▭       planner, 30-min cells                 │
│ 00   02   04   06   08   10   12   14   16   18   20   22                        │
└──────────────────────────────────────────────────────────────────────────────────┘
```

- **Control row** — one line: Start / Pause / Stop (pause sends `SIGSTOP`, resume `SIGCONT`, stop shuts the unit down), the state word in red, amber or plain, the interval and the age of the newest frame, **Tasks (N)** with the open count, **Frames** / **Collage** to switch the list pane, the day selector, and the interval box, which writes `interval` to the config and restarts the service so it applies. The grabber name and the full path sit in tooltips, which is what let eight controls share one line and gave the panes back a row of height.
- **Find row** — a **Folder** label with an icon that opens the archive root (`~/Videos/daylapse`, holding frames, collages and notes; the tooltip is the full path), then the search box and **Search**. The box starts under the **All** chip of the frames header and follows the splitter when the column is dragged, so the search row lines up with the list it searches.
- **Search row** — a query box for the archive (Ctrl+F). Results replace the frames list: each row is a sitting with its span, duration and frame count, and the site or application underneath. Selecting one shows that frame and moves the timeline to its day; **Back to day**, Escape, or Enter on an empty box returns to today.
- **Frames pane** — one row per frame: capture time and what the screen was about, as `Title (app)` — the window title from KWin when it is informative, the tidied OCR line otherwise, with the application named in parentheses (`… (browser)`, `… (hermes)`). Window classes are humanised, and `~/.config/daylapse/apps.conf` can map your own (`class = Name`). A run of the same title is written once, at the frame where it starts; the rows under it keep only their time, so a change of window is the only thing that draws the eye. Double-click a row to rewrite that text in place: Enter or clicking away saves, Esc cancels, an empty field restores the automatic title. The same Esc rule holds in the planner's inline editor: it closes without writing, whether or not the time range was typed into the box. A pencil marks frames that carry a note, and the `All` / `✎ Edited` buttons filter the day. Up and down arrows walk the day; the preview's double-click opens the full image. The column holds a 10 px margin from the splitter and drags between 320 and 760 px: pull it wider for a long annotation and the preview gives up the space, pull it narrow when the image matters more. The width is remembered in `~/.config/daylapse/gui.ini` and restored on the next start.
- **Playback** — `⏮ ◀ ▶ ⏭` and a speed dropdown (1, 2, 4, 8, 16 frames per second, starting
  at 1) sit in the middle of the preview's title row. `◀` runs the day backwards, the mirror of `▶`;
  while either is running, pressing the other turns the day around where it stands. `▶` runs the day like a film: the frames list steps,
  the preview changes, the current row stays centred, and the ribbon keeps a **dotted**
  line with its `HH:mm` at the frame being shown — carrying `◀` when the day runs
  backwards — separate from the solid line you move by hand and from the amber line that
  is the real clock. `⏮` and `⏭` step one frame
  without running. Playing from the last frame starts the day again.
- **Preview pane** — the selected frame, captioned with its time, position and label, with **− / Fit / +** at its top right. Fit draws the frame inside the pane; above 100% the image is clipped and dragging inside it pans, with the pan clamped so it cannot be lost off an edge; below 100% it sits smaller in the middle. `Ctrl+wheel` over the image zooms as well, and the caption carries the percentage whenever it is not fitted. Double-click opens the full image.
- **Ribbon** — fourteen days on one axis at the bottom of the window, scrolled horizontally. The upper lane is read-only: blue where frames were captured, amber where capture was paused, empty where the laptop was idle or asleep. The lower lane is the planner, divided into 30-minute cells. Click the capture lane to jump the frame list to that minute — on any day in the fortnight, which also switches the panel to that day; click an empty cell to type an entry; click an entry to select it and double-click to edit it. `Today` jumps to today and fits 00:00 to 24:00 across the window at whatever width it has; `Fit day` toggles that fit against 60 px per hour; `Ctrl+wheel` zooms, `Shift+wheel` jumps a day. The ruler labels each day's end as 24, so a fitted day reads 00 … 24 with no guessing.
- **Tray icon** — dark badge with a red dot while capturing, amber when paused, grey when stopped. A click toggles the window; the menu offers Start, Pause, Stop, Open frames folder, Tasks, Show window and Quit. Closing the window leaves it running in the tray.

The panel writes pause and resume stamps to `~/.local/share/daylapse/events.log`, which is where the amber pause strips come from. A pause issued with `systemctl` from a shell leaves no stamp and shows up as an ordinary gap.

Scripts and shortcuts can use the same actions without the window:

```bash
daylapse-gui --action=start|pause|resume|stop
daylapse-gui --search "platform engineering"   # open the panel with a query
daylapse-gui --search ""                       # drop the filter, back to today
daylapse-gui --tasks                           # open the task list
daylapse-gui --note "text for the current frame"  # alias for --label
daylapse-gui --label "what this frame was"        # rename the selected row
daylapse-gui --label-edit                         # open that field for the selected row
daylapse-gui --slot "13:00-14:00 write the recap"  # open the planner editor on today
daylapse-gui --zoom=fit|60                        # whole day, or 60 px per hour
daylapse-gui --slot-state "13:05 done"            # same action as the right-click menu
daylapse-gui --slot-select "13:05"                # put the keyboard on that entry
daylapse-gui --day 2026-12-09                     # open on a day, or pick its collage
daylapse-gui --frames-width 620                   # same as dragging the handle
daylapse-gui --hidden                          # start minimised to the tray
```

The panel is a user unit of its own (`daylapse-gui.service`), enabled into `graphical-session.target`: it starts with the graphical session, restarts within five seconds if it dies, and does not depend on anything else you happen to have running. Starting it from a shell still works, and a second launch hands its request to the unit's instance over the socket and exits.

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

## Future enhancement

Two changes are designed but not built, written up in [docs/FUTURE.md](docs/FUTURE.md)
with the measurements behind them.

**A plain-file archive, with the database as a cache.** Today a row in the database holds
an absolute path to a screenshot, which is why moving machines needs `daylapse-move` to
rewrite a prefix. If each day carried a `day.json` beside its frames — titles, OCR, labels,
notes, planner, tasks — a frame's identity would be its day folder and timestamp, the
archive would be relocatable by simply copying folders, and a lost database would cost a
rebuild rather than data. The first step is cheap: `daylapse export --json` writing those
files from what the database already holds, leaving the storage engine alone.

**What to keep over years.** One frame is 253 kB, a day at today's cadence is 87 MB, and
two years is about 63 GB. Zipping a day of JPEGs saves only 21 % — they are already
compressed. Recompressing to 1 280 px and quality 70 saves 62 %; keeping only the daily
collage (1.5–2.2 MB) and the text saves 97 %. The collages are the durable picture: nine
moments a day, about 0.7 GB a year, and the natural thing to attach to a journal entry.
Day videos are a command-line extra that nothing depends on and are not part of this plan.

## Portability

Capture is Linux-only: it drives a systemd user unit and a desktop grabber. The panel builds wherever Qt 6 does, and everything it shows comes from the frame directory. `docs/PORTABILITY.md` has per-distribution install steps, the measured Ubuntu 24.04 result, the Windows assessment and what a port would need.

## Journaling

Three ways out of the archive, in increasing effort:

1. **Scrub the timeline and read the frames** — the fastest way to remember a day.
2. **Note as you go, export at the end** — `daylapse export` writes one markdown file with the day note, the tasks and every annotated frame with its time.
3. **`daylapse build`** — the day video, still one command, no panel widgets. Handy for a quick skim of a busy day, and the only artifact that survives pruning the frames.

A day of frames answers "what was on screen at 14:20". A window log answers "how long was I in the editor". [ActivityWatch](https://activitywatch.net/) covers the second question; on Wayland it bundles a watcher that reads the active window through a KWin script on Plasma, a wlroots protocol on Hyprland and Sway, and a GNOME Shell extension on GNOME. Run both and the journal entry writes itself.

## One screen, or several

`display=current` (the default) captures **the monitor you are working on**, using
`spectacle -m`. With a single screen that is the whole picture and nothing changes. With a
second screen attached it is the difference between a frame you can read and one where each
screen's text is half size, because `display=all` gives one image of the entire desktop
(`spectacle -f`) — a 3840-wide canvas for two 1920-wide screens, which the `width` setting
would then shrink to `1600` across both.

`grim`, `maim` and `gnome-screenshot` have no per-monitor switch. On one screen they are
equivalent; on two they capture everything and say so in the log. `spectacle` is the grabber
to rely on for `display=current`.

## How big are the frames

One 1920-wide frame at the grabber's quality is **279 kB** on a mixed working day, and a day
at 60 s cadence is about 87 MB. Width is the lever with almost all of the effect:

| width | one frame | a day at 330 frames | still readable |
|---|---|---|---|
| 1920 | 214 kB | 71 MB | everything, including a dense sidebar |
| **1600** (default) | **166 kB** | **55 MB** | interface text, comfortable |
| 1280 | 114 kB | 38 MB | interface text, with some effort |
| 1024 | 81 kB | 27 MB | big slide text only |

Frames are captured once and can always be shrunk later — never enlarged — so the default
sits above what any single use needs. When a diagram has small labels, switch the dropdown
to 1920 for that session; it writes `width` and restarts capture.

Note images are a separate setting: `note_max_width` 1280 at quality 75 turn a 279 kB frame
into about 114 kB, which is the right size for a page you read for recall.

## Privacy

A day of frames contains typed passwords, bank pages, private messages and medical results. The frames stay in `~/Videos/daylapse` on your disk, and `daylapse build` output is as sensitive as the frames. Keep a retention window you actually honour: `daylapse size` reports per-day usage and nothing is deleted automatically.

The text index is smaller and just as revealing in a different way: `~/.local/share/daylapse/daylapse.db` holds every window title and address you visited, and `focus.log` holds the same as plain lines. Both are readable by anyone who can read your home directory. Deleting the database costs only the re-indexing time; deleting frames leaves the text behind, so clear both when you clear a period.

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

**Search returns nothing for a word you know was on screen.** The default index only reads the top strip, so it knows titles, tabs and addresses, not body text. Try the site or document name instead, or index a day deeply: `daylapse index --day 2026-12-10 --full --force`, which reads whole frames at about 1.9 s each.

**Search says there is no index.** Run `daylapse index --all` once to backfill the archive; capture only indexes new frames. `daylapse-index doctor` reports whether `magick` and `tesseract` are installed.

**Plasma records no window titles.** Check the receiver and the script separately: `systemctl --user status daylapse-focusd` and `qdbus6 org.kde.KWin /Scripting org.kde.kwin.Scripting.isScriptLoaded daylapse-focus` (should print `true`). Titles fall back to OCR when either half is missing.

## Repository layout

```
bin/daylapse              the capture loop, frame store and video build
bin/daylapse-index        OCR, fingerprints, sessions and search (python3, stdlib only)
bin/daylapse-move         carry text, config and screens to another machine
gui/daylapse-gui.cpp      Qt 6 Widgets tray panel (single file, no moc)
focusd/daylapse-focusd.cpp D-Bus receiver for window titles (Plasma)
kwin/daylapse-focus/      KWin script that reports the active window
desktop/daylapse.desktop  launcher entry
systemd/                  user units for capture and the focus receiver
examples/daylapse.conf    annotated settings file
docs/screenshot.png       the panel in use
docs/PORTABILITY.md       per-distribution install, Windows and macOS assessment
docs/MOVING.md            carrying an archive to another machine
docs/FUTURE.md            designed and not built: plain-file archive, retention over years
SPEC.md                   the agent-facing specification: contracts, decisions, pitfalls
Makefile                  build, install, clean
```

## License

MIT. See [LICENSE](LICENSE).
