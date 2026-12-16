# tools/dev/lamp_batches.py CARVIEW_OUT SHEETDIR JOBDIR [PER]: the lamp review's batches for codex-run (issue #2):
# JOBDIR/bNN/ with TASK.md, cars.json (each car's box, lamp lines and HEADLIGHTS' pick now; the body left out,
# it's in the sheet) and the cars' sheets (tools/dev/lamp_sheets.py).
import json, os, shutil, sys
src, sheets, jobs = sys.argv[1:4]
per = int(sys.argv[4]) if len(sys.argv) > 4 else 40
cars = sorted(f[:-4] for f in os.listdir(sheets) if f.endswith('.jpg'))
task = open(os.path.join(os.path.dirname(__file__), os.environ.get('TASK', 'lamp_task.md'))).read()
for b in range(0, len(cars), per):
    d = os.path.join(jobs, 'b%02d' % (b // per))
    os.makedirs(d, exist_ok=True)
    info = {}
    for c in cars[b:b + per]:
        j = json.load(open('%s.data/%s.json' % (src, c)))
        j.pop('body', None)
        j['lamps'] = [dict(l, index=i) for i, l in enumerate(j.get('lamps', []))]
        info[c] = j
        shutil.copy(os.path.join(sheets, c + '.jpg'), d)
    json.dump(info, open(os.path.join(d, 'cars.json'), 'w'), indent=1)
    open(os.path.join(d, 'TASK.md'), 'w').write(task.replace('@CARS@', ', '.join(cars[b:b + per])))
print((len(cars) + per - 1) // per, 'batches')
