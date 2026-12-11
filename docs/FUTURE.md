# Future enhancement

Design notes, not commitments. Each entry says what the change is, why it is worth
doing, what it costs, and the measurements behind the numbers. Nothing here is required
for the program to work as it does today.

Measurements are from the archive on the development laptop on 2026-12-11: 1 365 frames
across five days, 346 MB, capture interval 60 s, 1 920 px wide screenshots.

---

## 1. A plain-file archive, with the database as a cache

### The problem it solves

`daylapse-move` already carries an archive between machines, but only by rewriting
absolute paths: a row in `frames` holds `/home/jana/Videos/daylapse/frames/…`, so a
different username or a different disk means an `update … set path = replace(...)` across
the table. Files have the same weakness only if they store absolute paths, and they do not
have to.

### The shape

```
   frames/2026-12-11/
     ├── 20261211-130500.jpg        the screens, referenced by folder + name
     ├── 20261211-130600.jpg
     └── day.json                   titles, OCR text, labels, notes,
                                    planner entries, tasks for that day

   ~/.local/share/daylapse/daylapse.db   cache: full-text index, change
                                         fingerprints, derived sittings
```

A frame's identity is its day folder plus its timestamp — never a prefix that a new
machine has to guess. `day.json` is a day of one's own writing: a person can read it, a
diff can show it, git can version it, and a lost database costs a rebuild rather than data.

Sketch of `day.json`:

```json
{
  "version": 1,
  "day": "2026-12-11",
  "capture": { "interval": 60, "screen": "eDP-1 1920x1200" },
  "frames": [
    { "t": "13:05:00", "app": "firefox", "title": "AWS Skill Builder",
      "url": "https://explore.skillbuilder.aws", "label": "Udemy course - AWS",
      "note": "" }
  ],
  "planner": [ { "start": "09:00", "end": "10:00", "text": "Udemy course", "done": true } ],
  "tasks":   [ { "text": "Send resume to Tarun", "done": false } ],
  "day_note": "Started the platform observability chapter."
}
```

### What must stay out of the files

- **Change fingerprints** (`frames.fp`) are binary; base64 in JSON roughly doubles them
  and buys nothing that a rebuild does not.
- **The full-text index.** It is derivable, it is large, and it is the one thing whose
  query language is worth having.

Those two are why this is a hybrid rather than a replacement. Pure JSON would mean
reimplementing search ranking and session detection in Python over 730 files — possible,
and `ripgrep` over a two-year archive (~150 MB of text) is fast enough — but it is writing
a query engine to avoid a dependency that already works.

### The cheap first step

`daylapse export --json [--day DATE]` that writes `day.json` from what the database
already holds. Read-only, no change to the storage engine, and it delivers the portable
artefact immediately. If, after a month of living with those files, the panel's search is
never opened, invert the design properly: files as truth, database as cache, `index
--force` rebuilding from `day.json`.

### Cost

- Panel data layer: every list, filter and count is SQL today; a file reader plus cache
  would sit under all of them. A few days of work, not an afternoon.
- Write safety becomes explicit: write to a temporary file, then rename.
- Two sources of truth during a migration, which is where bugs live. The `export --json`
  path avoids that entirely by keeping one source until the switch is deliberate.

---

## 2. Two years of screenshots, and what to keep

### The size of the problem

| | measured |
|---|---|
| one frame | **253 kB** (1 920 px JPEG) |
| one day at today's cadence | 329 frames, **87 MB** |
| one day, running all day at 60 s | 720 frames, 182 MB |
| two years at today's cadence | **~63 GB** |
| two years, all day every day | **~133 GB** |
| the text for two years | ~380 MB in the database, ~1.6 kB per frame |

The screenshots are 99 % of the bytes. Everything else — titles, OCR, notes, planner,
tasks, collages — is noise by comparison.

### Video is not part of this

`daylapse build` exists on the command line and is not required by anything: not by the
panel, not by search, not by the archive. It is a separate experiment, and the retention
plan below does not depend on it.

### Collages are the durable picture

One collage per day (3 × 3 cells, time and window title burned in) is **1.5–2.2 MB** —
about 0.7 GB per year, 1.4 GB over two years. That is the picture worth keeping: a day
reduced to nine moments, readable in five years without opening the program. It is also
the natural thing to attach to a journal entry.

### Levers, measured

| move | effect | keeps | loses |
|---|---|---|---|
| `zip -9` a day of frames | 68 MB → 54 MB, **−21 %** | everything | nothing but unpacking |
| recompress to 1 280 px / q70 | **−62 %** (1.77 MB → 0.68 MB on a 12-frame sample) | clickable frames, search hits open a picture | legibility of small text |
| delete frames, keep collage + text | **−97 %** | the day as a picture and as searchable text | individual frames |

Zipping is the weakest of the three: the bytes are already compressed, and the 21 % comes
from redundancy between near-identical frames rather than from the codec.

### A ladder that stays under 20 GB for two years

```
   last 90 days    full frames                      ~8 GB
   90 d – 1 year   frames at 1 280 px / q70         ~9 GB
   beyond 1 year   collage + day.json (or the DB)   ~0.9 GB/yr
                                                  ─────────
                                                   ~18 GB total
```

The text stays fully searchable at every tier; frames younger than a year still open in
the preview; older days open as a collage. Recompression is a background job — roughly an
hour per year of frames at the observed rate — and it is reversible in the sense that
nothing is deleted.

### When to bother

Not now: the archive is 346 MB and there are 315 GB free. The trigger is the folder
passing a share of the disk one is unhappy about, or a move to a smaller machine. The
first tier to add is recompression of anything older than a year, because it is a batch
job with no behaviour change.

---

## Not planned, deliberately

- **A server, an account, an upload.** Nothing leaves the machine.
- **Storing frames in the database.** They stay files; the database holds what is *about*
  them.
- **A plugin system for the panel.** The extension table in `SPEC.md` §18 names the seam
  for each likely change; that has been sufficient.
