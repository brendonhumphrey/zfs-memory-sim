#!/usr/bin/env python3
"""tools/vm-results.py [DIR ...]: one line for each hang.sh run in results/vm.
Times are seconds from the start of memory_pressure; memory is in MiB."""
import csv, glob, statistics as st, sys

def f(x):
    try: return float(x)
    except (TypeError, ValueError): return 0.0

def rows(p):
    return [r for r in list(csv.reader(open(p)))[1:] if len(r) > 1]

print('%-26s %5s %5s | %5s %5s %5s | %5s %5s | %6s %5s %5s | %5s %4s %6s' % ('run', 'arc', 'held',
    'arc<', 'held<', 'held<', 'arc', 'held', 'write', 'write', 'write', 'gap', 'want', 'refus'))
print('%-26s %11s | %5s %5s %5s | %11s | %6s %5s %5s | %5s %4s %6s' % ('', 'before', '400', '1200',
    '650', '25-60 s', '25-60', 'n', 'max', 'max', 'max', 'ed'))
for d in sys.argv[1:] or sorted(glob.glob('results/vm/*-[hf][ar]*-[0-9]*')):
    t0 = f(open(d + '/pressure-start').read())
    b = [(f(r[0]) - t0, f(r[1]) / 2**20, f(r[2]) / 2**20, f(r[3]), f(r[5]) if len(r) > 5 else 0)
         for r in rows(d + '/beat.csv')]
    w = [(f(r[0]) - t0, f(r[1])) for r in rows(d + '/io.csv')]
    pre = [x for x in b if x[0] < 0]
    late = [x for x in b if 25 <= x[0] < 60]
    lw = [x[1] for x in w if 25 <= x[0] < 60]
    at = lambda i, lim: next(('%.1f' % x[0] for x in b if 0 < x[0] < 62 and x[i] < lim), '-')
    mean = lambda v: st.mean(v) if v else 0
    print('%-26s %5.0f %5.0f | %5s %5s %5s | %5.0f %5.0f | %6.2f %5d %5.1f | %5.1f %4.0f %6.0f' % (
        d.split('/')[-1], mean([x[1] for x in pre]), mean([x[2] for x in pre]), at(1, 400), at(2, 1200),
        at(2, 650), mean([x[1] for x in late]), mean([x[2] for x in late]), st.median(lw) if lw else 0,
        len(lw), max(x[1] for x in w), max(y[0] - x[0] for x, y in zip(b, b[1:])),
        max(x[3] for x in b), max(x[4] for x in b)))
