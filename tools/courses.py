#!/usr/bin/env python3
"""tools/courses.py FILE.csv|DIR ...: the course of a copy or freeze run, from
splbench -G, or from the VM (a directory with sys.csv).  MiB and seconds."""
import csv, os, sys

def load(p):
    """[(t, arc, held, pages wanted, pressure level 0..2)]"""
    if not os.path.isdir(p):
        return [(float(r['t']), float(r['arc']), float(r['held']), int(r['wanted']), int(r['level']))
            for r in csv.DictReader(open(p))]
    out = []
    for r in csv.reader(open(p + '/sys.csv', errors='replace')):
        try: r = [float(x or 0) for x in r]
        except ValueError: continue
        # sysctl gives the level as 1, 2 or 4
        out.append((r[0], r[1] / 2**20, r[2] / 2**20, int(r[3]), {1: 0, 2: 1, 4: 2}.get(int(r[4]), 0)))
    f = p + '/phases.csv'
    if os.path.exists(f):   # only while files are copied with the ARC uncapped
        ph = {r[0]: (float(r[1]), float(r[2])) for r in list(csv.reader(open(f)))[1:]}
        out = [x for x in out if ph['capped1'][1] <= x[0] < ph['still'][0] or
            ph['capped2'][1] <= x[0] < ph['quiet2'][0]]
    return out

if __name__ == '__main__':
    print('%-32s %5s | %13s %13s | %4s %6s %6s | %s' % ('run', 's', 'ARC', 'held', 'want', 'median', 'most', 'raised'))
    for p in sys.argv[1:]:
        R = load(p)
        w = sorted(x[3] for x in R if x[3] > 0)
        n = len(R)
        dt = (R[-1][0] - R[0][0]) / n if not os.path.isdir(p) else 1
        print('%-32s %5.0f | %5.0f to %4.0f %5.0f to %4.0f | %3d%% %6d %6d | %3.0f s, %2.0f%%' % (
            os.path.basename(p.rstrip('/')).replace('.csv', ''), n * dt, min(x[1] for x in R), max(x[1] for x in R),
            min(x[2] for x in R), max(x[2] for x in R), 100 * len(w) / n, w[len(w) // 2] if w else 0,
            w[-1] if w else 0, sum(x[4] > 0 for x in R) * dt, 100 * sum(x[4] > 0 for x in R) / n))
