# tools/dev/tail_table.py CARVIEW_OUT ANSWER.json... > assets/taillights.txt: the tail lamp table from the
# taillight review's answers (tools/dev/tail_task.md): for each car answered "fix", the shift on each side from
# its tail lamps' middle (its brake lamps' if it has no tail lamps; lamps within 4 units of the car's middle left
# out) to the reviewed taillight (middle +/- either_side, 2 units behind its surface), from the car view's data (CARVIEW_OUT.data/<car>.json).
import json, sys
src = sys.argv[1]
import os
glow = {l.strip() for l in open(os.path.join(os.path.dirname(__file__), 'tail_glow.txt')) if l.strip() and not l.startswith('#')}
ans = {}
for f in sys.argv[2:]:
    ans.update(json.load(open(f)))
print('# The tail lamps: each car\'s tail and brake lamps shifted (runtime/headlights.c "The tail lamps"), game units in')
print('# the car\'s frame: car, its right (+x) side\'s dx dy dz, its left side\'s dx dy dz. Made by tools/dev/tail_table.py')
print('# from a review of every car against the car as the game draws it (tools/dev/carview.sh, lamp_sheets.py MODE=tail).')
for car in sorted(ans):
    a = ans[car]
    if a.get('verdict') != 'fix' or not a.get('middle'):
        continue
    try:
        lamps = json.load(open('%s.data/%s.json' % (src, car))).get('lamps', [])
    except (OSError, ValueError):
        continue
    m, e = a['middle'], abs(a.get('either_side') or 0)
    shifts = []
    for sign in (1, -1):
        side = [l['at'] for l in lamps if l.get('kind') == 'rear' and l['at'][0] * sign >= 4]
        if not side:
            side = [l['at'] for l in lamps if l.get('kind') == 'brake' and l['at'][0] * sign >= 4]
        if not side:
            shifts.append(None)
            continue
        c = [sum(p[k] for p in side) / len(side) for k in range(3)]
        t = [m[0] + sign * e, m[1], m[2] + 2.0]    # (2 units out from its surface: the glow not half inside the body)
        shifts.append([t[k] - c[k] for k in range(3)])
    if None in shifts:
        continue
    print('%-12s %7.1f %7.1f %7.1f   %7.1f %7.1f %7.1f%s' % (car, *shifts[0], *shifts[1], '   glow' if car in glow else ''))
import os
hand = os.path.join(os.path.dirname(__file__), 'tail_hand.txt')
for line in open(hand):
    if line.strip() and not line.startswith('#') and line.split()[0] not in ans:
        print(line.split('#')[0].rstrip())
