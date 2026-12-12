# daylapse — build specification

A handover document. It states what the program must do, how it is put together, and
why each decision was made the way it was. Someone reading only this file should be
able to modify, extend or rebuild the code without breaking its promises.

Written 2026-12-11 against **v1.16.5**. When the code and this document disagree, the
code is the accident and this document is the intent: reconcile them, and change
whichever is wrong in the same commit.

---

## 0. How to use this document

**Screenshots drift.** The pictures in section 8.0 were captured at the version named
above and the interface keeps changing, so treat a screenshot as an illustration of the
layout rather than as a specification of it. When a caption and the running program
disagree, the program is right; re-run `ci/demo-shots.sh` to refresh the set.

**If you are an agent picking this up cold**, read sections 1–4 and 9 before touching
anything. They carry the promises and the interaction contract. Then:

1. Run `make && make install` and confirm the three units below are `active`.
2. Read `README.md` for the user-facing surface; this file does not repeat it.
3. Change one behaviour per commit, tag it, and put the reason in the commit body.
4. Verify with evidence, not with "it should work" — section 15 says what counts.

**Writing rules for this repository.** Commit bodies and this file explain *why*; the
README explains *what*. No marketing language, no claims about behaviour that was not
observed. If a thing was not exercised, say so in the commit body and in section 17.

---

## 1. What daylapse is

A daily record of a screen. It takes a screenshot every minute, keeps the frames as
JPEG files, reads the top strip of each frame with OCR (optical character recognition)
into SQLite with full-text search, and puts a panel on the desktop that shows the day
as a list of moments with an image preview and a one-line comment per frame.

Under the list sits a **ribbon**: one horizontal axis carrying what was captured and
what was planned, so a plan and the screen it produced sit on the same line.

Every artefact is local. There is no network code in any of the three programs.

**Who uses it.** One person, on one laptop, in one timezone (Asia/Kolkata). The design
tolerates other timezones but has only been exercised in IST (UTC+05:30).

---

## 2. Non-negotiable constraints

These came from the user directly. Breaking one is a defect, not a design choice.

| # | Constraint | Why it exists |
|---|---|---|
| C1 | **No network code anywhere.** No telemetry, no sync, no upload. | The archive is a record of a person's screen; it never leaves the machine. Do not add a feature that posts, fetches or phones home. |
| C2 | **Video building stays on the command line.** No Build button, no video list in the panel. | The user runs `daylapse build` himself when he wants a day as a file. A GUI button invites accidental long jobs. |
| C3 | **The panel never owns a capture loop.** It drives `systemctl --user` and signals only. | Two capture loops would double the archive and fight over filenames; the systemd unit is the single owner. |
| C4 | **Capture starts on its own; the panel is a viewer and editor.** | The record must survive the panel being closed, crashed or never started. |
| C5 | **Tasks are plain `- [ ]` / `- [x]` lines**, in a note or in a planner entry. | The user's own convention; anything else needs a separate task database and a second place to look. |
| C6 | **Times are typed; the arrow keys only nudge by 15 minutes.** | Typing `13:00 - 14:00 lunch` is exact and fast; arrows serve the common small correction. Nothing snaps a typed time to the half-hour grid. |
| C7 | **Deletion is the user's action.** The tools do not remove frames, notes, planner rows or collages on their own. | A journal that silently loses entries is worthless. Offer a command; let the person run it. |
| C8 | **A second panel launch hands over to the running one and exits 0.** | One archive, one window. Two panels would show two different days. |

---

## 3. System map

```
                      ┌──────────────────────────────────────────────┐
                      │  systemd --user                              │
                      │                                              │
  interval ──────────►│  daylapse.service      daylapse capture      │
  (60 s default)      │   Type=simple, Restart=always                │
                      │        │                                     │
                      │        ▼                                     │
                      │  spectacle / grim / maim / gnome-screenshot  │
                      │        │                                     │
                      │        ▼                                     │
                      │  ~/Videos/daylapse/frames/YYYY-MM-DD/        │
                      │         YYYYMMDD-HHMMSS.jpg  + index.tsv     │
                      │                                              │
                      │  daylapse-focusd.service                     │
                      │    ← KWin script daylapse-focus (D-Bus Note) │
                      │    → ~/.local/share/daylapse/focus.log       │
                      │                                              │
                      │  daylapse-gui.service                        │
                      │    panel: Qt6, single file, ~3.5k lines      │
                      └───────────────┬──────────────────────────────┘
                                      │ reads frames, writes DB rows
                                      ▼
     bin/daylapse-index  ──── OCR ────►  ~/.local/share/daylapse/daylapse.db
     (Python, stdlib + sqlite)            frames / frames_fts
                                          notes  / notes_fts
                                          todos
                                          slots  / slots_fts
                                          meta
```

| Piece | Language | File | Job |
|---|---|---|---|
| capture loop | bash | `bin/daylapse` | grab a frame every interval, detect the grabber, build videos, thin CLI |
| indexer | Python 3 stdlib + sqlite3 + ImageMagick + tesseract | `bin/daylapse-index` | OCR, search, notes, todos, planner slots, collages, export, JSON for the panel |
| panel | C++20, Qt6 Widgets + Network | `gui/daylapse-gui.cpp` | one window: search, frames list, preview, ribbon and planner, tray icon |
| focus logger | C++20, Qt6 DBus + Core | `focusd/daylapse-focusd.cpp` | receive window activations from KWin, append to `focus.log` |
| KWin script | JavaScript (KWin API) | `kwin/daylapse-focus/contents/code/main.js` | call `org.daylapse.Focus.Note(class, title)` on activation |
| units | systemd user units | `systemd/*.service` | run the three daemons in the graphical session |

Two programs write; the panel writes only through the indexer's CLI, never by opening
SQLite itself. That keeps one schema owner.

---

## 4. Runtime layout

| Path | Contents |
|---|---|
| `~/Videos/daylapse/frames/YYYY-MM-DD/` | the day's frames, `YYYYMMDD-HHMMSS.jpg`, plus `index.tsv` written by the capture loop |
| `~/Videos/daylapse/*.mp4` | videos built by `daylapse build` (never by the panel) |
| `~/Videos/daylapse/collages/YYYY-MM-DD.png` | one collage per day, built on demand |
| `~/.local/share/daylapse/daylapse.db` | SQLite: the index, notes, tasks, planner |
| `~/.local/share/daylapse/focus.log` | `epoch<TAB>window-class<TAB>title`, one line per activation change |
| `~/.local/share/daylapse/daylapse.png` | icon the panel writes into the icon theme on first start |
| `~/.config/daylapse/config` | capture settings: `interval`, `fps`, `grabber`, `dir`, `out` |
| `~/.config/daylapse/gui.ini` | panel layout preference: `framesWidth` |
| `~/.config/daylapse/apps.conf` | optional window-class → name map for rows: `class = Name` |
| `$XDG_RUNTIME_DIR/daylapse-gui.sock` | the panel's single-instance socket and IPC endpoint |

**Absolute socket path, deliberately.** Qt resolves a bare socket name against
`TMPDIR`, so a launcher, a terminal with `TMPDIR` set, and a systemd-started panel
would look in three different directories and start three panels. The path is built
from `XDG_RUNTIME_DIR` (falling back to `/tmp`).

**Stale socket rule.** After a killed panel the socket file remains. The launcher
retries the connection for about two seconds before taking over, so a crashed panel
does not turn the next launch into a second instance.

---

## 5. Data model

SQLite, WAL not required, one writer (the indexer), readers (the panel via CLI).

```sql
frames(id INTEGER PRIMARY KEY, day TEXT, epoch INTEGER, path TEXT UNIQUE,
       app TEXT, title TEXT, url TEXT, fp BLOB, changed INTEGER DEFAULT 1,
       full_ocr INTEGER DEFAULT 0, label TEXT NOT NULL DEFAULT '')
frames_fts(body, day UNINDEXED, epoch UNINDEXED, frame_id UNINDEXED, path UNINDEXED)
       -- fts5, tokenize='unicode61'

notes(id INTEGER PRIMARY KEY, day TEXT, epoch INTEGER, frame_path TEXT DEFAULT '',
      kind TEXT DEFAULT 'frame',            -- 'frame' | 'day'
      text TEXT NOT NULL, created INTEGER, updated INTEGER,
      UNIQUE(frame_path, kind))
notes_fts(body, day, epoch, frame_path, note_id)

todos(id INTEGER PRIMARY KEY, text TEXT UNIQUE, day TEXT, epoch INTEGER,
      frame_path TEXT DEFAULT '', done INTEGER DEFAULT 0,
      created INTEGER, done_at INTEGER)

slots(id INTEGER PRIMARY KEY, day TEXT, start INTEGER, end INTEGER,
      text TEXT NOT NULL, done INTEGER DEFAULT 0,
      created INTEGER, updated INTEGER,
      state TEXT NOT NULL DEFAULT 'planned')  -- 'planned' | 'done' | 'missed'
slots_fts(body, day UNINDEXED, slot_id UNINDEXED)

meta(k TEXT PRIMARY KEY, v TEXT)
```

**Invariants**

- `frames.day`, `notes.day`, `slots.day` are **local calendar dates as `YYYY-MM-DD`
  strings**, derived from the file's own name or from a `QDate`, never from
  `epoch / 86400`. In IST a `epoch / 86400` division lands on the previous date for
  the first 5½ hours of the day, and truncation toward zero makes it worse for
  negative offsets. This produced a real, user-visible off-by-one-day bug in the
  planner; see P2 in section 13.
- `slots.start` and `slots.end` are epoch seconds *inside the slot's own day*.
  `end > start` always; the CLI and the panel both refuse `end == start`.
- `notes` has at most one row per `(frame_path, kind)`; a note is edited, not stacked.
- `frames.label` holds a human rewrite of the auto title. An empty label means "use
  the automatic title"; the indexer falls back to site, then app, then nothing.
- `todos.text` is unique: `- [ ] call the bank` in two notes is one task.

**Why a single `slots` table with a `state` column** rather than three tables: the
three states (planned, done, missed) are the same block of time seen at different
moments, and the planner draws them in one lane. Note that the C++ member is named
`plans`, not `slots` — `slots` is a Qt keyword macro and will not compile as a member
name.

---

## 6. Component: capture (`bin/daylapse`, bash)

Two settings decide what a frame *is*, and they are independent:

- **`width`** (default 1600) resizes the image after the grab, in `to_jpg`, because neither
  `spectacle` nor `maim` can scale. `0` means the display's own size.
- **`display`** (default `current`) decides which monitor is grabbed. `current` uses
  `spectacle -m`, the monitor holding the active window; `all` uses `-f`, which is KDE's
  "entire desktop" and produces one image spanning every output. On a single monitor the two
  are the same picture, so `current` costs nothing and prevents the two-screen case where
  each screen's text ends up half size in a composite.

`grim`, `maim` and `gnome-screenshot` have no per-monitor switch. With `display=current` they
still capture every output and the script writes one line to the log saying so, rather than
claiming a behaviour it cannot deliver. `spectacle` is the grabber that honours the setting.

---

**Detects a grabber and proves it** with a real capture before starting the loop:
`spectacle` (KDE), `grim` (wlroots Wayland), `maim` (X11), `gnome-screenshot`. `auto`
tries them in that order.

**Loop:** every `interval` seconds, write
`frames/YYYY-MM-DD/YYYYMMDD-HHMMSS.jpg` and append a row to that day's `index.tsv`.
Skipping frames when the screen is asleep is left to the session (the unit is
`PartOf=graphical-session.target`); a failed grab logs and continues rather than
exiting, so a locked screen does not end the day.

**Settings load last-wins:** built-in defaults → `~/.config/daylapse/config` →
`DAYLAPSE_*` environment → command-line flags. `daylapse config set key value` writes
the file and the panel restarts the unit so the change applies.

**Pause is a signal**, not a second state machine: the panel sends `SIGSTOP` to the
unit's main process and `SIGCONT` to resume. The panel reads the state back with
`systemctl --user show -p ActiveState -p MainPID --value` plus `ps -o stat= -p PID`
and treats a `T` state as paused. One `systemctl` call for both properties, because
the poll runs every few seconds.

**Other subcommands:** `build` (frames → mp4 via ffmpeg), `status`, `size`, `doctor`,
`search`, `index`, `note`, `todo`, `export`, `collage`, `slot`, `label`, `config`.
`doctor` is the thing to run when capture is silently failing: it checks the session
type, the grabber, the output directory and the unit.

---

## 7. Component: indexer (`bin/daylapse-index`, Python)

### 7.1 OCR and the text index

One pass per frame over **the top strip only** — `STRIP_HEIGHT = "14%"` of the frame
height — which on a 1080p screen covers title bar, tab strip and address bar. Full
OCR exists (`--full`, `frames.full_ocr`) but costs about ten times more and is not the
default. Failure to read a strip is not an error; the frame simply has no text.

`parse_strip()` turns the strip text into `(title, url)` by word quality: the strip
holds icons, tab titles and an address bar at once, so the title is chosen by scoring
tokens rather than by position. `word_score()` prefers dictionary-like words over
short tokens and punctuation runs.

Each frame also stores `fp` (a fingerprint of the strip, used to decide whether the
text changed) and `changed`, which lets the panel leave a repeated title blank in the
list and OCR skip unchanged frames.

### 7.1a How a row gets its words

Every row in the panel is `Title (app)` — `AWS course — Udemy (browser)`, `suggestions
on what features can be added to (hermes)`, `jana@yoga7:~/github/daylapse (terminal)`.
Three steps decide it, in this order:

1. **The window.** `focus.log` records switches, so the last activation at or before a
   frame *is* the window in front at that moment, however long ago it was — a browser
   opened at 09:00 and never left stays the answer. Using only activations within 90 s
   was the bug that forced most frames back onto OCR.
2. **The title.** KWin's caption is exact and wins, *unless* it is empty or merely
   repeats the application name (`Hermes`, `daylapse`): an Electron window that reports
   `Hermes` must not erase the OCR line, which is the only thing that says what was on
   screen. Otherwise the OCR strip title is used, with three filters: a leading run of
   icon-sized tokens goes, isolated single letters go, and a line that is still mostly
   single letters is discarded in favour of the site from the URL. Lines that match
   daylapse's own chrome (`interval`, `newest just now`, `grabber`) or a transport row
   (`start`, `pause`, `stop`) score zero, because the panel photographing itself is not
   a document title.
3. **The application name.** Reverse-DNS classes are reduced to their last meaningful
   segment (`com.nousresearch.hermes` → Hermes, `org.kde.konsole` → Konsole), browsers
   collapse to `Browser`, and `~/.config/daylapse/apps.conf` can add or override names
   as `class = Name`. The suffix is dropped when the title already names the app, so
   `daylapse — Capturing` does not become `daylapse — Capturing (daylapse)`.

Measured on one real day (284 frames) after re-indexing: 272 rows carry an
application name (96 %, up from 27 %) and 267 labels read as language (94 %, up from
roughly a third). The residue is the day's first frames (before the focus log existed)
and menu-bar OCR soup on the first frame after a switch.

The OCR pass itself was measured too: a 20 % strip at 2400 px with a normalise pass
reads "Hermes Agent … this is now critical documentation; write a detailed spec" where
14 % at 1800 px with a sharpen pass read "this 1 now critical docunentation". The cost
is 0.36 s a frame instead of 0.28 s.

### 7.2 Search

`search "words"` scores the FTS5 hits and groups consecutive frames into **sessions**:
a session ends after `SESSION_GAP = 300` seconds of silence, or when the site or
application changes. A session reports its span, duration and frame count — "when did
I…" wants a sitting, not two hundred rows.

### 7.3 Notes and tasks

`note --frame F|--day D [TEXT]` writes or clears a note. Any `- [ ] text` or
`- [x] text` line inside a note becomes a row in `todos`; that is the only task
syntax, and `daylapse todo add` writes the same table.

### 7.4 Planner slots

`slot add|ls|done|undone|missed|miss|state|move|rm|edit`.

- `add "09:00-10:00 text"` parses the range in minutes since midnight and stores
  epochs inside that day. A bare `09:00-10:00` with no text is allowed.
- `state ID planned|done|missed` is what the panel's right-click menu calls.
- `move ID MINUTES` shifts a block, preserving its span, clamped inside its own day
  with `latest = max(base, end_of_day - span)` so a block can sit at `23:00–00:00`
  or `00:00–01:00` and never outside the day.
- `edit ID "10:00-11:00 text"` rewrites both range and words.

### 7.5 Collage

`collage [day] [--cells N] [--cols N] [--width PX] [--list] [--json]`.

Selection is four steps, in order, because "one frame per bucket" produces nine
pictures of the same window:

1. Collapse runs whose neighbouring frames have mean pixel difference ≤ 2 (the same
   screen, still).
2. Split the surviving frames into equal-count buckets across the day.
3. From each bucket take the frame farthest from the frames already picked.
4. Prefer a frame from a window or site not yet represented.

Captions are drawn with ImageMagick: `site · tidied title · app`. **Pass a font file,
not a font name** — `-list font` advertises `DejaVu-Sans`, but `-annotate` with that
name draws nothing and exits 0 (see P4).

### 7.6 Export and JSON

`export [day]` writes one markdown file per day: planner entries as
`- 09:00 - 10:00 text` (the shape Obsidian's Day Planner understands), then notes and
tasks. `meta --day D --json` is the panel's data source for a day: per-frame
`label/url/note/changed` plus `day_note` and `todo_count`.

---

### 7.7 `collage-card` — a named card of chosen slides

The day collage (§7.5) is automatic: nine distinctive frames of a day. A **card** is the
opposite: slides the reader picked, arranged, trimmed, and named, printed three per row as one
image to recap a course or a session.

```
daylapse-index collage-card --manifest <file>
```

Manifest:

```json
{ "v": 1, "title": "Storage engine — course map", "day": "2026-12-11",
  "grid": "auto", "width": 2400, "quality": 88,
  "numbers": true, "captions": false, "out": "~/Videos/daylapse/collages",
  "cells": [ { "frame": "/abs/a.jpg", "crop": [0.10, 0.08, 0.80, 0.80] },
             { "frame": "/abs/b.jpg" } ] }
```

- **Grid**: `auto` gives the fewest rows of three that hold the slides — up to 3 → 1×3, up to
  6 → 2×3, up to 9 → 3×3. An explicit `"RxC"` overrides it. **Any number of slides is legal**;
  unused cells are drawn as quiet outlined panels, so a five-slide card reads as a card with one
  space left rather than as a broken grid.
- **Cell shape** comes from the first slide after its crop, and every picture is fitted inside
  its cell (letterboxed, never stretched) on a `#101014` field with even gaps.
- **`crop`** is `[x, y, w, h]` in fractions of the slide, the same convention as annotations.
  It applies to the card only; the archive frame keeps its pixels. A whole-slide crop is stored
  as absent, so a card that has never been trimmed carries no crop keys.
- **`numbers`** prints 1, 2, 3 … in each cell's top-left corner, which is how "the fifth slide"
  stays unambiguous when the strip is one-dimensional and the card is a grid.
- **`captions`** prints each slide's time in the bottom-right corner. Off by default: a caption
  band at 800 px per cell is three words and a fifth of the picture.
- **Naming**: `<collages>/YYYY-MM-DD <title>.jpg`, the date taken from the manifest's `day`
  (the slides' day, not the clock), the title slugified. An existing name gets `-2`, `-3`, so a
  named card is never overwritten.
- **The card is editable**: the manifest is written beside the image as `<name>.json`, so the
  same cells, crops and switches reproduce the card at another width.

Rendered with Pillow, not `montage`, because a per-cell crop is not something montage can do.
A five-slide 2×3 card at 2400 wide measured 127 kB; a nine-slide 3×3 measured 188 kB.

### 7.8 `forget` — drop frames from the index

`daylapse-index forget --frames p1,p2,…` removes the rows from `frames`, the matching
`frames_fts` search rows, and any notes attached to those frames. Files are not touched: moving
them is the caller's decision, and in the panel that decision is a move to a trash folder.

### 7.9 `bundle` — a page from a set of frames

`daylapse-index bundle --title T --frames p1,p2,… [--day D] [--out DIR] [--link-style
wiki|markdown] [--copy-mode downscaled|original] [--max-width 1280] [--quality 75]
[--stamp "YYYY-MM-DD HHMM"]`

Writes `<stamp> <title>.md` and copies each frame into `attachments/`, named
`<slug>-NN-HHMM.jpg` so the page order survives in the file names. Defaults: downscaled
copies at 1280 px and quality 75 (measured 288 kB → 112 kB per frame, −61 %), Obsidian wikilinks, and the stamp being
the moment of export.

- **The page is a source note**: frontmatter (`date`, `time`, `title`, `frames`, `span`,
  `status: draft`, `source`), one recall prompt line, then per frame a heading
  `## N · HH:MM · <label or window title>`, the image link, and an empty `- ` line.
- **Captions come from the index**, truncated at 60 characters: the frame's label if it has
  one, else its window title. The caption is a cue; the empty line is the reader's own
  sentence, which is the part that does the learning.
- **Month folders are handled by rule**: if the configured folder is not itself named
  `YYYY-MM`, the note lands in `<out>/YYYY-MM/` with `attachments/` beneath it, so a vault
  root such as `04 Notes` works unchanged from month to month.
- **`,--link-style markdown`** emits `![](attachments/x.jpg)` for readers outside Obsidian;
  the default `wiki` emits `![[x.jpg]]`, which resolves by file name inside a vault.

### 7.11 `export-doc` — a note or a card as a file you can hand on

```
daylapse-index export-doc --source <note.md | card.json | image> --format md|html|pdf [--out path]
```

| Source | Markdown | HTML | PDF |
|---|---|---|---|
| note `.md` | copy of the source | self-contained page | printed from that page |
| card `.json` | line with the card image | card image + paragraph | printed page |
| image | – | single image page | printed page |

- **The markdown is the source of truth.** Export never edits it; the HTML is generated from it
  on demand, and the PDF is a print of the HTML.
- **HTML is one file.** Every attachment is inlined as a `data:` URI, so the page survives being
  moved, mailed or opened on another machine. A 6-slide note measured 80 kB of HTML for 47 kB of
  PDF — the images are the weight in both.
- **PDF is printed by the browser already on the machine**: `chromium --headless
  --no-pdf-header-footer --print-to-pdf`. No PDF library is added, and the CSS the HTML shows is
  the CSS the PDF gets. If no browser is found the command says so rather than producing nothing.
- **Layout decisions, measured**: slides are capped at `92 mm` tall, which puts **two slides on
  an A4 page** (six slides → three pages). An unlimited image height gave one slide per page and
  a page of white space under each. The opening paragraph is set larger than a slide sentence,
  because it is the thing a reader skims first.
- Empty bullets (`- `) in a note are blanks left for later, and are dropped from the page rather
  than printed as a lone dash.
- Not yet: page numbers and a table of contents (Chromium's CSS margin boxes are unreliable),
  and a course-level export that concatenates many notes — that is a view over notes, not a new
  file format.

In the panel this is **File → Export… (`Ctrl+E`)**: a list of notes and cards, newest first, a
PDF / HTML / Markdown choice, and the destination shown before anything is written. The panel
only chooses; the indexer renders.

## 8. Component: the panel (`gui/daylapse-gui.cpp`)

One `main()` file, no headers, no moc: a handful of classes in an anonymous namespace,
all painted by hand. Qt6 Widgets and Qt6 Network (for the local socket only). Roughly
3,500 lines at v1.16.5.

### 7.10 The command line, with real output

These transcripts come from the demo archive in section 8.0, so they carry no personal
text; the shapes are what you get on real data.

```console
$ daylapse status
2026-12-11 16:44:28 2026-12-11: 135 frames, newest 16:34, day size 2.2M
2026-12-11 16:44:28 interval 600s, playback 12 fps, grabber auto, total 2.2M
```

```console
$ daylapse doctor
16:44:42 desktop   : KDE (wayland)
16:44:42 wayland   : wayland-1   x11: :1
16:44:42 session   : plasmashell pid 1761
16:44:42 candidates: spectacle grim
16:44:42   spectacle: usable frame
16:44:42   grim: no usable frame
16:44:42 result    : capture would use spectacle
```

`doctor` proves the grabber by taking a frame, which is why its output distinguishes
"usable frame" from "found on PATH".

```console
$ daylapse-index stats
db        : ~/.local/share/daylapse/daylapse.db  (0.2 MB)
frames    : 135 indexed, 1 with changed pixels, 135 with a title or URL
  app     : terminal                45 frames
  app     : editor                  45 frames
  app     : browser                 45 frames
```

```console
$ daylapse search "Terminal"
1 session(s), 45 frames match "Terminal"
  Dec 11 14:00–16:56  176 min   45 frames  Terminal
```

A query answers a sitting: one span, one duration, one frame count. `--json` gives the
same grouping to a program; the panel calls the indexer rather than querying SQLite
itself.

```console
$ daylapse-index slot ls --day 2026-12-11
#1   ✓ 2026-12-11  09:00–10:30  Deep work block
#2     2026-12-11  10:30–11:00  Stand-up and mail
#3   ✕ 2026-12-11  12:30–13:30  Lunch
#4     2026-12-11  14:00–15:30  Review the draft
#5     2026-12-11  16:00–17:00  Reading
```

`✓` is done, `✕` is missed, blank is planned. The same rows come from `slot add`,
`slot state N done|missed|planned`, `slot move N MINUTES` and `slot edit N "10:00-11:00 text"`.

```console
$ daylapse-index meta --day 2026-12-11
{"day":"2026-12-11","todo_count":1}
{"path":"…/20261211-083600.jpg","epoch":1796958360,"title":"Editor","url":"",
 "app":"editor","changed":0,"label":"Editor — outline the section",
 "note":null,"custom":true}
```

The second document is one entry of the `frames` array, trimmed here. `custom` marks a
frame whose line a person rewrote; that is what the `✎ Edited` filter uses.

```console
$ daylapse export 2026-12-11
~/.local/share/daylapse/notes/2026-12-11.md
$ head -8 ~/.local/share/daylapse/notes/2026-12-11.md
---
type: day-log
day: 2026-12-11
created: 2026-12-11 16:44
provenance: tool
tool: daylapse
frames: 135
```

The body carries tasks, then planner entries as `- 09:00 - 10:30 text` (Obsidian's Day
Planner shape), then the notes.

Two notes on using the CLI in a script: every subcommand takes `--day`, and the indexer
honours `DAYLAPSE_DATA` for its database directory, which is what makes a throwaway
archive possible (`DAYLAPSE_DATA=/tmp/demo/… daylapse-index index --dir /tmp/demo/frames`).

### 8.0 The panel in pictures

Every screenshot below came out of `ci/demo-shots.sh`, which builds a throwaway archive
in `/tmp/dl-demo`: 135 synthetic frames drawn with ImageMagick (generic window names —
Editor, Browser, Terminal — over grey content blocks), five planner entries, one frame
note and one day note. No real screen content appears in them, and the same script
regenerates the set.

They were taken at v1.17.1 and will lag the code — a button that has moved, a label whose
shape changed, a ruler tick that is no longer drawn. Use them to recognise the parts of
the window, then read the code for what is true now; when a caption and the running
program disagree, the program is right.

![Whole window with frames list, preview and ribbon](screens/01-panel.png)

**The whole window.** Row 1 carries Start / Pause / Stop, the state word, the age of the
newest frame, Tasks, the Frames / Collage switch, the day selector and the interval.
Row 2 is the find row: the Frames folder icon, the search box (aligned under the `All`
chip) and Search. The frames list and the preview share the middle, the ribbon runs
underneath with the capture lane above the planner lane.

![Search results](screens/04-search.png)

**Search.** A query returns sittings, not frames: `Dec 11 11:00–13:56 · 176 min · 45
frames`, the application on the second line, `1 sitting · 45 frames` in the header and
`Back to day` in the find row. The preview shows the first frame of the sitting and the
ribbon marks the day it belongs to.

![A selected planner block](screens/02-planner-selection.png)

**A selected block.** Four states side by side: filled green is done, dashed green is
planned, red is missed, and the ring is the selection — the block the arrow keys act on.
The status bar reads `selected 14:00–15:30 · ←/→ moves 15 min`.

![Preview at 156 per cent](screens/03-preview-zoom.png)

**Preview zoom.** Two `+` presses put the frame at 156 %, clipped, with the percentage
carried in the caption (`16:56 · 135 of 135 · Terminal — build and tests · 156 %`).
Dragging inside the image pans; the pan is clamped so the frame cannot be lost.

![Daily collage pane](screens/05-collage.png)

**Collage pane.** The list is the days you have collages for, each row carrying the
day's own note as its summary line (`- [ ] send the draft` here). Selecting a day
builds its collage if it is missing and shows it in the preview.

![Tasks dialog](screens/06-tasks.png)

**Tasks.** One row per `- [ ]` line found in any note or planner entry, with the source
in the header. Ticking a row closes the task; nothing else is in this dialog.

![Frames list detail](screens/07-frames-list.png)

**The write-once rule in the frames list.** A run of the same window is written once and
the rows beneath keep only their time, so a change of window is the only thing that
draws the eye. Every fourth row here is a block start; the rest are bare times.

![Ribbon detail](screens/08-ribbon.png)

**Ribbon detail.** The upper 14 px lane is capture (blue where frames exist, amber where
the person paused, empty where the machine slept); the lower 30 px lane is the planner
on 30-minute cells; the ruler closes the day with a right-aligned `24`.

### 8.1 Window layout

```
┌───────────────────────────────────────────────────────────────────────────────┐
│ [▶ Start] [⏸ Pause] [⏹ Stop]  Capturing  60 s · 4 s ago  [Tasks (4)]           │  row 1
│ [Frames] [Collage] [2026-12-11 (241) ▾]  [⏱ 60 s]                              │  controls
├───────────────────────────────────────────────────────────────────────────────┤
│ Frames  📁                    │ when did I…   course, document, site (Ctrl+F)   │  row 2
│                               │                                  [🔍 Search]    │  find
├───────────────────────────────┼───────────────────────────────────────────────┤
│ Frames today — 2026-12-11  All ✎ Edited │ Preview            [−] [Fit] [+]      │
│ 13:10 daylapse — Capturing    │ ┌───────────────────────────────────────────┐   │
│ 13:11                         │ │                                           │   │
│ 13:12  com.nousresearch.hermes│ │            the selected frame             │   │
│ …                             │ └───────────────────────────────────────────┘   │
│                               │ 13:12 · 241 of 241 · com.nousresearch.hermes    │
├───────────────────────────────┴───────────────────────────────────────────────┤
│ Today — 2026-12-11, first frame 00:31      [Today] [Fit day] [−] [+]           │
│ captured  ████████████████▌   ▁▁▁▁▁▁▁▁▁▁▁  ██████████████████                  │
│ planner   [✓ 13:00–14:00 Lunch break] [14:00–16:00 Sleep]                       │
│           00    04    08    12    16    20    24                                │
└───────────────────────────────────────────────────────────────────────────────┘
```

Two rows of chrome above the panes, not three: transport, state, list switches, day
selector and interval share row 1; the folder icon for the frames directory, the search
field and the Search button share row 2. The path is a tooltip, not a label.

### 8.1a The dropdown rule

**Every dropdown in this program gets air on the left of its text, and the inset lives in the
item text, not in a stylesheet.** Under Breeze a `QComboBox` ignores `padding-left` for its
label box — the property parses, the frame and chevron stay, and the text still presses the
border. The inset is therefore two leading spaces, applied in one place:

```cpp
static void addComboItem(QComboBox *combo, const QString &label, const QVariant &data = {});
```

Adding a combo means calling `addComboItem()`, never `addItem()`; the helper refuses to double
a prefix, so re-labelling is safe. `QSpinBox` has the same problem and the same answer —
`intervalSpin_->setPrefix("  ")`. The popup list is a different widget and *does* honour
`padding-left`, which is why `fontCombo_->view()` carries a stylesheet while the combo itself
does not.

Measured on the annotate window: the frame's inner edge sits at x=508 and the first glyph of
"Hand" at x=516, eight pixels of air. Before the rule was applied in one place, that window's
font list was written with `padding-left: 8px` in a stylesheet and had none.

### 8.2 One row of chrome

The button bar is deleted outright — not hidden. Every control on it has a home:

| Was on the bar | Now |
|---|---|
| Start / Pause / Stop | **Capture** menu (`Ctrl+Return`, `Ctrl+P`) |
| Frames / Collages | **View** menu, as checkable actions that show the live pane |
| Tasks (n) | **View → Tasks** |
| Interval, capture width | **Edit → Settings…**, which now writes both keys itself and restarts the capture unit |
| Red dot + "Capturing" | the status-bar indicator |
| Folder icon | **File → Open archive folder** |

The chrome above the panes is a single row: **the date selector and the find field**.

```
File  Edit  Create  Capture  View  Help
[2026-12-11 ▾]      [when did I…  course, document, site (Ctrl+F)]   [Search]
```

The date stays because looking at a day is navigation, not an action. The folder icon and its
"Folder" caption are gone: a label with nothing to label.

**Settings owns the two capture keys.** With the spin box and the width combo deleted, the dialog
writes `interval` and `width` itself and restarts `daylapse.service` when either changed — one
writer instead of two, which is what the hidden-widget arrangement was trying to imitate.

### 8.3 Row 2 (find)

`Frames` label, then a folder icon whose tooltip is the full frames directory, then the
search field, then `Search`. The field starts **under the `All` chip** in the frames
header, and its offset is read from the widget:

```cpp
const int target = filterAll_->mapTo(this, QPoint(0, 0)).x();
const int base   = split_->mapTo(this, QPoint(0, 0)).x();
searchLeft_->setFixedWidth(target - base - 6);   // less the row's spacing
```

Hand-derived offsets drifted by 2 px every time the splitter handle changed width.

### 8.4 Frames pane

**Edit mode** (the `Edit` button on the filter row) turns the pane into a selection surface
for deleting frames. It exists because the archive will hold things that should not stay — a
password on screen, a card number — and because most frames are not worth the space. In Edit:

- The pane header becomes `Edit — N selected`, and a row offers `Select all`, `Invert`,
  `Delete`, `Done` next to the count.
- **Every frame row carries a checkbox** while Edit is on, and the box is the only thing
  that selects. **Clicking a row's text or time previews that frame and changes nothing** —
  looking and choosing are separate acts, so a glance at a password cannot become a tick by
  accident. An event filter on the list's viewport swallows the press for everything outside
  a 22 px box at the row's left, moving the current item with `NoUpdate` so the preview
  follows. Plain arrows do the same; `Shift`+arrow still extends a selection.
- `Select all` and `Invert` drive the boxes directly, and the boxes are removed again when
  Edit is left.
- The extended model still works alongside: `Ctrl`+click, `Shift`+click, `Shift`+`Up/Down`,
  `Ctrl+A`.
- The note-set filmstrip stays out of the way: while Edit is on, a multi-selection means
  "these frames", not "this page". This is why Edit is a mode rather than a keystroke.
- `Delete` asks once, in a dialog with three exits: **Move to trash** (default, files go to
  `<archive>/.trash/<day>/`, still recoverable), **Delete permanently** (unlink, for things
  that must not stay), and Cancel. The trash lives beside `frames/`, never inside it, so a
  trashed day cannot appear as a day in the selector.
- After the move, `daylapse-index forget --frames …` drops the rows, the notes and the search
  text, so nothing describes a picture that is gone.

Deleting is the only destructive action in the panel, and it is the only one that asks.

**A rebuild must not disturb an edit.** `refreshFrames()` clears and repopulates the list,
and it runs whenever a screenshot arrives — every few seconds while capture is on. Two things
follow from that, both learned the hard way:

- **Ticks and the cursor survive the rebuild.** The checked paths are captured before the clear
  and re-applied after it, and the cursor is chosen in this order: an explicit
  `pendingCurrentRow_`, then the old path, then the old row index, then the newest row. Before
  this, every arriving frame wiped the selection (which read as the panel "toggling in and out
  of Edit") and threw the cursor to the bottom.
- **After a delete the cursor lands on the entry before the first one removed**, not on the
  newest frame. `deleteSelectedFramesNow()` records that anchor before the files go, so the eye
  keeps its place in the list.

Selection is **extended**: a click picks a frame, `Shift`+`Up/Down` (or a click further
down) extends the run, `Ctrl`+click toggles single rows, `Ctrl+A` takes the visible day.
Plain arrows still walk the day one frame at a time, which is what they did before sets
existed. Three or more selected is still a legal state; the pane header reads
`Frames today — N selected` instead of the day count so the number of frames in the set is
never guessed.

One row per frame: `HH:MM` plus what the screen was about. **A run of the same title is
written once, at the frame where it starts**; the rows beneath keep only their time, so
a change of window is the only thing that draws the eye. `✎` marks a row with a note;
`All` / `✎ Edited` filter.

Sizing rules:

- The column is a splitter child between **320 and 760 px**, default 470, remembered in
  `gui.ini` as `framesWidth`. It keeps a 10 px right margin so rows clear the divider.
- `QListView::Fixed` resize mode and `AdjustIgnored`: the column never widens to fit the
  longest row, which used to make it jump when the filter changed the header text.
- The filter buttons have fixed widths and the header label has `Ignored` size policy,
  for the same reason.
- The preview takes whatever is left, with a floor of 320 px.

Editing a row's text: double-click opens a `QLineEdit` in place; Enter or leaving
saves, `Esc` cancels, an empty field restores the automatic title. `Ctrl+S` commits.

### 8.4a Annotating a slide and writing its sentence

A set of frames is a page, and a page is more than pictures: each slide can carry a
sentence in the reader's words, and each picture can carry a mark that points at the thing
the sentence is about. Both are captured *while the day is fresh*, in the same pass that
chose the frames, because that is the only moment the context still exists.

**Where the words go.** Two places, deliberately:

| Text | Lives in | Appears in the note as |
|---|---|---|
| the slide's sentence | the sidecar (`sentence`) | prose directly under the picture |
| the note's paragraph | the panel's `noteParagraph_`, then the manifest | the line that opens the page, above the first slide |
| a label on the picture | the sidecar (`labels[].text`) | drawn into the composite image |

A sentence is prose you will edit, search and link, so it stays markdown. A two-word label
belongs to a point on the picture, so it is burned into the picture with its plate. That is
the whole rule for deciding which side of the line something falls on.

**The sidecar.** One JSON per frame, at `<notes_dir>/annotations/<frame-basename>.json` —
beside the notes rather than the frames, because frames rotate out and the note keeps what
was said about them.

```json
{
  "v": 1,
  "frame": "20261211-090000.jpg",
  "sentence": "The dedupe layer sits below the write cache.",
  "arrows": [{ "from": [0.10, 0.72], "to": [0.44, 0.30], "color": "#ff3b30" }],
  "labels": [{ "text": "Dedupe sits below the cache", "at": [0.46, 0.26],
               "color": "#ffffff", "bg": "#1b1b1f", "bg_alpha": 0.88,
               "font": "hand", "size": 0.035 }]
}
```

Every coordinate is a fraction of the picture (0–1), and `size` is a fraction of its width,
so the same file draws correctly at 1600 in the panel and at 1280 in the note. `bg` may be
absent for writing straight on the slide. Unknown keys are ignored; a missing file simply
means "no marks".

**The editor.** `Annotate…` on the slide row opens a window over the whole slide, as the crop
window already did — a modal, screen-sized `QGraphicsView` with the picture fitted and the
wheel zooming. Three states, and the toolbar shows which one is live in words:

| State | How you get there | What a drag does |
|---|---|---|
| **Move** (default) | the state after every placed mark, or by clicking an armed button | moves a label, or moves an arrow's tail or head |
| **Arrow** | `↗ Arrow` | drag tail to head, release, and the tool returns to Move |
| **Text** | `T Text` | click the spot, type, and the tool returns to Move |

Only two primitives exist: an **arrow** (shaft plus head) and a **label** (text, ink colour,
plate colour or `no plate`, one of three faces). Both take the current ink colour.

**Adjusting is a drag, not a redraw.** In Move, a click within ten screen pixels of an arrow's
endpoint grabs that end; a click on its shaft grabs the whole arrow; a click on a label's plate
grabs the label; a click on the selected label's **bottom-right grip** resizes it. The selected
arrow shows a white handle at each end, the selected label a dashed outline and a filled corner
square.

Resizing writes one number — the label's `size` — and the plate is measured from the writing
afterwards, so a drag never stretches the glyphs or leaves the plate behind. The plate's
top-left stays put; the corner follows the pointer, and `size` is clamped to 0.012–0.16 of the
image width.

`←↑→↓` **nudge** the selected mark one screen pixel at a time, ten with `Shift` or `Ctrl`;
`Delete` (or `Backspace`) removes it. Nudges move an arrow as a whole — both ends — so a
carefully aimed pointer survives being repositioned. Every path rewrites the stored fractions,
so what is saved is what is seen.

**Nothing stays armed.** After a mark is placed the tool returns to Move, and clicking an armed
button disarms it. The first version left the arrow tool live, so the next click on the picture
started a second arrow nobody asked for — reported as "the arrow is very sticky". `Undo` removes
the last mark; `Done` writes the sidecar; `Cancel` and `Esc` leave the file untouched. Marks are
re-loaded when the window opens, so a slide can be corrected later.

The colour used by arrows is the same ink the text uses — one swatch, one meaning. Defaults
are red ink and a near-black plate, which stay readable on white slides and on busy ones.

**The fonts travel with the repository.** `assets/fonts/` holds `PatrickHand-Regular.ttf`
(`hand`) and `IndieFlower-Regular.ttf` (`script`), both OFL; `make install` copies them, with
the licence, to `$(PREFIX)/share/daylapse/fonts`. `sans` is the system face. The panel loads
them with `QFontDatabase::addApplicationFont` and the renderer with
`ImageFont.truetype` — **both from the same file**, because a face resolved by name renders
differently on another machine and the note would stop matching what was placed. Lookup order,
in both programs: `DAYLAPSE_FONTS`, `~/.local/share/daylapse/fonts`,
`<exe>/../share/daylapse/fonts`, `<repo>/assets/fonts`.

**How a mark becomes a picture.** `bundle` opens the original frame, opens the sidecar, and
draws onto a copy with Pillow at the note's width: arrow shaft plus head (head 1.7 % of width,
shaft 0.45 %, shortened by 0.8 head so the tip reads as one stroke), then each label — plate
first, then text measured with `multiline_textbbox` so the plate hugs the glyphs. The result
is written as **JPEG quality 88, subsampling 4:4:4** by default; `--annotated-format png`
(`note_annotated_format=png`) keeps the text perfectly crisp at 3–4× the bytes. Unmarked slides
keep plain JPEG copies.

Measured on a dense real screen at 1280 wide: PNG 451 kB, JPEG 88 with 4:4:4 196 kB, JPEG 88
with default subsampling 155 kB, JPEG 82 128 kB. At quality 88 the handwriting is crisp with no
visible ringing around the glyphs, and the plate hides what JPEG does to a text edge. Against a
1 GB allowance that is ~2 MB per ten-slide note instead of ~4.5 MB. If Pillow is missing or the render fails, the page is still written with a plain copy
and a line on stderr — a note is never lost to a drawing.

**The handover.** `Create note` writes one manifest and calls
`daylapse-index bundle --manifest <file>`:

```json
{ "title": "...", "day": "2026-12-11", "out": "~/Videos/daylapse/notes",
  "annotations": ".../notes/annotations", "link_style": "wiki",
  "copy_mode": "downscaled", "max_width": 1280, "quality": 75,
  "paragraph": "...", "slides": [{ "frame": "/abs/a.jpg", "sentence": "..." }] }
```

The panel knows nothing else about the note format; the indexer learns nothing about Qt. That
boundary is what lets either side be replaced.

**What it deliberately does not do.** No circles, underlines, freehand or text boxes; no
moving or editing a mark after it is placed (undo and redraw); no annotations in the collage
or the video; no editing a note's slides after the page exists. If a mark needs to move, the
sidecar is text and the page can be rebuilt.

**Parity caveat.** Qt draws the marks while you work, Pillow draws them again at note time.
The geometry formulas are identical, but text metrics differ by a pixel or two, so the plate
in the window can sit fractionally tighter than in the note. The note is the artifact; the
window is a faithful preview.

### 8.4b Cards are made in the picker, not in the pane

The preview pane used to grow a card row of its own — grid, numbers, times, name — reachable
from a button beside the note row. That second workspace is gone: a card is now made only
through **Create → Card…**, whose step two is the same grid with the same switches, in a window
that owns them outright. The pane keeps one document (notes) so the two never share a screen.

`CollageView` survives as a widget used by the picker's preview; the pane no longer embeds it.

### 8.4c Picking slides from a time range

The frames list shows a time and little else, so choosing slides from it is trial and error:
you click a row, look, click the next. Both documents therefore have a second way in — a
two-step window, one per document, sharing step one:

```
Date [2026-12-11]   Start [10:00]   for [60 min]   30m 60m 90m 120m 180m   max frames [120]  [Show]
┌──────┬──────┬──────┬──────┬──────┐
│ ☐    │ ☐    │ ☑    │ ☐    │ ☐    │   a wall of thumbnails, each with its time
│ 10:00│ 10:01│ 10:02│ 10:03│ 10:04│
└──────┴──────┴──────┴──────┴──────┘
61 frames in range · showing 60 · 1 chosen     [All] [None] [Invert]  [Cancel] [Next]
```

**The range is a date, a start and a duration**, because that is what a person remembers about a
session: "2026-12-12, 10pm, 60 minutes". The window computes the end instant from those three
and, since it works in instants, a session that crosses midnight is simply a start at 23:45 with
a duration of 50 minutes — both day folders are read. The five preset buttons set the shapes a
course actually takes; typing any 10–600 minutes is allowed.

**`max frames` caps what is drawn, not what is counted.** Default 120 (a two-hour course at one
frame a minute), ceiling 300. When the range holds more frames than the cap, the window samples
evenly and keeps both ends; the counter always states the true total.

**Cost, measured on the real archive** (235 kB frames at 1600 px): decoding *at thumbnail size*
takes about 0.9 ms a frame, so 31 frames build in 28 ms and 131 in 97 ms. Decoding each frame at
full size first — what a plain `QPixmap(path)` does — costs 4–20 ms a frame and turns the same
wall into a one-to-three-second stall, which is why the gallery reads through
`QImageReader::setScaledSize`. Memory for 180 icons at 168×94 is about 11 MB.

Rejected alternative: dragging a span on the timeline ribbon to mean a range. It reads well for
planning, but the picker is a dialog and the ribbon lives in the main window, so the drag would
have to hand its span across a window boundary before any thumbnails appeared. If it is added
later it should *prefill* this row, not replace it.

- **Three steps, and you can walk back.** `range → sentences → compose`. Back moves one step
  without losing anything typed; Cancel leaves the whole thing.
- **Step two belongs to the document.** The note asks for a title, an opening paragraph, and a row
  per slide carrying the slide itself, a sentence field, ↑ ↓ to order it, Crop and Annotate. The
  card asks for a name and the paragraph printed *under* the card.
- **Step three composes.** For a note it is the page's own layout: **1, 2 or 3 slides per row**,
  with the words for each row underneath. Course slides are made for a phone, so two or three of
  them sit comfortably beside each other and one paragraph can speak for the row; the row text
  starts from the sentences already written and can be rewritten. For a card, step three is the
  grid as it will be drawn, with the numbering and dated-caption switches.
- **Rows in the note.** With a layout the page is written as a markdown table of images — what
  Obsidian renders side by side — followed by the row's paragraph. A row of one keeps the
  `## time · caption` heading, so a mixed page reads well. The manifest carries
  `layout` and `rows: [{slides, text}]`, which is also the shape a future layout (a carousel, a
  wide banner) would use.
- **The thumbnail is the point.** Each row shows the picture, and it redraws after a crop or a
  mark is applied.
- **Order is the row order**; a crop taken here trims the page copy only, travelling in the
  manifest as `[x,y,w,h]` while the archive frame keeps its pixels.
- Both steps can be driven from a shell (`picker`, `picker-range`, `picker-all`, `picker-next`,
  `picker-title`, `picker-paragraph`, `picker-create`), because a modal window cannot be driven
  reliably by synthetic clicks.

### 8.4d The status bar carries the daily rhythm

```
● capturing │ 2026-12-11 · 131 frames │ 2 selected │ 1600 px          [message area]
  ↑ click:      ↑ click: today           ↑ click: clear    ↑ read-only
  pause/resume
```

- **Not clickable**: the capture indicator. It is a coloured dot and a word — red while capturing,
  amber while paused, grey while stopped — and nothing else. It reports; pausing has a key
  (`Ctrl+P`) and a menu entry, so a stray click on the status bar cannot stop the record.
- **Clickable**: the day (jump back to today) and the selection count (clear the set). Today is a
  place to return to; clearing a selection destroys nothing.
- **Read-only**: the interval and the capture width. They are settings that change a handful of
  times a month, and a click that silently reconfigures capture is a worse outcome than a click
  that does nothing. They are stated for the eye, with the interval in the capture segment's
  tooltip and the width changeable in Settings (`Ctrl+,`).
- The day segment counts the rows the pane is showing, so it describes the screen rather than a
  separate statistic that can disagree with it.
- The selection segment appears only when something is selected, and is updated by the selection
  itself rather than by the three-second poll: a segment that lags the thing it reports is a
  small lie.

### 8.5 Preview pane

Title row: `Preview` on the left, `− / Fit / +` on the right, then the frame, then a
caption `HH:MM · N of M · label`.

`zoom_` is 1.0 at fit. Above 1.0 the image is clipped and a drag pans; below 1.0 it is
drawn smaller and centred. `Ctrl+wheel` zooms. The caption appends the percentage when
not fitted. **The pan is clamped in the paint**, not in the drag handler, so a runaway
drag, a zoom change or a narrower pane can never leave the frame somewhere unreachable.

Between the title and the zoom controls sits the transport: `⏮` (previous frame),
`◀`/`⏸` (play backwards), `▶`/`⏸` (play forward), `⏭` (next frame), and a **speed
dropdown** offering 1, 2, 4, 8 and 16 frames per second, default **1**. It is a combo
rather than a cycling button because reaching 1 fps from 8 by pressing a button five
times is a needless tax; the combo's items carry the number as data, so the label and
the interval come from one source. The `◀` glyph is
`media-playback-start` mirrored at runtime — no theme ships a "play backwards" icon, and
mirroring the forward one is exactly the intended meaning. The transport acts on the **frames list**, not on the
preview directly: stepping moves the list's current row, and the preview, the caption and
the ribbon playhead are all reactions to that one selection. Playing is a `QTimer` whose
interval is `1000 / fps`; when the day runs out the timer stops and the button returns to
`▶`. Pressing play while the last frame is current starts again from the first; pressing
reverse while the first frame is current rewinds from the last.

The transport is **one machine with a direction**, not two players: `playDir_` is `+1` or
`-1`, and the button for the running direction shows `⏸`. Pressing the *other* button
while frames run turns the day around where it stands — no stop, no jump, which is the
point of having both. Pressing the running direction's button pauses.

While playing, the current row is centred in the list (`PositionAtCenter`, not
`EnsureVisible` — at the bottom edge the list reads as something that happens to move
rather than as a film), and the ribbon scrolls to keep the playhead inside its viewport.

Double-click opens the original file with the desktop handler.

**Cropping a frame.** The `Crop` button in the header (`transform-crop`, right of the zoom
controls) opens with a **rectangle already on the frame** — the picture inset by a
twenty-fifth of each side — and **eight handles**: four corners, four edge midpoints, drawn as
small white squares with black outlines. Dragging a handle resizes on that axis or both;
dragging inside the rectangle moves it; dragging outside starts a new one. The rest of the
frame dims, the outline is black-and-white dashes so it reads on a white slide and a dark one,
and a row appears with `Save`, `Save+`, `Cancel` and the size in image pixels. `Esc` clears the
selection. Two rules keep the interaction honest: a **move translates** (its edges are clamped
so the rectangle cannot leave the picture, never trimmed as it reaches an edge, which would read
as a resize), and a **resize clamps** to the picture. Nothing is drawn from scratch unless the
person drags outside the rectangle on purpose.

- The selection is kept in **widget** coordinates and translated to image pixels only when it
  is used (`selectionInImage()`), so zooming or resizing after drawing cannot skew the crop.
  A click smaller than 8 × 8 px is treated as a click, not a crop.
- `Save` overwrites the frame in place through `QSaveFile`, at JPEG quality 92 (the archive is
  quality 85, so a re-save loses as little as possible), then reloads the preview from disk.
  The frame's text in the index is now stale, and the status line says so: re-index the day.
- `Save+` writes a copy whose name sorts **immediately after** its source. A suffix cannot do
  this: names are fixed-width stamps `YYYYMMDD-HHmmss.jpg` and the list sorts by name, so any
  suffix compares against the next frame's first digit. The copy therefore takes the **next
  free second** — `20261211-165601.jpg` after `20261211-165600.jpg` — which stays a legal frame
  name, sorts right, and cannot collide with a real frame (capture is a minute apart).

**A set of frames, turned into a page.** With two or more frames selected the pane grows
two rows: an **ordered filmstrip** of the selection under the image, and a title field with
`Suggest (beta)` and `Create note`.

- The filmstrip is the ordering surface, not a grid. Cells are numbered, the current one is
  outlined, dragging a cell moves it, `Alt+Left/Right` moves the current cell, and clicking
  a cell previews that frame.
- **Each cell carries its own exit**: a small `×` in the top-right corner drops that frame
  from the set. It is drawn always rather than on hover, because a gesture that has to be
  remembered is a gesture that is not used. `Delete` and right-click do the same thing for
  anyone who reaches for the keyboard first. A grid
  of nine was designed first and rejected: it shrinks the frame below legibility, and
  reordering inside a scrolling grid moves the drag targets under the pointer.
- `Suggest (beta)` asks the collage's four-step selection for a spread of six frames and
  selects them. When a day is too uniform for that selection to find distinct frames — a
  day of one static window — it falls back to even spacing, so the button always proposes
  something. The set is then edited by hand.
- `Create note` calls `daylapse-index bundle` with the set in strip order and reports the
  written path in the status bar. The panel never writes markdown itself.

**A set is sticky.** The first implementation lost the set on the first interaction: clicking
a filmstrip cell called `setCurrentRow`, which replaces an extended selection with one row,
and a plain arrow in the frames list did the same, because that is what `QListView` does with
`ExtendedSelection`. Both are now routed through `moveCurrentOnly()`, which sets the current
item with `QItemSelectionModel::NoUpdate`, so the picture moves and the set does not. Plain
`Up/Down/Left/Right/PageUp/PageDown` while a set exists walk the day one frame at a time;
`Shift`+arrow still extends the set and `Ctrl`+click still toggles a row, because those are
deliberate acts on the set. Playback does the same when a set exists.

**Leaving the set is deliberate** — there is no gesture that closes it by accident:

| Action | Result |
|---|---|
| Click a single frame in the left pane | that frame only; the set is replaced |
| `Esc` in the frames list | set closed, preview keeps the current frame, "set closed" in the status bar |
| `Clear` button on the title row | same as `Esc` |
| A page is written with `Create note` | set closed — the page exists, the set has done its work |
| Change day, run a search, switch pane | set closed, because the rows it pointed at are gone |

### 8.6 Ribbon and planner

Constants: `kPadTop 4`, `kCapH 14` (capture lane), `kGap 4`, `kPlanH 30` (planner lane),
`kRulerH 16`, `kSlotSecs 1800` (a cell is 30 minutes). Zoom is `pxh_` in px/hour with
steps `{24, 40, 60, 90, 120, 180}` (default 60). `Fit day` and `Today` lay 24 h 30 min
across the viewport and scroll 15 minutes before midnight, so the 00:00 and 24:00 cells
are not sliced by the pane edge; `Today` also jumps to today. The viewed day keeps its
`00` label, and the boundary just before it drops its `24` so the two do not collide.

Wheel pans one hour, `Shift+wheel` one day, `Ctrl+wheel` zooms. Day labels stick to the
viewport edge while their day is on screen.

- **Capture lane (read-only):** blue where frames exist, amber where capture was paused,
  empty where the machine was idle or asleep. A click jumps the frames list to that
  minute, on any day of the fortnight, and switches the panel to that day.
- **Planner lane:** 30-minute cells. Click an empty cell to type an entry; press and
  drag across cells for a range; press on an existing block to **select** it, and
  double-click to edit it. Selected blocks carry a highlight ring and take the
  keyboard: `←` / `→` shift start and end together by 15 minutes, `Ctrl+D` toggles
  done, `Esc` clears the selection.
- **Right-click** a block: mark done / missed / planned, edit, or delete.
- The ruler labels each day's end as **24**, right-aligned, and later days do not print
  their own `00` on that same edge (they collided into `2400`).
- Hovering an empty cell outlines it and shows `12:00–12:30` in a chip above the
  pointer and in the toolbar; hovering a block reports the block's own span. Blocks use
  an "i" cursor, not "?", because What's This reads as "something is wrong".

Editing rules in the planner, all of which have been broken at least once:

| Situation | Behaviour | Why |
|---|---|---|
| Click a block | select only, no editor | the arrows need a selection, and an editor on the first click eats them |
| Double-click a block | open the inline editor | one deliberate gesture for a destructive-ish action |
| Click an empty cell, no drag | create a 30-minute entry | `end == start` is a typo, not a 24-hour block (see P3) |
| Type `06:00 - 06:30 text` | exact range, text is the label | typing is the escape hatch for anything the grid cannot express |
| `Esc` in the editor | close and write nothing | see P5 — needs both a cancel flag and a scoped shortcut |
| `Enter` / leaving the box | save | the common case is a save |

### 8.7 Autosave of the day note

There is no Save button and no note box under the preview: the words live on the frame
rows. Saving happens 700 ms after typing stops, on focus-out, on close and on quit. A
background save must never reload the editor — the reload put the caret back at the
start of the line while the user was still typing. Reload only when the text actually
changed, and put the caret at the end when it does.

### 8.8 Tray and window behaviour

Closing hides to the tray with a one-time message; the panel keeps running. `quit`
through the socket or the tray menu ends it. The window is
`QMainWindow` with a status bar that carries transient messages (selected range,
preview zoom, frames width, "no collage yet").

---

### 8.0b Settings

**Edit → Settings… (`Ctrl+,`)** holds every configurable value in three groups:

| Group | Fields | Keys |
|---|---|---|
| Capture | every N seconds · frame width · archive folder | `interval`, `width`, `dir` |
| Notes | notes folder · image width · image quality | `notes_dir`, `note_max_width`, `note_quality` |
| Collages | card width · card quality | `collage_width`, `collage_quality` |

Two rules keep it from becoming a second, disagreeing control panel:

- **The row-1 controls are shortcuts, not copies.** Interval and frame width also sit on row 1
  because they change during the day; saving the dialog sets those widgets, which run their own
  handlers, so the service restart and the config write happen exactly once per change.
- **Folders are created on save** and a changed archive folder re-reads the day list and the
  frames list; a changed notes folder is picked up by the next note or card, since `notesDir()`
  is read at use.

Everything that is *not* here stays out on purpose: the video build is a command-line feature,
and the annotation appearance and card switches belong to the document being made rather than to
the program.

## 8.0a Menus

Five menus carry the intents that used to compete for room in the pane, so the pane can show
one action at a time:

| Menu | Entries |
|---|---|
| **File** | **Export…** (`Ctrl+E`) · Open archive folder · Open notes folder · Quit |
| **Edit** | Crop frame… (`Ctrl+K`) · Delete frames… (Edit mode) · Clear selection · Settings… (`Ctrl+,`) |
| **Create** | Note… (`Ctrl+N`) · Card… (`Ctrl+Shift+N`) |
| **Capture** | Start · Pause · Stop |
| **View** | Frames · Collages · Tasks · Zoom fit / in / out |
| **Help** | Keyboard shortcuts · About |

The rule the menus make explicit: **the pane shows one action for the mode it is in.** A set of
slides is the input to two different documents — a note and a card — and offering both entry
buttons at once put two title fields and two Create buttons on one screen. Choosing the
document is now a menu act; the row that follows belongs to that document alone, and entering
card mode hides the note title, the sentence row and the preview's transport header.

`Esc` is deliberately not bound to a menu action: inside the note field, the crop window and the
annotate window it must cancel that editor first.

## 9. Panel interaction contract

These are the rules a user of this program has learned. Keep them.

1. **One time axis.** Plans and captures share the ribbon's x axis. A separate planner
   widget was rejected: the whole point is that a plan and the screen it produced line
   up.
2. **Selection is the state the keyboard acts on.** Click selects; double-click edits;
   `←`/`→` nudge the selected block; `Esc` clears the selection.
3. **Esc means "leave without writing"** in every inline editor — planner and frames
   list alike — whatever the key did before.
4. **Enter and leaving the box mean save.** The panel is a place to jot; nothing may
   depend on the person remembering a keystroke.
5. **Nothing snaps typed input.** 30-minute cells are a click grid, not a constraint on
   what can be stored.
6. **A block never leaves its day.** Start ≥ 00:00, end ≤ 24:00, span preserved.
7. **Selecting a day means the same thing in both panes**: in `Collage`, the day
   selector picks (and builds) that day's collage row; the selector stays visible in
   both panes so the row of buttons never slides sideways.
8. **The panel never blocks on the indexer for long.** Every heavy call is a request to
   a local process, and the status bar says what is happening ("building … (2 of 3)").
9. **Playback and hand-picking are two different pointers.** The solid highlight line on
   the ribbon is where the person has moved to; while frames run, a **dotted** line with
   its `HH:mm` chip shows where playback has reached, and the chip carries `◀` when the
   day is running backwards. The amber line (the real clock) is never replaced by
   either. A person glancing at the ribbon can tell "now", "what I am looking at",
   "what is running" and "which way" apart.
10. **Everything that shows a frame follows the frame list.** Preview, caption and
    playhead are reactions to the list's current row, so playback cannot drift away from
    what is on screen.
11. **A set is ordered, and the page uses the order shown.** The filmstrip is the only
    ordering authority; the exporter never re-sorts. Dragging, `Alt+Left/Right` and the
    numbering are three views of one list.
12. **The panel writes no documents.** Note pages are written by `daylapse-index bundle`,
    so the same page can be produced from a shell and the panel stays a front-end.
13. **A set does not close itself.** Moving the picture — a filmstrip click, an arrow, a
    playback step — must never drop the set. Only a deliberate act does: picking a single
    frame in the pane, `Esc`, `Clear`, writing the page, or losing the rows underneath by
    changing day or running a search.

---

## 10. IPC surface

The panel listens on `$XDG_RUNTIME_DIR/daylapse-gui.sock` (newline-delimited commands).
A second launch connects, sends its request, and exits 0.

| Command | Effect |
|---|---|
| `show` / `hide` / `toggle` / `quit` | window and process control |
| `tasks` / `collage` | open the tasks dialog / the collage pane |
| `filter\tall\|notes` | run a filter |
| `pane\tframes\|collage` | switch the right-hand list pane |
| `day\tYYYY-MM-DD` | open a day (picks its collage row in the collage pane) |
| `search\tTEXT` / `clear` | run a search / return to today |
| `slot\tHH:MM\tSECONDS` | create an entry at that time |
| `slot-select\tHH:MM` | select the block covering that time, keyboard focus on the ribbon |
| `slot-state\tHH:MM done\|missed\|planned` | same as the right-click menu |
| `note\tTEXT` | set the day note (used because Plasma's remote-control portal eats synthetic keystrokes) |
| `label\tPATH\tTEXT` / `label-edit` | rewrite one frame's line |
| `frames-width\tN` | same as dragging the splitter handle |
| `zoom\tN` | preview zoom percent |
| `speed\tFPS` | playback speed in frames per second |
| `speed-index\tI` | pick the I-th speed from the combo — `setCurrentIndex`, so it travels the same signal a user's pick does |
| `play\t±1` / `pause` | start playback forwards (`1`) or backwards (`-1`), or stop |
| `frames-select\tHH:MM,…` | select the frames whose row starts with those times |
| `note-title\tTEXT` / `note-create` | fill the set title, then write the page |
| `film-move\t±N` / `film-state` | move the current filmstrip cell; dump the order under `DAYLAPSE_GUI_DEBUG` |
| `notes-dir\tPATH` | set `notes_dir` in the config file |
| `ribbon-click\tHH:MM` / `ribbon-dclick\tHH:MM` | **debug only** (`DAYLAPSE_GUI_DEBUG=1`): post the QMouseEvent a click would deliver |
| `preview-drag\tdx,dy` | **debug only**: post press/move/release to the preview |

Command-line flags mirror these: `--pane=`, `--day`, `--search=`, `--slot-select`,
`--slot-state`, `--frames-width`, `--note`, `--collage`, `--filter=`, plus the debug
probes.

**Why the debug probes exist.** This session runs KDE Plasma 6 on Wayland with XWayland
for Qt test instances. `xdotool mousemove` is rerouted mid-drag, `computer_use`
background input is refused on the surface, and synthetic keystrokes are unreliable.
A probe that calls `QCoreApplication::sendEvent` with a real `QMouseEvent` exercises
the same handlers and leaves a log line saying which branch ran. Gate every probe on
`DAYLAPSE_GUI_DEBUG` so it never becomes an API.

---

## 11. Component: focus logger

The KWin script `daylapse-focus` calls `org.daylapse.Focus.Note(class, title)` on every
window activation; `daylapse-focusd` appends `epoch<TAB>class<TAB>title` to
`focus.log`, dropping repeats. The indexer joins it against frame timestamps; the panel
uses it for session apps. `make enable-kwin-script` turns the script on and reconfigure
KWin. Without it the archive still works — OCR supplies the titles — but application
names are rougher.

No `Q_OBJECT` and no moc in the daemon: `QDBusVirtualObject` takes the message
directly.

---

## 12. Decision log

Numbered so a later change can say "supersedes D12" instead of rewriting history. Each
entry is decision · why · what was rejected.

**D1 — One time axis for plans and captures.** Capture lane above planner lane, one
scroll area, one zoom. *Why:* a plan means little unless you can see the screen it
produced at the same x. *Rejected:* a separate planner list, which is what every task
app does and which loses the alignment.

**D2 — Planner storage is `slots(day, start, end, text, state)`.** Epoch seconds,
`end > start`, one row per block. *Why:* exact ranges and a single lane need explicit
end times, not durations that drift. *Rejected:* a duration column (two ways to
express the same thing), and a half-hour index (typed times are not on the grid).

**D3 — 30-minute cells are a click grid only.** *Why:* clicking must be quick, typing
must be exact. *Rejected:* snapping typed times to 30 minutes.

**D4 — Arrow keys nudge by 15 minutes; everything else is a retype.** *Why:* the user's
own split, stated plainly: "if I have to move more granular or far, I will directly
enter new time in that". *Rejected:* modifier-drag, ribbon-edge handles, a time picker
dialog.

**D5 — Click selects, double-click edits.** *Why:* the first click used to open the
editor, so every attempt to nudge a block went into the text field. *Rejected:* a
smaller edit affordance inside the block (too fiddly at 30 px height).

**D6 — Selection survives a reload.** The ribbon re-finds its selected id after the
data refresh that follows a move. *Why:* without it a block could be nudged exactly
once.

**D7 — Esc must beat focus-out.** Cancelling needs an explicit flag, because hiding a
focused editor fires `FocusOut` first, and that path saves.

**D8 — A window-wide Escape shortcut is a trap.** It is handled before the focused
widget's key events, so it swallowed Escape inside the inline editors and the text was
committed on focus-out. The search-clearing shortcut now lives on the search box with
`Qt::WidgetShortcut`.

**D9 — A click without a drag is a 30-minute entry; `end == start` is rejected.**
*Why:* a press and release inside one cell produced a zero-length range that the display
rendered as a 24-hour block. *Rejected:* treating zero length as 24 h.

**D10 — Hover needs a named readout, not just a highlight.** A chip at the pointer plus
the same range in the toolbar. *Why:* between 08:00 and 12:00 there are eight identical
cells; a highlight alone does not say which one.

**D11 — Blocks get an "i" cursor.** *Why:* "?" (What's This) reads as "something is
wrong".

**D12 — Autosave, and autosave must not reload the editor.** 700 ms debounce, focus-out,
close, quit. *Rejected:* a Save button; `Ctrl+S` bound to saving (it used to stop the
day's capture, which is a trap).

**D13 — The day note is the frame's own line, not a separate box.** *Why:* the box cost
height that the image needs, and the annotation belongs to the moment. Tasks are
`- [ ]` lines inside that text.

**D14 — Repeated titles are written once in the list.** *Why:* a column of
`daylapse — Capturing` 200 times hides the two rows that matter.

**D15 — The frames column is a splitter between 320 and 760 px, default 470,
remembered in `gui.ini`.** *Why:* an annotation needs room; the preview can afford to
shrink. Two guards were needed: `setSizes` before the first layout pass is discarded
(so restore from a timer after `show()`), and `setSizes` emits `splitterMoved`, so a
handler that saves the width writes its own clamped value back unless programmatic
sets carry a flag.

**D16 — The frames list never sizes itself.** `QListView::Fixed` +
`AdjustIgnored` + fixed-width filter chips + `Ignored` header. *Why:* the column used
to jump when the filter text changed, which is worse than a column you cannot drag.

**D17 — The day selector stays visible in both panes.** *Why:* hiding it moved every
button after it, which reads as the toolbar jumping. In the collage pane it selects
that day's collage row, building it first if missing.

**D18 — Two rows of chrome, not three.** Transport + state + switches + selector +
interval on one line; folder icon + search on the next. *Why:* three rows of controls
cost the panes ~30 px of height for no information. Path moved into a tooltip.

**D19 — Search field starts under the `All` chip, offset read from the widget.**
*Why:* two hand-derived offsets drifted 2 px when the splitter handle was thinned.

**D20 — Small controls carry a hairline border.** 1 px `palette(mid)`, 4 px corners,
`palette(highlight)` on hover and focus; the interval caption became a clock glyph.
*Why:* flat text in a strip reads as a label, and the row needed every pixel it could
get to stay at 1120 px.

**D21 — Splitter handle is 4 px.** *Why:* 6 px of grey read as a pane border rather than
a grip.

**D22 — `Today` fits the day; `Fit day` toggles that fit against 60 px/h.** *Why:* a
button named after the view should set the view's scale; it used to only scroll.
*Rejected:* leaving `Today` as a pure scroll and adding a third button.

**D23 — The ruler labels the day's end as 24, and later days drop their `00`.** *Why:*
a fitted day that stops at "20" looks cut, and drawing both labels on one edge produced
`2400`.

**D24 — Preview zoom 0.5×–4×, steps of 1.25, pan clamped in the paint.** *Why:* reading
small text shouldn't require opening the file; clamping in the paint covers drags, zoom
changes and pane resizes in one place.

**D25 — Collage selection is four steps, not buckets alone.** Collapse still runs,
then equal buckets, then farthest-from-picks, then prefer unrepresented window/site.
*Why:* nine pictures of the same window is not a summary of the day.

**D26 — Collage pane builds missing days in batches of six, newest first**, and its
list is the union of days with frames and days with collages. *Why:* an absent PNG must
be visible, not hidden.

**D27 — ImageMagick must be given a font file.** *Why:* `-list font` advertises
`DejaVu-Sans`, but `-annotate` with that name draws nothing and exits 0. The code
carries a candidate list (`DejaVuSans.ttf`, Liberation, Adwaita, macOS Helvetica,
Windows Segoe UI) and works with both `magick` (v7) and `convert` (v6).

**D28 — Local days come from date strings, never from `epoch / 86400`.** *Why:* IST is
+05:30, so the division lands on the previous day for the first 5½ hours, and truncation
toward zero makes negatives worse. This shipped as an off-by-30-minutes bug in the
planner before it was found.

**D29 — The panel drives systemd, never a capture loop.** Pause is `SIGSTOP`, resume
`SIGCONT`, state read from `ActiveState` + `MainPID` + `ps -o stat=`. *Why:* one owner
for the archive, and a record that survives the panel.

**D30 — Video building stays on the CLI.** *Why:* user constraint C2.

**D31 — Absolute socket path, with a two-second takeover retry.** *Why:* `TMPDIR`
differences started multiple panels; a killed panel leaves a socket that makes the next
launch fail.

**D32 — The panel writes the database only through `bin/daylapse-index`.** *Why:* one
schema owner; the panel remains a viewer with a thin editing surface.

**D33 — Debug probes over `QCoreApplication::sendEvent`.** *Why:* synthetic input is
refused or rerouted on this session; a probe reaches the same handlers and leaves
evidence in the journal. Always env-gated.

**D34 — Verification means evidence.** A change is done when a screenshot, a database
row, or a journal line shows the new behaviour — not when the code compiles. Section 15
lists what counts per area.

**D36 — The OCR strip is 20 % tall, 2400 px wide, normalised.** *Why:* measured
against the old 14 %/1800 px/sharpen pass on real frames; the wider strip keeps the
chat title row that 14 % clipped, and the bigger, normalised bitmap fixed the
character-level errors that made titles unreadable ("1 now" for "is now").

**D37 — A row reads `Title (app)`, and the application name is humanised.** *Why:* a
class name (`com.nousresearch.hermes`) and OCR debris are both noise; the person wants
to recognise the sitting at a glance. *Rejected:* a per-app title dictionary (brittle),
storing a display column (the composition depends on the reader's context — collage
captions want the site first).

**D35 — Never delete user data.** No automatic pruning of frames, notes, slots or
collages; no "cleanup" that removes a day. Flag stale artefacts in the reply and let the
person remove them.

---

### 12.1 Capture width: 1600, measured

One frame at 1920 is 279 kB on a mixed day and a day at 60 s is 87 MB, so width was the one
lever worth pulling. Measured over 12 frames of 2026-12-10, resized with ImageMagick:

| width | q70 | q75 | share of 1920 |
|---|---|---|---|
| 1600 | 153 kB | 166 kB | 55–59 % |
| 1280 | 105 kB | 114 kB | 38–41 % |
| 1024 | 75 kB | 81 kB | 27–29 % |
| 800 | 51 kB | 56 kB | 18–20 % |

Legibility was judged by asking the same question of the same region at each width: a web
application's sidebar menu, the smallest text a frame is likely to carry. 1600 reads
comfortably, 1280 reads with effort, 1024 is a cue rather than reading matter.

Two consequences are recorded here so they are not re-litigated. **Capture above what any
single use needs**, because a frame can be shrunk later and never enlarged: that is why the
default stayed at 1600 rather than following the note export down to 1280. And **the note
export has its own width** (`note_max_width`), so the archive and the page differ on purpose:
the archive keeps the option, the page keeps the size.

---

## 13. Pitfalls already paid for

**Qt already owns the property name `frame`.** A `QLineEdit` inherits `QFrame`, and reading
`property("frame")` on one returns a boolean that has nothing to do with the frame a slide came
from — the note builder received `"frame": "true"` and failed with `FileNotFoundError: 'true'`.
Dynamic properties on widgets must use a project prefix (`dlFrame`), or a name Qt reserves will
answer instead of yours.

**A list rebuild drops the selection.** `refreshFrames()` clears and repopulates the frames
list every few seconds while capture runs, and a `QListWidget` rebuild discards its selection.
The set of slides *is* that selection, so a five-slide card collapsed to one — or to none —
whenever a screenshot arrived, which read as "the collage lost my slides". The fix has two
halves: the selected paths are captured before the clear and re-selected after it (guarded by
the same day and by a `QSignalBlocker`), and the cursor moves with
`setCurrentWithoutSelecting()` rather than `setCurrentRow()`, which replaces an extended
selection with a single row.

**`padding-left` on a `QComboBox` does nothing under Breeze.** It parses, it keeps the frame,
and the text still touches the border. Every combo in this app therefore carries two leading
spaces in its item text via `addComboItem()` (see §8.1a). This was re-learned four times — the
date selector, the width list, the speed list and the annotate window's font list — so the
rule is now enforced by a helper rather than by memory.

**A label on a frame the index has not met.** `Save+` writes a frame that has no row in
`frames` yet, and `label` used to refuse anything unindexed — so text typed into a fresh crop
was dropped, and only stuck once the indexer happened to reach the file (half a minute later,
which is how it looked like a slow save). `cmd_label` now derives the day and epoch from the
frame's own name (`20261211-214100.jpg`), inserts the row if it is missing, and then writes the
label. A frame's identity is in its name, so a label never has to wait for OCR.

**P1 — A widget created with `this` but never added to a layout sits at (0, 0).** The
Tasks button rendered on top of the window title for a while. Every child must be
added to a layout or explicitly positioned.

**P2 — Day arithmetic.** See D28. Locate a day by
`t >= day.start && t < day.start + 86400`, never by dividing.

**P3 — Zero-length ranges.** A press and release inside a cell gave `start == end`,
which rendered as 24 hours. Guard: a click without a drag is `start + 1800`; reject
`end == start` on parse.

**P4 — ImageMagick fonts.** See D27. The failure mode is an empty caption and exit code
0, so verify by cropping a cell and looking at it, not by trusting the exit status.

**P5 — Esc versus FocusOut.** Two mechanisms, both required: the `slotCancelled_` flag
(because hiding a focused widget fires `FocusOut`, and that path saves) and the scoped
shortcut (because a window-wide Escape never reaches the editor).

**P6 — QString/QRegularExpression escaping.** A regex written inside a raw string with
doubled backslashes (`R"(^\\s*...)"`) never matches; the planner's range parser silently
fell through and every entry kept the click's range. Write the pattern once, add a
debug self-check that prints a match on a known-good sample.

**P7 — `slots` is a Qt keyword macro.** The planner member is `plans`.

**P8 — `QJsonArray` has no `value(int)`.** Iterate or use `at()`.

**P9 — A background save that reloads the editor moves the caret** to the start of the
text. Compare before reloading.

**P10 — Splitter restore ordering.** See D15.

**P11 — Minimum window width.** A control row can push it silently; measure
`xdotool getwindowgeometry` after layout changes.

**P12 — Qt stylesheets with a border but no background** change the widget's look away
from its siblings. Set `background: palette(button)` explicitly.

**P13 — A stretch beside a flexible label starves the label.** Give the label the
stretch itself.

---

## 14. Build, install, run

```bash
cd ~/github/daylapse
make                       # build/daylapse-gui, build/daylapse-focusd
make install               # ~/.local/bin, ~/.config/systemd/user, icon, desktop entry, KWin script
systemctl --user daemon-reload
systemctl --user enable --now daylapse.service daylapse-gui.service
make enable-kwin-script    # optional: window titles via KWin
systemctl --user enable --now daylapse-focusd.service
```

Dependencies: Qt6 Widgets, Network, DBus (`pkg-config`), a C++20 compiler, Python 3 with
the standard library, `tesseract` for OCR, ImageMagick (v6 or v7), `ffmpeg` for videos,
and one of `spectacle`/`grim`/`maim`/`gnome-screenshot` for capture.

`daylapse doctor` checks the session, the grabber and the directories. It is the first
command to run when nothing is being captured.

### 14.1 Carrying an archive to another machine

`bin/daylapse-move` (installed as `daylapse-move`) is the only supported way to move an
archive. Its contract, and the reason each part exists:

- **It copies the database through SQLite's backup API**, never with `cp`. A live database
  keeps recent rows in `daylapse.db-wal`; a file copy silently drops them. Measured while
  writing the tool: `cp` carried 1 334 of 1 348 frames, the missing 14 rows living in a
  4.2 MB write-ahead log.
- **It records `pragma integrity_check` in the archive's `manifest.json`**, so a transfer
  that corrupted the database is visible before it is imported.
- **It rewrites absolute paths on import.** `frames.path` and `notes.frame_path` are
  absolute; a different home needs a new prefix. `--root` names it, and the tool reports
  how many rows changed (1 359 on the measured move).
- **It verifies after restoring**: it prints table counts from the restored database and
  samples up to 5 000 frame paths, telling the reader when they do not resolve yet.
- **Screens are optional in the archive** (`--with-frames`), because they are 255 kB each
  and are easy to copy separately; text, config and collages are always packed (9 MB).

Full recipe, including the repository clone, the systemd enable step and the Plasma-only
KWin script: `docs/MOVING.md`.

---

## 15. Verification recipes

What counts as evidence for each area. A change is not done until one of these has been
read, not assumed.

| Area | How to prove it |
|---|---|
| capture | `ls -la ~/Videos/daylapse/frames/$(date +%F)` grows; `systemctl --user status daylapse.service` active; `daylapse status` |
| OCR and search | `daylapse search "some words you know were on screen"` returns a session with a plausible span |
| notes and tasks | `daylapse notes --day TODAY`; `daylapse todos` after writing `- [ ] thing` |
| planner store | `bin/daylapse-index slot ls --day YYYY-MM-DD` and compare with the intended range |
| planner UI | `DAYLAPSE_GUI_DEBUG=1` instance; journal lines `ribbon select id=`, `ribbon open id=`, `slot editor …`, `slot editor esc: cancelled`, `splitter moved: …`, `splitter: frames=…`, `preview pan: …` |
| panel layout | screenshot the window (`import -window <id>`) and measure pixels in it; do not trust the stylesheet to have done what it says |
| screenshots for docs | `bash ci/demo-shots.sh docs/screens` builds a synthetic archive in `/tmp/dl-demo`, then capture the states listed in section 8.0 against it |
| collage | `daylapse collage --list` for the picks, then delete-and-rebuild one day and compare file sizes |
| export | `daylapse export TODAY` and read the markdown |

**Driving a test instance.** A private runtime directory gives the test panel its own
socket, so it does not hand over to the real one:

```bash
mkdir -m 700 /tmp/dl-test
systemd-run --user --unit=dltest --collect \
  --setenv=QT_QPA_PLATFORM=xcb --setenv=DISPLAY="$DISPLAY" \
  --setenv=DBUS_SESSION_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS" \
  --setenv=XDG_RUNTIME_DIR=/tmp/dl-test --setenv=DAYLAPSE_GUI_DEBUG=1 \
  --setenv=PATH="$HOME/.local/bin:/usr/bin" "$HOME/.local/bin/daylapse-gui"
pid=$(pgrep -x daylapse-gui | tail -1); win=$(xdotool search --pid $pid | head -1)
import -window "$win" /tmp/shot.png
```

Then read the journal for the debug lines and read the database for the result. Kill the
test instance afterwards and leave exactly one panel running.

**What the debug environment logs:** `DAYLAPSE_GUI_DEBUG=1` turns on the ribbon and
preview probes, the splitter geometry line at startup and the editor open/cancel lines.
It must never change behaviour, only observation.

---

## 16. Versioning, commits, documentation

- Versions are `1.MINOR.PATCH`, tagged `v1.MINOR.PATCH` and pushed with the branch
  (`git push origin main wave1 --follow-tags`). A UI change that a person can see is a
  minor bump; a fix or a pixel-level correction is a patch.
- Commit subject: `<area>: <what changed in the imperative>`. Body: why, what was
  rejected, and how it was verified — including the numbers when there are numbers.
- Update `README.md` in the same commit when the user-facing surface changes. A stale
  README is a defect (two bullets describing the removed status and transport rows
  survived for days).
- `.github/workflows/` needs `gh auth refresh -s workflow` before it can be pushed; the
  file is currently untracked for that reason.
- Do not rewrite history to hide a mistake; the pitfall list above exists because those
  mistakes were recorded.

---

## 17. Portability and known limits

- **Capture is Linux-specific**: systemd user units, `spectacle`/`grim`/`maim`/
  `gnome-screenshot`, and the KWin title script.
- **The panel has only been run on KDE Plasma 6 / Wayland with Qt on XWayland for test
  instances.** The XFCE capture branch (`maim`/`grim`) and the GNOME `gnome-screenshot`
  path exist in code and have never been exercised. Do not describe them as working.
- **The collage and export paths are portable** in principle — ImageMagick plus
  standard-library Python, with the v6/v7 split and a font-file candidate list for
  macOS and Windows — but only Linux has been run.
- **`Ctrl+wheel` preview zoom is wired but was not exercised** (wheel delivery is
  refused on this session, like synthetic drags). The buttons and the pan path are
  verified.
- **The OCR strip is tuned for a 1080p screen at typical scaling.** `STRIP_HEIGHT` is
  14 %, which covers title, tabs and address bar there; a different resolution may need
  a different strip.
- **One timezone, one user.** `day` strings assume a single local timezone.
- **A rewritten frame line is not in the full-text index.** `daylapse label` writes
  `frames.label`, and the panel shows it, but `frames_fts` keeps the OCR text and the
  automatic title. Search therefore finds what the screen said, not what the person
  wrote. Fixing it means either rebuilding that frame's FTS row on label or querying
  `label` beside the index; until then treat search as an archive-of-OCR feature.
- **A day of near-identical frames collapses to one collage cell.** The first selection
  step drops runs whose neighbouring frames differ by a mean of ≤2, which is correct for
  a real day and looks broken on the synthetic demo where every frame is the same
  drawing with a different word.

---

## 18. Extension points

Where to make the common kinds of change, so the next person does not read 3,500 lines
to find the seam.

| Want | Touch |
|---|---|
| another kind of planner block | `slots.state` values + the painter's colour switch in `Ribbon::paintEvent` + the CLI's `slot state` choices |
| a new panel control | the control row in `MainWindow`'s constructor, `cueStyle()` for the look, and measure the minimum width afterwards |
| another CLI verb in the panel | add a socket command next to the existing `cmd.startsWith(...)` chain, then a `--flag` that sends it |
| a new indexer subcommand | `bin/daylapse-index` argparse tree; test it against a copy of the DB before pointing the panel at it |
| a new column in the frames list | `framesList_` population in `refreshFrames()` and the corresponding field in `daylapse-index meta --json` |
| different ribbon geometry | the `k*` constants at the top of the `Ribbon` class; `kRibbonH` is derived |
| a different zoom ladder | `zoomBy()`'s `steps[]` |
| a perpetual archive format, or a retention policy | `docs/FUTURE.md` — designed, not built; §18.1 below |

### 18.1 Designed and deliberately not built

`docs/FUTURE.md` holds two designs with their measurements, so nobody re-derives them:

1. **Plain-file archive.** `day.json` per day as the source of truth for titles, OCR,
   labels, notes, planner and tasks; the database demoted to a disposable cache holding
   the full-text index and change fingerprints. A frame's identity becomes day folder plus
   timestamp, which removes the absolute-path rewrite that `daylapse-move --root` exists
   to do. The cheap first step is `daylapse export --json`, which needs no change to the
   storage engine.
2. **Retention over years.** Measured: 253 kB per frame, 87 MB per day at 60 s cadence,
   ~63 GB for two years. Zip saves 21 %, recompression to 1 280 px / q70 saves 62 %,
   keeping only the collage and text saves 97 %. **The daily collage is the durable
   picture** (1.5–2.2 MB, 0.7 GB a year); day videos are a CLI extra that nothing depends
   on and are excluded from the plan.

---

## 19. Glossary

- **frame** — one JPEG screenshot, `YYYYMMDD-HHMMSS.jpg`, inside a day directory.
- **day** — a local calendar date, `YYYY-MM-DD`, as a string everywhere.
- **slot / planner entry / block** — a planned or annotated range of time in the
  planner lane, stored in the `slots` table.
- **ribbon** — the two-lane horizontal strip at the bottom: capture lane above, planner
  lane below.
- **capture lane** — the read-only 14 px lane showing when frames exist (blue) and when
  capture was paused (amber).
- **fit** — the ribbon's zoom where a whole day spans the viewport
  (`viewportWidth / 24` px per hour).
- **session (search)** — consecutive matching frames grouped by a 300-second silence or
  a change of site/application.
- **collage** — a PNG of nine distinctive frames from one day, with captions.
- **OCR** — optical character recognition, here `tesseract` over the top strip of a
  frame.
- **FTS** — SQLite full-text search (`fts5` virtual tables).
- **IPC** — inter-process communication over the panel's Unix socket.
- **SIGSTOP / SIGCONT** — the signals that pause and resume the capture process.
