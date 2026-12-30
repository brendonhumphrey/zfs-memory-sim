#!/usr/bin/env python3
"""Summarises runs of mac/load.sh: tools/real.py DIR...  (times per phase)"""
import csv, os, sys

PAGE = 4096
def num(x): return float(x) if x else 0.0

for d in sys.argv[1:]:
    ph = [l.strip().split(',') for l in open(os.path.join(d, 'phases.csv'))]
    t0 = float(ph[0][0])
    rows = [r for r in csv.DictReader(open(os.path.join(d, 'record.csv')))
            if r.get('mfu_ghost_hits')]
    print(f"\n{d}: {len(rows)} samples, latest {max(num(r['late_ms']) for r in rows):.1f} ms")
    print(f"{'phase':8}{'s':>6}{'ARC max':>9}{'held max':>9}{'held end':>9}"
          f"{'held-ARC':>9}{'alloc GiB':>10}{'free GiB':>9}{'free min':>9}"
          f"{'short %':>8}{'level>1':>8}{'hit %':>7}{'ghost':>8}")
    for (a, name), (b, _) in zip(ph, ph[1:]):
        lo, hi = (float(a) - t0) * 1000, (float(b) - t0) * 1000
        s = [r for r in rows if lo <= num(r['t_ms']) < hi]
        if not s: continue
        def col(c): return [num(r[c]) for r in s]
        def diff(c): return num(s[-1][c]) - num(s[0][c])
        M, G = 2**20, 2**30
        h, m = diff('arc_hits'), diff('arc_misses')
        gap = [num(r['spl_held']) - num(r['arc_size']) for r in s]
        print(f"{name:8}{(hi-lo)/1000:6.1f}{max(col('arc_size'))/M:9.0f}"
              f"{max(col('spl_held'))/M:9.0f}{col('spl_held')[-1]/M:9.0f}"
              f"{sum(gap)/len(gap)/M:9.0f}{diff('spl_malloc_bytes')/G:10.2f}"
              f"{diff('spl_free_bytes')/G:9.2f}{min(col('free'))*PAGE/M:9.0f}"
              f"{100*sum(x > 0 for x in col('short'))/len(s):8.1f}"
              f"{100*sum(x > 1 for x in col('level'))/len(s):8.1f}"
              f"{100*h/(h+m) if h+m else 0:7.1f}"
              f"{diff('mru_ghost_hits')+diff('mfu_ghost_hits'):8.0f}")
