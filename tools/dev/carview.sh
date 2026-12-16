#!/bin/bash
# tools/dev/carview.sh OUT [N] (BG=light|dark, FAN=1: the fan cars too; SIZE=WxH): the car view (enhanced.c
# INSANE_CARVIEW): the vehicle screen's car held still on plain grey, seen from the front, both sides and the
# back, for N cars in the menus' order (CHANGE), one frame each: OUT/frame_NNNNN.ppm, and OUT.cars: each
# frame's car file name (from the log's "car view:" lines). Off-screen, --test with Enhanced on.
out=$1 n=${2:-20}
rm -rf "$out" "$out.user" "$out.data"; mkdir -p "$out" "$out.user"
cp ~/.local/share/1nsane-native/registry.txt "$out.user/"
{ grep -v -e '^widescreen' -e '^cheat_cars' -e '^mods' ~/.local/share/1nsane-native/options.txt
  echo "widescreen = off"; echo "cheat_cars = on"; if [ -n "${FAN:-}" ]; then echo "mods = on"; else echo "mods = off"; fi; } > "$out.user/options.txt"
[ -n "${FAN:-}" ] && printf 'cars %s\n' ~/.local/share/1nsane-native/modcache/Vehicles > "$out.user/mods.txt"
# TAILS=file: a taillights.txt for the user folder (headlights.c "The tail lamps"; tested with HEADLIGHTS on)
[ -n "${TAILS:-}" ] && { cp "$TAILS" "$out.user/taillights.txt"; sed -i "/^headlights/d" "$out.user/options.txt"; echo "headlights = on" >> "$out.user/options.txt"; }
# CARS=file (one car file name a line): those cars in turn, whatever their class (INSANE_CARVIEW_LIST);
# else CHANGE pressed, which steps through the shown car's class only
keys="900:RETURN*10" list=""
[ -n "${CARS:-}" ] && n=$(grep -c . "$CARS")
for ((i = 0; i < n; i++)); do f=$((1100 + 90 * i)); [ -z "${CARS:-}" ] && keys="$keys,$f:RIGHT*4"; list="$list${list:+,}$((f + 70))"; done
# (UP, which does nothing on the one-line page, every 600 frames: the menus left idle start the game's demo race)
for ((f = 1500; f < 1100 + 90 * n; f += 600)); do keys="$keys,$((f + 45)):UP*2"; done
mkdir -p "$out.data"
env ${FAN:+INSANE_MODS=1} ${CARS:+INSANE_CARVIEW_LIST=$CARS} INSANE_CARVIEW_DATA="$out.data" INSANE_CARVIEW=tools/dev/carview-${BG:-light}.cfg INSANE_ENHANCED=1 INSANE_GPU_OFFSCREEN=1 \
  INSANE_GPU_OFFSCREEN_SIZE=${SIZE:-1600x1200} INSANE_KEYS="$keys" INSANE_DUMP_FRAMES="$out" INSANE_DUMP_EVERY=90 INSANE_DUMP_FROM=1170 \
  timeout 3000 ${BIN:-build/1nsane} --game ~/.local/share/1nsane-native/game --user "$out.user" --test \
  --frames $((1100 + 90 * n + 10)) --logfile "$out.log" >/dev/null 2>&1
echo "$out: exit $?"
# each dumped frame's car: the last "car view:" line logged before that frame
python3 - "$out" "$list" "${CARS:-}" <<'PY'
import re, sys
out, frames = sys.argv[1], [int(x) for x in sys.argv[2].split(',')]
names = [l.strip() for l in open(sys.argv[3]) if l.strip()] if sys.argv[3] else None
seen = []      # (frame, car)
frame = 0
for line in open(out + '.log', errors='replace'):
    m = re.search(r'frame (\d+)', line)
    c = re.search(r'car view: (.*)', line)
    if c: seen.append((frame, c.group(1).strip()))
with open(out + '.cars', 'w') as f:
    for k, fr in enumerate(frames):
        car = names[k] if names else (seen[min(k + 1, len(seen) - 1)][1] if seen else '?')
        f.write('frame_%05d %s%s\n' % (fr, car, '' if not names or any(n == car for _, n in seen) else ' (never shown)'))
PY
