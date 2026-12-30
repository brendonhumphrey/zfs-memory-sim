#!/usr/bin/env python3
"""What holds the ABD arena's 64K spans, from mac/spans.d run beside
mac/pressure.sh: tools/spans.py TRACE[.gz] RUNDIR [SECONDS...]
Sizes are scaled up from the spans wholly in the 1 MiB in 16 that is traced.  SECONDS: moments to
describe, from the start of record.csv; by default the most memory stuck."""
import bisect, collections as C, csv, gzip, sys
WHO = {0: 'other', 1: 'ARC, read', 2: 'ARC, write'}
trace, run, *at = sys.argv[1:]
ev, clock = [], None
for l in (gzip.open if trace.endswith('.gz') else open)(trace, 'rt'):
    f = l.split()
    if len(f) < 3 or not f[0].isdigit(): continue
    if f[1] == 'T': clock = clock or int(f[2]) - int(f[0])
    else: ev.append((int(f[0]), f[1], int(f[2], 16), f[3:]))
ev.sort(key=lambda e: e[0])
ph = {l.strip().split(',')[1]: float(l.split(',')[0]) for l in open(run + '/phases.csv')}
rec = [(float(x['t_ms']) / 1000, int(x['spl_held']) / 2**20, int(x['arc_size']) / 2**20) for x in csv.DictReader(open(run + '/record.csv')) if x.get('timeouts')]
T = lambda us: (us + clock) / 1e6 - ph['record']

SPAN, MB = 65536, 2**20
whole = lambda b: b >> 20 == (b + SPAN - 1) >> 20
# A span of n bytes fits at 256 - 15 of the 256 pages of a megabyte.
SCALE = 16 * 256 / 241
bases = []			# of the spans held now, sorted
def span(a):
    i = bisect.bisect_right(bases, a) - 1
    return bases[i] if i >= 0 and a < bases[i] + SPAN else None

class State:
    def __init__(s): s.spans, s.use, s.mag, s.odd, s.quick, s.imports, s.full = {}, {}, {}, 0, 0, 0, 0; bases.clear()
    def do(s, e):
        t, k, a, x = e
        if k == 'I':
            s.imports += 1
            if a not in s.spans: bisect.insort(bases, a)
            s.spans[a] = t
        elif k == 'R':
            if a in s.spans:
                s.quick += t - s.spans.pop(a) < 1000; bases.remove(a)
                s.full += any(a + i * 4096 in s.use or a + i * 4096 in s.mag for i in range(16))
        elif k == 'A': s.mag.pop(a, None); s.use[a] = (t, int(x[0]), int(x[1]), x[2])
        elif k == 'F': s.mag[a] = s.use.pop(a, (t, 0, 0, ''))
        elif k == 'S': s.mag.pop(a, None); s.use.pop(a, None)
    def sizes(s):
        """Whole spans, and what's in them."""
        w = {b for b in s.spans if whole(b)}
        u = {a: v for a, v in s.use.items() if span(a) in w}
        g = {a: v for a, v in s.mag.items() if span(a) in w}
        return w, u, g
def replay(moments):
    s, i = State(), 0
    for m in moments:
        while i < len(ev) and T(ev[i][0]) <= m: s.do(ev[i]); i += 1
        yield m, s
last = rec[-1][0]
mib = lambda pages: pages * SCALE / 256
print(f"{len(ev)} events; {'s':>4}{'held':>7}{'ARC':>6} | spans MiB  in use  magazines  free")
worst = (0, 0)
for m, s in replay([x for x in range(-5, int(last))]):
    w, u, g = s.sizes(); n, u, g = len(w) * 16, len(u), len(g); free = mib(n - u - g)
    if m % 3 == 0:
        h = min(rec, key=lambda r: abs(r[0] - m))
        print(f"{m:21}{h[1]:7.0f}{h[2]:6.0f} | {mib(n):9.0f}{mib(u):8.0f}{mib(g):11.0f}{free:6.0f}")
    if m > 15: worst = max(worst, (free, m))
print(f"traced spans imported {s.imports}, given back within 1 ms {s.quick}, given back with chunks in them {s.full} (should be 0)")
for m, s in replay([float(x) for x in at] or [worst[1]]):
    now = max((e[0] for e in ev if T(e[0]) <= m))
    w, use, mag = s.sizes(); n, u, g = len(w), len(use), len(mag)
    per, useonly = C.Counter(span(a) for a in (*use, *mag)), C.Counter(span(a) for a in use)
    print(f"\nAt {m:g} s, {n} spans traced: {mib(n*16):.0f} MiB of spans, {mib(u):.0f} in use, {mib(g):.0f} in magazines, {mib(n*16-u-g):.0f} free; {(u+g)/max(n,1):.1f} chunks a span")
    h, hu = C.Counter(per[x] for x in w), C.Counter(useonly[x] for x in w)
    print("  spans by chunks left: " + ', '.join(f"{k}: {100*h[k]/n:.0f}%" for k in sorted(h)))
    print("  by chunks in use:     " + ', '.join(f"{k}: {100*hu[k]/n:.0f}%" for k in sorted(hu)))
    print(f"  held only by magazines {100*sum(1 for x in w if per[x] and not useonly[x])/n:.0f}%")
    c = C.Counter((WHO[v[1]], v[2]) for v in use.values())
    print("  in use: " + '; '.join(f"{o}, {z/1024:g}K {100*k/max(u,1):.0f}%" for (o, z), k in c.most_common(8)))
    ages = sorted((now - v[0]) / 1e6 for v in use.values())
    if ages: print("  age, s: " + ', '.join(f"{p}% under {ages[int(len(ages)*p/100)]:.1f}" for p in (5, 25, 50, 75, 95)) + f"; from before the pressure {100*sum(T(v[0]) < ph['take']-ph['record'] for v in use.values())/len(ages):.0f}%")
    order = sorted(per[x] for x in w); tot = 0; line = []
    for i, k in enumerate(order):
        tot += k
        if i + 1 in (n // 4, n // 2, 3 * n // 4): line.append(f"{100*(i+1)/n:.0f}% of the spans hold {mib(tot):.0f} MiB of chunks")
    print("  emptiest first: " + ', '.join(line))
# Do the same pages go round?  Before, in and after the pressure.
print("\nTraced allocations, and where the chunk came from:")
take, after = ph['take'] - ph['record'], ph['after'] - ph['record']
for lo, hi in ((0, take), (take + 9, take + 18), (after - 6, after + 1)):
    where, since, src, pages, used = {}, {}, C.Counter(), C.Counter(), []
    for t, k, a, _ in ev:
        if T(t) >= hi: break
        if T(t) >= lo and k == 'A': pages[a] += 1; src[where.get(a, 'arena')] += 1
        if T(t) >= lo and k == 'F' and where.get(a) == 'use': used.append((t - since[a]) / 1e6)
        if k in 'AFS': where[a] = {'A': 'use', 'F': 'magazine', 'S': 'arena'}[k]; since[a] = t
    n = sum(pages.values())
    print(f"  {lo:.0f} to {hi:.0f} s: {n}, {100*src['magazine']/max(n,1):.1f}% from magazines; {len(pages)} pages, each used {n/max(len(pages),1):.1f} times, for {sorted(used)[len(used)//2] if used else 0:.2f} s (median)")
