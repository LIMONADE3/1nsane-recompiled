# tools/dev/lamp_table.py ANSWER.json... > assets/lamps.txt: the lamp table from the lamp review's answers
# (tools/dev/lamp_batches.py, lamp_task.md): every car answered "ok" or "fix" (its headlights' middle and either
# side), sorted by name; "unsure" ones are left out (HEADLIGHTS works them out as before).
import json, sys
cars = {}
for f in sys.argv[1:]:
    cars.update(json.load(open(f)))
print('# The lamp table: each car\'s headlights (runtime/headlights.c "The lamp table"), game units in the car\'s own')
print('# frame: x across, y up, z along (its front -z); the pair\'s middle at its front surface, and either side.')
print('# Reviewed car by car against the car as the game draws it (tools/dev/carview.sh, lamp_sheets.py; issue #2).')
print('# car  x  y  z  either_side  (what they are)')
for car in sorted(cars):
    a = cars[car]
    if a.get('verdict') not in ('ok', 'fix') or not a.get('middle'):
        continue
    m = a['middle']; e = a.get('either_side') or 0
    print('%-12s %7.1f %7.1f %7.1f %6.1f   # %s' % (car, m[0], m[1], m[2], abs(e), a.get('kind', '')))
