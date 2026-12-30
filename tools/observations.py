#!/usr/bin/env python3
"""tools/observations.py: the graphs in docs/observations, from results/mac."""
import csv
M = 2**20
BLUE, ORANGE, AQUA, INK, GREY, GRID = '#257de0', '#f47230', '#00b894', '#191919', '#666666', '#e7e7e7'
OUT = 'docs/observations/'
def rec(d):
    r = [x for x in csv.DictReader(open(f'results/mac/{d}/record.csv')) if x.get('timeouts')][::10]
    return [(float(x['t_ms']) / 1000, int(x['spl_held']) / M, int(x['arc_size']) / M) for x in r]
def svg(name, w, h, body):
    open(OUT + name + '.svg', 'w').write(f'<svg xmlns="http://www.w3.org/2000/svg" width="{w}" height="{h}" viewBox="0 0 {w} {h}" '
        f'font-family="Helvetica Neue,Helvetica,Arial,sans-serif" font-size="13"><rect width="{w}" height="{h}" fill="#fff"/>' + ''.join(body) + '</svg>\n')
def text(x, y, s, size=13, fill=GREY, anchor='start', weight=400):
    return f'<text x="{x:.1f}" y="{y:.1f}" font-size="{size}" fill="{fill}" text-anchor="{anchor}" font-weight="{weight}">{s}</text>'
def line(x1, y1, x2, y2, c=GRID, w=1, dash=''):
    return f'<line x1="{x1:.1f}" y1="{y1:.1f}" x2="{x2:.1f}" y2="{y2:.1f}" stroke="{c}" stroke-width="{w}"{dash and f" stroke-dasharray={chr(34)}{dash}{chr(34)}"}/>'
def legend(x, y, items):
    o = []
    for c, s, w in items:
        o += [line(x, y - 4, x + 20, y - 4, c, 3), text(x + 27, y, s)]; x += w
    return o
def curve(pts, c): return f'<polyline fill="none" stroke="{c}" stroke-width="2" stroke-linejoin="round" stroke-linecap="round" points="' + ' '.join(f'{x:.1f},{y:.1f}' for x, y in pts) + '"/>'
def yaxis(x0, w, Y, ticks, labels=True):
    return [z for v in ticks for z in [line(x0, Y(v), x0 + w, Y(v))] + ([text(x0 - 8, Y(v) + 4, f'{v:,}', anchor='end')] if labels else [])]

# 1. Memory held and the ARC, squeezed, at three intervals
W, H, L, T, G = 330, 230, 62, 118, 26
o = [text(L, 28, 'After the ARC collapses, the memory stays with ZFS until the magazines are reaped', 18, INK, weight=600),
     text(L, 50, 'MiB. Four programs take 14 GB between them and let go, three times (shaded). One run each, unpatched apart from the interval.')]
o += legend(L, 76, [(BLUE, 'Held by ZFS from macOS', 200), (ORANGE, 'ARC', 80)])
for i, ms in enumerate((15000, 5000, 1000)):
    d = f'interval/14g-{ms}-1'; x0 = L + i * (W + G)
    t0 = float(open(f'results/mac/{d}/phases.csv').readline().split(',')[0])
    ev = [(e['event'], float(e['time']) - t0) for e in csv.DictReader(open(f'results/mac/{d}/hog.csv'))]
    X = lambda t: x0 + W * (t - 10) / 60
    Y = lambda v: T + H - H * v / 3500
    o.append(text(x0, T - 14, f'Reaping every {ms // 1000} s' + (' (as now)' if ms == 15000 else ''), 14, INK, weight=600))
    for (a, ta), (_, tb) in zip(ev, ev[1:]):
        if a in ('take', 'full'): o.append(f'<rect x="{X(ta):.1f}" y="{T}" width="{X(tb) - X(ta):.1f}" height="{H}" fill="#f3f3f3"/>')
    o += yaxis(x0, W, Y, (0, 1000, 2000, 3000), i == 0)
    for t in range(10, 71, 10): o.append(text(X(t), T + H + 20, f'{t - 10}' + (' s' if t == 70 else ''), anchor='middle'))
    s = [r for r in rec(d) if 10 <= r[0] <= 70]
    o += [curve([(X(r[0]), Y(r[k])) for r in s], c) for k, c in ((1, BLUE), (2, ORANGE))]
svg('1-reap-interval', L + 3 * W + 2 * G + 24, T + H + 38, o)

# 2. Where ABD memory is: tools/where.py on results/mac/press/14g-where2
def abd(p):
    a = dict(l.rstrip('\n').split(': ', 1) for l in open(p) if ': ' in l)
    c = lambda k: int(a['kstat.unix.kmem_cache.abd_chunk.' + k])
    v = lambda k: int(a['kstat.vmem.vmem.abd_cache.' + k])
    return c('buf_inuse') * c('buf_size') / M, c('buf_constructed') * c('buf_size') / M, (v('mem_total') - v('mem_inuse')) / M
L, W, T, B, R = 250, 620, 108, 22, 52
o = [text(24, 28, 'First the magazines hold it, then fragmented spans do', 18, INK, weight=600),
     text(24, 50, 'ABD memory held from macOS, MiB. 14 GB of pressure, reaping every 15 s, one run.')]
o += legend(24, 78, [(BLUE, 'In use', 84), (ORANGE, 'Idle in magazines', 156), (AQUA, 'Free, in 64K spans that can\'t go back', 260)])
for i, (f, s) in enumerate((('squeezed1', '8 s into the squeeze'), ('squeezed2', '28 s into the squeeze'), ('returned', 'Just after the magazines went'))):
    y, x = T + i * R, L; v = abd(f'results/mac/press/14g-where2/{f}.txt'); print(f, [round(k) for k in v], round(sum(v)))
    o.append(text(L - 12, y + 16, s, fill=INK, anchor='end'))
    seg = [(k, c) for k, c in zip(v, (BLUE, ORANGE, AQUA)) if k >= 1]
    for j, (k, c) in enumerate(seg):
        w = W * k / 2500; o.append(f'<rect x="{x:.1f}" y="{y}" width="{w - (2 if j < len(seg) - 1 else 0):.1f}" height="{B}" fill="{c}"/>')
        if w > 60: o.append(text(x + w / 2, y + 16, f'{k:,.0f}', fill=INK, anchor='middle', weight=600))
        x += w
    o.append(text(x + 8, y + 16, f'{sum(v):,.0f} in all'))
svg('2-where-the-memory-is', L + W + 90, T + 3 * R - 12, o)

# 3. The ARC with no pressure at 1 s, with and without the request on release
L, W, H, T = 62, 800, 260, 112
o = [text(L, 28, 'Reaping every second shrinks the ARC, unless freeing a span stops asking it to', 18, INK, weight=600),
     text(L, 50, 'ARC size, MiB. Reading and writing with no memory pressure, reaping every 1 s. Same kext and boot, two runs each.')]
o += legend(L, 78, [(BLUE, 'As now', 90), (ORANGE, 'Without the request in abd_data_release()', 300)])
X = lambda t: L + W * t / 70
Y = lambda v: T + H - H * v / 3500
o += yaxis(L, W, Y, (0, 1000, 2000, 3000))
for t in range(0, 71, 10): o.append(text(X(t), T + H + 20, f'{t}' + (' s' if t == 70 else ''), anchor='middle'))
for w, c in (('on', BLUE), ('off', ORANGE)):
    for n in (1, 2):
        s = rec(f'release/calm-1000-{w}-{n}'); print(w, n, 'mean', round(sum(r[2] for r in s) / len(s)))
        o.append(curve([(X(r[0]), Y(r[2])) for r in s if r[0] <= 70], c))
svg('3-arc-without-pressure', L + W + 30, T + H + 38, o)

# 4. Memory held after the ARC collapses, with both settings; nine runs in one boot
L, W, H, T, GX, GY = 62, 380, 170, 126, 34, 70
o = [text(L, 28, 'Memory goes back sooner with quicker reaping, and further with the switch on', 18, INK, weight=600),
     text(L, 50, 'MiB, by seconds from the ARC\'s collapse. 14 GB of pressure, ending at 23 to 27 s. Every untraced run: two each, three of the last.')]
o += legend(L, 78, [(BLUE, 'Held by ZFS from macOS', 200), (ORANGE, 'ARC', 80)])
for i, (s, runs) in enumerate((('15 s, switch off (stock)', ('frag/14g-off-1', 'frag/14g-off-2')), ('15 s, switch on', ('frag/14g-on-1', 'frag/14g-on-2')),
                               ('5 s, switch off', ('both/14g-5000-off-1', 'both/14g-5000-off-2')), ('5 s, switch on', tuple(f'both/14g-5000-on-{n}' for n in (1, 2, 3))))):
    x0, y0 = L + i % 2 * (W + GX), T + i // 2 * (H + GY)
    X = lambda t: x0 + W * (t + 3) / 34
    Y = lambda v: y0 + H - H * v / 3500
    o.append(text(x0, y0 - 12, s, 14, INK, weight=600))
    o += yaxis(x0, W, Y, (0, 1000, 2000, 3000), i % 2 == 0)
    for t in range(0, 31, 5): o.append(text(X(t), y0 + H + 20, f'{t}' + (' s' if t == 30 else ''), anchor='middle'))
    rs = []
    for d in runs:
        r = rec(d); c = next(x[0] for x in r if x[0] > 15 and x[2] < 1000)
        rs.append([(t - c, h, a) for t, h, a in r if -3 <= t - c <= 31])
    for k, c in ((2, ORANGE), (1, BLUE)): o += [curve([(X(r[0]), Y(r[k])) for r in s], c) for s in rs]
svg('4-reaping-and-the-switch', L + 2 * W + GX + 30, T + 2 * H + GY + 38, o)
