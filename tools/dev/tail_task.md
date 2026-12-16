# 1NSANE (2000) recompiled: where each car's taillights are

The game draws a red glow at each of a car's tail and brake lamps, where the car's file puts them. On many
fan cars those are in the wrong place (on the trunk lid, above or behind the car, inside the body), so we
are checking every car by hand and moving the ones that are wrong. This batch: @CARS@.

## The evidence, one sheet per car (<car>.jpg)
- Top row, as the game draws the car on plain dark grey: left, **from the back**; right, **from its right
  side** (its front on the LEFT, its back on the RIGHT). Red soft spots are the game's own glows at its
  tail lamps (white ones at the front: headlights).
- Bottom row, the same two views as plots of the car's body (its vertices, grey dots) in the car's own
  frame, game units, a 20-unit grid labelled every 40: left, from the back: x across (+x on the RIGHT), y
  up; right, from its right side: z along the car (front, -z, on the LEFT; back, +z, on the RIGHT), y up.
  Circles: the car's lamp lines by kind: **red: tail lamps** (lit at night), **orange: brake lamps**, white:
  reversing lamps, dark blue: front lamps, grey: other.
- cars.json: per car, "box" (its body's min and max x y z) and "lamps" (each: "at" x y z, "kind", "index").
The plots and the pictures show the same car from the same sides, at different scales: match them by shape
(wheels, bumper, tail panel, roof).

## What counts as the taillights
The car's main red rear lamps on its back face (tail and brake lights). Not reversing lamps, not a centre
high brake light, not marker lamps. A pair either side of the middle.

## For each car, answer
- "ok": its tail and brake lamp lines (red and orange circles) already sit on the taillights (within about 4
  units in each direction), or close enough that a player would not notice.
- "fix": give where the taillights are: "middle" [x, y, z] (x the pair's middle, normally about 0; y the
  lamps' height; z the back surface of the lamp, its most rearward point, positive) and "either_side" (x
  from the middle to the centre of each lamp, positive). Read x and y from the back plot, y and z from the
  side plot.
- "unsure": when the sheet doesn't show it (no body, a car too odd to tell, no visible taillights); say why.
- "none": the car has no tail or brake lamp lines at all.
Also "note" (a few words).

Print your answer (only what you print comes back; files you write are lost): a line "BEGIN ANSWER", then one
JSON object {"<car>": {"verdict": "ok"|"fix"|"unsure"|"none", "middle": [x, y, z], "either_side": e, "note":
"..."}, ...} for every car of the batch (middle and either_side only for "fix"), then a line "END ANSWER",
then a one-line count of ok / fix / unsure / none.
