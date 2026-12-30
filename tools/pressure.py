#!/usr/bin/env python3
"""Summarises runs of mac/pressure.sh: tools/pressure.py [-s] DIR...
-s adds a line for each 5 s."""
import csv, os, sys

PAGE, M = 4096, 2**20
def num(x): return float(x) if x else 0.0
def load(p):
    try: return list(csv.DictReader(open(p)))
    except FileNotFoundError: return []

args = sys.argv[1:]
series = '-s' in args
for d in [a for a in args if a != '-s']:
    ph = dict(reversed(l.strip().split(',')) for l in open(os.path.join(d, 'phases.csv')))
    ph = {k: float(v) for k, v in ph.items()}
    t0 = ph['record']
    # The last line may be cut short.
    rows = [r for r in load(os.path.join(d, 'record.csv')) if r.get('timeouts')]
    T = lambda r: num(r['t_ms']) / 1000
    beats = [(num(b['time']) - t0, num(b['seconds'])) for b in load(os.path.join(d, 'beat.csv')) if b.get('seconds')]
    for h in load(os.path.join(d, 'hog.csv')):
        h['t'] = num(h['time']) - t0
        print(f"  {h['t']:6.1f} s  round {h['round']} {h['event']:5} {h['mib']:>6} MiB, swap {h['swap_mib']} MiB")
    print(f"{d}: {len(rows)} samples, slept {rows[-1]['slept_ms']} ms, latest {max(num(r['late_ms']) for r in rows):.0f} ms")
    print(f"  {'phase':7}{'s':>6}{'ARC min':>9}{'mean':>7}{'max':>7}{'held max':>9}{'end':>7}{'held-ARC':>9}"
          f"{'wants %':>8}{'median':>7}{'most':>6}{'raised %':>9}{'free min':>9}{'swapout':>8}{'beat':>6}{'timeouts':>9}{'hit %':>6}")
    names = ['record', 'take', 'after', 'end']
    for a, b in zip(names, names[1:]):
        lo, hi = ph[a] - t0, ph[b] - t0
        s = [r for r in rows if lo <= T(r) < hi]
        if not s: continue
        col = lambda c, k=1: [num(r[c]) / k for r in s]
        diff = lambda c: num(s[-1][c]) - num(s[0][c])
        arc, held = col('arc_size', M), col('spl_held', M)
        w = sorted(x for x in col('spl_wanted') if x > 0)
        h, m = diff('arc_hits'), diff('arc_misses')
        bt = max([g for t, g in beats if lo <= t < hi] or [0])
        print(f"  {a:7}{hi-lo:6.1f}{min(arc):9.0f}{sum(arc)/len(arc):7.0f}{max(arc):7.0f}{max(held):9.0f}{held[-1]:7.0f}"
              f"{sum(x-y for x, y in zip(held, arc))/len(s):9.0f}{100*len(w)/len(s):8.1f}"
              f"{w[len(w)//2] if w else 0:7.0f}{w[-1] if w else 0:6.0f}"
              f"{100*sum(x > 1 for x in col('level'))/len(s):9.1f}{min(col('free'))*PAGE/M:9.0f}"
              f"{diff('swapouts')*PAGE/M:8.0f}{bt:6.2f}{diff('timeouts'):9.0f}{100*h/(h+m) if h+m else 0:6.1f}")
    if series:
        print('      t  free  ARC target held shared private level wanted swapouts beat')
        for k in range(0, int(ph['end'] - t0), 5):
            s = [r for r in rows if k <= T(r) < k + 5]
            if not s: continue
            r = s[-1]; f = lambda c: num(r[c]) / M
            print(f"  {k:5} {num(r['free'])*PAGE/M:5.0f} {f('arc_size'):4.0f} {f('arc_c'):6.0f} {f('spl_held'):4.0f} {f('spl_shared'):6.0f}"
                  f" {f('spl_private'):7.0f} {max(num(x['level']) for x in s):5.0f} {max(num(x['spl_wanted']) for x in s):6.0f}"
                  f" {num(r['swapouts'])*PAGE/M:8.0f} {max([g for t, g in beats if k <= t < k+5] or [0]):.2f}")
