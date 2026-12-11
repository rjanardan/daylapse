#!/usr/bin/env bash
# ci/demo-shots.sh — build the synthetic dataset used by the screenshots in
# SPEC.md and README.md, then capture the panel in the states worth showing.
#
# Nothing here touches the real archive: the panel runs with HOME, XDG_DATA_HOME
# and DAYLAPSE_DATA pointed at /tmp/dl-demo, and its config names /tmp/dl-demo/frames
# as the frames directory. Every frame is drawn by ImageMagick with a generic
# window name (Editor, Browser, Terminal, Notes) and grey content blocks, so the
# screenshots carry the layout without carrying anyone's screen.
#
# Usage: bash ci/demo-shots.sh [outdir]      (default: docs/screens)
set -u

DEMO=${DEMO:-/tmp/dl-demo}
OUT=${1:-docs/screens}
# Resolve the tools before HOME is repointed at the demo: a caller whose HOME is
# already the demo would otherwise look for them inside it.
REAL_HOME="$HOME"
IDX=$(command -v daylapse-index || echo "$REAL_HOME/.local/bin/daylapse-index")
GUI=$(command -v daylapse-gui   || echo "$REAL_HOME/.local/bin/daylapse-gui")
FONT=$(fc-match -f '%{file}' sans | head -1)
mkfile() { mkdir -p "$1"; }

mkfile "$OUT"
rm -rf "$DEMO"
mkfile "$DEMO/frames/2026-12-11"
mkfile "$DEMO/collages"
mkfile "$DEMO/data/daylapse"
mkfile "$DEMO/home/.config/daylapse"
mkfile "$DEMO/run"
chmod 700 "$DEMO/run"

printf 'interval=600\ndir=%s/frames\nout=%s\n' "$DEMO" "$DEMO" \
    > "$DEMO/home/.config/daylapse/config"

# ---- frames: 08:00-17:00 every 4 minutes, three named blocks ----------------
# Four minutes keeps each block inside the indexer's 300-second session gap, so a
# search returns one sitting per block instead of one row per frame.
draw() {   # draw <title> <path>
  magick -size 1440x900 xc:'#fbfbfb' \
    -fill '#e9e9e9' -draw 'rectangle 0,0 1440,104' \
    -fill '#3a3a3a' -font "$FONT" -pointsize 30 -annotate +44+64 "$1" \
    -fill '#efefef' -draw 'rectangle 0,104 1440,900' \
    -fill '#dcdcdc' -draw 'rectangle 40,140 700,860' \
    -fill '#e6e6e6' -draw 'rectangle 760,140 1400,480' \
    -fill '#d2d2d2' -draw 'rectangle 760,500 1400,860' \
    -fill '#c4c4c4' -draw 'rectangle 60,180 620,236' \
    -fill '#c4c4c4' -draw 'rectangle 60,256 560,312' \
    "$2"
}

: > "$DEMO/data/daylapse/focus.log"
mins=$((8 * 60))
end=$((17 * 60))
while [ "$mins" -lt "$end" ]; do
  hh=$((mins / 60)); mm=$((mins % 60))
  case "$hh" in
    8|9|10)   title="Editor";   app="editor"   ;;
    11|12|13) title="Browser";  app="browser"  ;;
    *)        title="Terminal"; app="terminal" ;;
  esac
  ts=$(printf '20261211-%02d%02d00' "$hh" "$mm")
  draw "$title" "$DEMO/frames/2026-12-11/$ts.jpg"
  epoch=$(date -d "2026-12-11 ${hh}:${mm}" +%s)
  printf '%s\t%s\t%s\n' "$epoch" "$app" "$title" >> "$DEMO/data/daylapse/focus.log"
  mins=$((mins + 4))
done

export HOME="$DEMO/home" DAYLAPSE_DATA="$DEMO/data/daylapse"

"$IDX" index --day 2026-12-11 --dir "$DEMO/frames" --force | tail -1

# ---- planner entries ---------------------------------------------------------
"$IDX" slot add "09:00-10:30 Deep work block"      --day 2026-12-11 >/dev/null
"$IDX" slot add "10:30-11:00 Stand-up and mail"    --day 2026-12-11 >/dev/null
"$IDX" slot add "12:30-13:30 Lunch"               --day 2026-12-11 >/dev/null
"$IDX" slot add "14:00-15:30 Review the draft"    --day 2026-12-11 >/dev/null
"$IDX" slot add "16:00-17:00 Reading"             --day 2026-12-11 >/dev/null
"$IDX" slot done 1   >/dev/null
"$IDX" slot missed 3 >/dev/null

# ---- notes: one per frame block, plus a day note with a task -----------------
"$IDX" note --frame "$DEMO/frames/2026-12-11/20261211-100000.jpg" \
        --text "outline the section, then the CLI notes" >/dev/null
"$IDX" note --day 2026-12-11 --text "- [ ] send the draft" >/dev/null

# ---- labels: one per block, so the list shows the "write once" rule ----------
label_block() {   # label_block <from-hour> <to-hour> <text>
  mins=$(($1 * 60))
  endm=$(($2 * 60))
  while [ "$mins" -lt "$endm" ]; do
    hh=$((mins / 60)); mm=$((mins % 60))
    f="$DEMO/frames/2026-12-11/$(printf '20261211-%02d%02d00' "$hh" "$mm").jpg"
    [ -f "$f" ] && "$IDX" label --frame "$f" --text "$3" >/dev/null
    mins=$((mins + 4))
  done
}
label_block 8 11 "Editor — outline the section"
label_block 11 14 "Browser — reference pages"
label_block 14 18 "Terminal — build and tests"

# ---- collage ----------------------------------------------------------------
"$IDX" collage 2026-12-11 --dir "$DEMO/frames" --out "$DEMO/collages/2026-12-11.png" >/dev/null

echo "dataset ready in $DEMO"
echo "capture with:"
echo "  HOME=$DEMO/home XDG_DATA_HOME=$DEMO/data DAYLAPSE_DATA=$DEMO/data/daylapse \\"
echo "    QT_QPA_PLATFORM=xcb XDG_RUNTIME_DIR=$DEMO/run $GUI"
echo
echo "then: $IDX stats   (expect 60 frames)"
