#!/usr/bin/env python3
"""tools/figure.py > docs/vm-and-simulator.svg: the same test on macOS and in
the simulator, without and with the commits."""
import csv, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from courses import load
def vm(d, a, b):
    d = 'results/vm/' + d
    t0 = [float(r[1]) for r in csv.reader(open(d + '/phases.csv')) if r[0] == 'full1'][0]
    out = []
    for r in csv.reader(open(d + '/sys.csv')):
        try: r = [float(x or 0) for x in r]
        except ValueError: continue
        if a <= r[0] - t0 < b: out.append((r[0] - t0 - a, r[1] / 2**20, r[2] / 2**20))
    return out
sim = lambda f: [x[:3] for x in load('results/sim/' + f + '.csv')]
A, B = -70, 40
panels = [('macOS in a VM, unpatched', vm('half-copyhard-092323', A, B)), ('Simulator, unpatched', sim('copyhalf-stock-1')),
    ('macOS in a VM, with the commits', vm('halffinal-copyhard-094541', A, B)), ('Simulator, with the commits', sim('copyhalf-up-1'))]
W, H, L, T, GX, GY = 400, 190, 58, 92, 60, 66
top, span = 3500, 110
o = ['<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 %d %d" font-family="-apple-system,Helvetica,Arial,sans-serif" font-size="12">' % (L + 2 * W + GX + 24, T + 2 * H + GY + 50),
    '<rect width="100%" height="100%" fill="#fff"/>',
    '<text x="%d" y="24" font-size="16" font-weight="600" fill="#191919">After the ARC lets go, unpatched ZFS holds the memory</text>' % L,
    '<text x="%d" y="43" fill="#666">Copying files with ZFS allowed half of 8 GiB. MiB, over 110 seconds.</text>' % L]
x = L
for name, c in (('Held by ZFS from macOS', '#257de0'), ('ARC', SECOND := '#f47230')):
    o.append('<line x1="%d" x2="%d" y1="62" y2="62" stroke="%s" stroke-width="2"/><text x="%d" y="66" fill="#666">%s</text>' % (x, x + 18, c, x + 24, name)); x += 200
for i, (name, R) in enumerate(panels):
    x0, y0 = L + (i % 2) * (W + GX), T + (i // 2) * (H + GY)
    X = lambda t: x0 + W * min(t, span) / span
    Y = lambda v: y0 + H - H * v / top
    o.append('<text x="%d" y="%d" font-weight="600" fill="#191919">%s</text>' % (x0, y0 + 2, name))
    for v in (0, 1000, 2000, 3000):
        o.append('<line x1="%d" x2="%d" y1="%.1f" y2="%.1f" stroke="#e7e7e7"/><text x="%d" y="%.1f" text-anchor="end" fill="#666">%s</text>' % (x0, x0 + W, Y(v), Y(v), x0 - 8, Y(v) + 4, format(v, ',')))
    for t in range(0, 101, 20):
        o.append('<text x="%.1f" y="%d" text-anchor="middle" fill="#666">%d%s</text>' % (X(t), y0 + H + 18, t, ' s' if t == 100 else ''))
    for k, c in ((2, '#257de0'), (1, SECOND)):
        o.append('<polyline fill="none" stroke="%s" stroke-width="2" stroke-linejoin="round" points="%s"/>' % (c, ' '.join('%.1f,%.1f' % (X(r[0]), Y(r[k])) for r in R)))
o.append('</svg>')
print('\n'.join(o))
