#!/usr/bin/env python3
"""tools/dumps.py DIR ...: when the ARC lost over half of itself within 8 s, in
vm/guest/copy.sh runs.  Uncapped copying only.  MiB and seconds.
held then   what ZFS still held when the ARC reached its lowest
level 2     how long XNU stayed above its normal pressure level around then
Those within 20 s of the test deleting its own copies are marked and not counted.
given back  how long until what ZFS held had fallen by half of what the ARC lost"""
import csv, sys
M = 2**20
f = lambda x: float(x or 0)
for d in sys.argv[1:]:
    Y = []
    for r in list(csv.reader(open(d + '/sys.csv')))[1:]:
        try: Y.append([float(x or 0) for x in r])
        except ValueError: pass
    ph = {r[0]: (float(r[1]), float(r[2])) for r in list(csv.reader(open(d + '/phases.csv')))[1:]}
    # iostat has no clock: spread its lines, one a second, over the run
    io = [f(l.split('\t')[1]) for l in open(d + '/iostat.txt') if l.count('\t') >= 6]
    at = lambda k: Y[0][0] + (Y[-1][0] - Y[0][0]) * k / len(io)
    dels = [at(k) for k in range(len(io) - 5) if io[k] - io[k + 5] > 400 * M]
    t0, warm, n, i = ph['quiet1'][0], 60, 0, 0
    print(d.rstrip('/').split('/')[-1])
    while i < len(Y):
        r = Y[i]
        win = [(ph['full%d' % k][0] - warm + 5, ph['full%d' % k][1]) for k in (1, 2)]
        near = [x for x in Y[i + 1:] if x[0] < r[0] + 8]
        if r[1] > 400 * M and near and any(a <= r[0] < b for a, b in win):
            low = min(near, key=lambda x: x[1])
            if low[1] < r[1] / 2 and near[0][1] < r[1] * .97:
                lost = r[1] - low[1]
                back = next((x[0] - r[0] for x in Y[i + 1:] if x[2] < r[2] - lost / 2), None)
                lv = [x for x in Y if r[0] - 5 <= x[0] < r[0] + 25 and x[4] > 1]
                own = any(-20 < x - r[0] < 10 for x in dels)
                n += not own
                print('  at %4d: ARC %4d -> %4d in %d s, held then %4d, level 2 for %2d s, given back after %s%s' % (
                    r[0] - t0, r[1] / M, low[1] / M, low[0] - r[0], low[2] / M, len(lv), '%d s' % back if back else 'never', '  (deleting)' if own else ''))
                while i < len(Y) and Y[i][0] < low[0] + 5: i += 1
                continue
        i += 1
    sec = sum(b - a for a, b in ((ph['full1'][0] - warm, ph['full1'][1]), (ph['full2'][0] - warm, ph['full2'][1])))
    print('  %d in %d s of uncapped copying' % (n, sec))
