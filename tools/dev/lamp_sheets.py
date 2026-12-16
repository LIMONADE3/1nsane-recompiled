# tools/dev/lamp_sheets.py CARVIEW_OUT SHEETDIR: one sheet per car from tools/dev/carview.sh's output (OUT/, OUT.cars,
# OUT.data/<car>.json): its front and right side as the game draws them (dark grey), and under them its body's
# vertices from the same sides with a 20-unit grid (game units: x right, y up, z back; the front is -z), its lamp
# lines (blue: lit at night; grey: not) and HEADLIGHTS' pick now (red: the middle and either side). For the lamp
# review (issue #2).
import json, os, sys
from PIL import Image, ImageDraw
src, out = sys.argv[1], sys.argv[2]
# (ANSWERS=file: a review's answers drawn on too, green: its middle +/- either_side; only the cars in it)
ans = json.load(open(os.environ['ANSWERS'])) if os.environ.get('ANSWERS') else None
# MODE=tail: the taillight review's sheets: the car from the back and its right side, its lamps by kind (tail
# red, brake orange, reverse white, front faint blue), and no pick of ours
tail = os.environ.get('MODE') == 'tail'
KIND = {'rear': (255, 40, 40), 'brake': (255, 150, 0), 'reverse': (255, 255, 255), 'front': (40, 60, 120), 'other': (110, 110, 110)}
os.makedirs(out, exist_ok=True)
W, H = 560, 420
for line in open(src + '.cars'):
    frame, car = line.split()[:2]
    if ans is not None and car not in ans:
        continue
    try:
        d = json.load(open('%s.data/%s.json' % (src, car)))
        shot = Image.open('%s/%s.ppm' % (src, frame)).convert('RGB')
    except (OSError, ValueError):
        continue
    sw, sh = shot.size
    front = shot.crop((0, int(sh * 0.05), sw // 2, sh // 2)).resize((W, H)) if not tail else \
        shot.crop((sw // 2, sh // 2, sw, int(sh * 0.95))).resize((W, H))
    side = shot.crop((sw // 2, int(sh * 0.05), sw, sh // 2)).resize((W, H))
    sheet = Image.new('RGB', (2 * W, 2 * H + 30), (20, 20, 20))
    sheet.paste(front, (0, 0)); sheet.paste(side, (W, 0))
    g = ImageDraw.Draw(sheet)
    if tail:
        g.text((6, 2 * H + 8), '%s%s' % (car, ('   review: %s %s' % (ans[car]['verdict'], ans[car].get('note', ''))) if ans is not None and car in ans else ''), fill=(255, 255, 255))
    else:
      g.text((6, 2 * H + 8), '%s   pick: %s%s' % (car, json.dumps(d.get('pick')), ('   review: %s %s' % (ans[car]['verdict'], ans[car].get('note', ''))) if ans is not None and car in ans else ''), fill=(255, 255, 255))
    if 'body' in d:
        lo, hi = d['box']
        def view(ox, a, b, flip):
            sc = min((W - 20) / ((hi[a] - lo[a]) * 1.15), (H - 30) / ((hi[b] - lo[b]) * 1.15))
            cx = ox + W / 2; cy = H + H / 2
            ma, mb = (lo[a] + hi[a]) / 2, (lo[b] + hi[b]) / 2
            P = lambda p: (cx + ((p[a] - ma) if not flip else -(p[a] - ma)) * sc, cy - (p[b] - mb) * sc)
            for t in range(-400, 401, 20):      # the grid, labelled every 40
                x, _ = P([t if a == 0 else 0, 0, t if a == 2 else 0]) if a != 1 else (0, 0)
                pa = [0, 0, 0]; pa[a] = t; px, _ = P(pa)
                pb = [0, 0, 0]; pb[b] = t; _, py = P(pb)
                if ox <= px < ox + W:
                    g.line([(px, H), (px, 2 * H)], fill=(45, 45, 45))
                    if t % 40 == 0: g.text((px + 2, H + 2), str(t), fill=(120, 120, 120))
                if H <= py < 2 * H:
                    g.line([(ox, py), (ox + W, py)], fill=(45, 45, 45))
                    if t % 40 == 0: g.text((ox + 2, py + 1), str(t), fill=(120, 120, 120))
            for p in d['body']:
                x, y = P(p); g.rectangle((x, y, x + 1, y + 1), fill=(170, 170, 170))
            for l in d['lamps']:
                x, y = P(l['at']); c = KIND.get(l.get('kind'), (110, 110, 110)) if tail else (60, 120, 255) if l['night'] else (110, 110, 110)
                g.ellipse((x - 4, y - 4, x + 4, y + 4), outline=c, width=2)
            pk = d.get('pick', {})
            if 'middle' in pk and not tail:
                m = pk['middle']; e = pk['either_side']
                for dx in (-e, e):
                    q = [m[0] + dx, m[1], m[2]]; x, y = P(q)
                    g.ellipse((x - 5, y - 5, x + 5, y + 5), outline=(255, 40, 40), width=2)
            if ans is not None and car in ans and ans[car].get('middle'):
                m = ans[car]['middle']; e = ans[car].get('either_side') or 0
                for dx in (-e, e):
                    x, y = P([m[0] + dx, m[1], m[2]])
                    g.ellipse((x - 7, y - 7, x + 7, y + 7), outline=(40, 255, 40), width=2)
            g.text((ox + W - 150, H + 4), ('from the back (x: + on the right)' if tail else 'from the front (x: + on the left)') if a == 0 else 'from its right (z: front, -, on the left)', fill=(200, 200, 200))
        view(0, 0, 1, not tail)     # from the front: the car's right (+x) on the left (from the back: on the right)
        view(W, 2, 1, False)    # from its right: the front (-z) to the left, as the picture above
    sheet.save('%s/%s.jpg' % (out, car), quality=88)
print(len(os.listdir(out)), 'sheets')
