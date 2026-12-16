# 1NSANE (2000) recompiled: where each car's headlights are (GitHub issue #2)

We add headlight beams and lamp glows to the game's cars at night. Each beam and its two glows must start
at the car's own headlights. Some cars get them in the wrong place (on the hood, at the wheel hubs, in
front of the car), so we are checking every car by hand. This batch: @CARS@.

## The evidence, one sheet per car (<car>.jpg)
- Top row, as the game draws the car on plain dark grey: left, **from the front**; right, **from its right
  side** (its front on the LEFT of the picture). White soft spots are the game's own lamp glows, drawn at
  the car's lamp lines; a red glow is a tail light.
- Bottom row, the same two views as plots of the car's body (its vertices, grey dots) in the car's own
  frame, game units, with a 20-unit grid labelled every 40: left, from the front: x across (+x on the
  LEFT of the plot, as the car's right side faces you), y up; right, from its right side: z along the car
  (its front, -z, on the LEFT), y up. Circles: the car's lamp lines (blue: lit at night; grey: not lit).
  **Red circles: where we put the headlights now** (the pair: middle +/- either_side in x).
- The bottom line: the car's file name and our pick now ("source": "vht" from its lamp lines,
  "shape" a guess from its body's shape, "none").
- cars.json: per car, "box" (its body's min and max x y z), "lamps" (each lamp line: "at" x y z,
  "night" 1 if lit at night, "index"), "pick" (as on the sheet).
The plots and the pictures show the same car from the same sides, at different scales: match them by
shape (wheels, bumper, grille, roof).

## What counts as the headlights
The car's main forward driving lamps on its front face: the ones a driver turns on at night. Not tail
lights, not side marker or indicator lamps, not a roof light bar or bull-bar spotlights when the car has
real headlights; if it has no headlights at all, use the lamps that light the road ahead (a light bar,
grille lamps), and say so. A pair either side of the middle (a single central lamp: either_side 0).

## For each car, answer
- "ok": our red pick is on the headlights (within about 4 units in each direction).
- "fix": give where they are: "middle" [x, y, z] (x the pair's middle, normally about 0; y the lamps'
  height; z the front surface of the lamp, its most forward point) and "either_side" (x from the middle to
  each lamp, positive). Read x and y from the front plot, y and z from the side plot. Where a lamp line
  (circle) sits on the headlight, use its numbers from cars.json (and say which "index"); else read the
  plots' grid.
- "unsure": when the sheet doesn't show it (no body, a car too odd to tell); say why.
Also "kind": "headlights", "lightbar", "grille", ... (what you used), and "note" (a few words).

Print your answer (only what you print comes back; files you write are lost): a line "BEGIN ANSWER", then one
JSON object {"<car>": {"verdict": "ok"|"fix"|"unsure", "middle": [x, y, z], "either_side": e, "kind": "...",
"lamp_indices": [..], "note": "..."}, ...} for every car of the batch (middle and either_side also for "ok": copy
our pick), then a line "END ANSWER", then a one-line count of ok / fix / unsure.
