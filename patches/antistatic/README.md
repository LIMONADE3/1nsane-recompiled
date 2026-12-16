# AntiStatic changes waiting for a toolkit release

Changes this game needs in the pinned AntiStatic (third_party/antistatic) that the toolkit hasn't
released yet. The Makefile applies them to the pinned copy before building its runtime (a patch already
in it is left alone), so local and release builds both carry them; delete each one when the game moves
to a release that has it.

- 0001-ws-projected-view.patch (2026-12-14, issue #14): in widescreen, views whose bounds a widened
  camera projected (1NSANE's in-car mirrors, 0x41cb20) also move their centre outward by the widening.
  The game side is widescreen.c's incar_mirrors hook (ws_projected_view_depth). Sent to the
  AntiStatic chat.
- 0002-model-shine-bias.patch (2026-12-15, issue #13): the game's shiny second pass over a model (SRCALPHA/ONE,
  ZBIAS 1, no depth writes, LEQUAL) got -256 depth units of bias on D24/D32, enough from a distant replay
  camera for the shine of hidden parts (the car's far side, its inside, the car behind) to land on the
  paint: cars looked see-through. That pass now keeps one native unit (it repeats the same mesh, so its
  depth already matches). Diagnosed and drafted by GPT-6.3 Astra, checked by Claude on a fan car's
  replay. Sent to the AntiStatic chat.
- 0003-projected-view-clear.patch (2026-12-15, issue #20): 0001 moved a projected view's draws (the in-car
  mirrors' pictures) to where the widened camera puts the glass, but not the view's depth clear. The game
  draws a mirror's picture, clears its viewport's depth, then draws the glass, whose depth gives the picture
  its shape: the part of the picture outside the old clear kept the reflected world's depth, so the
  interior failed against it there and the picture showed as a rectangle past the housing. The clear now
  moves with the draws. Diagnosed and drafted by GPT-6.3 Astra (its predicted seams matched the frames to the
  pixel), checked by Claude on the fan taxi's mirrors. Sent to the AntiStatic chat.
- 0002 updated 2026-12-16 (issue #21; first sent as a separate 0004, folded in because both change the
  same line and the build's already-applied check needs each patch to stand alone): no bias at all.
  One unit still let a hidden part's shine through when it sat one stored depth step behind the paint (NVIDIA
  picks D24, where a unit may count double; the reporter saw seats through a door from replay cameras). The
  same mesh redrawn lands on its own depth, which LEQUAL takes. Diagnosed by GPT-6.3 Astra; checked by Claude
  on AMD that the shine stays (the same replay frames before and after: 191 of 2.5 million pixels differ). Sent
  to the AntiStatic chat.
