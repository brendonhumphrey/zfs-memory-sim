#!/usr/bin/env python3
"""How soon and how fully memory goes back, for runs of mac/pressure.sh under
pressure: tools/stuck.py DIR...  Seconds and MiB, from when the ARC falls under
1,000.  "back": until held is 500 under what it was in the 3 s before.
"average": held over the next 25 s.  "ARC back": from the end of the pressure
until the ARC is over 2,400."""
import csv, os, sys
M = 2**20
print(f"{'run':18}{'back':>6}{'average':>9}{'least held':>12}{'least private':>15}{'ARC back':>10}{'swapped':>9}")
for d in sys.argv[1:]:
    d = d.rstrip('/')
    ph = {l.strip().split(',')[1]: float(l.split(',')[0]) for l in open(d + '/phases.csv')}
    r = [(float(x['t_ms']) / 1000, *(int(x[k]) / M for k in ('spl_held', 'spl_private', 'arc_size')), int(x['swapouts'])) for x in csv.DictReader(open(d + '/record.csv')) if x.get('timeouts')]
    end = ph['after'] - ph['record']
    t = next(x[0] for x in r if x[0] > ph['take'] - ph['record'] and x[3] < 1000)
    top = max(x[1] for x in r if t - 3 < x[0] <= t)
    s = [x for x in r if x[0] >= t]; w = [x[1] for x in s if x[0] < t + 25]
    f = lambda v: '-' if v is None else f'{v:.1f}'
    print(f"{os.path.basename(d):18}{f(next((x[0] - t for x in s if x[1] < top - 500), None)):>6}{sum(w)/len(w):9.0f}{min(x[1] for x in s):12.0f}{min(x[2] for x in s):15.0f}"
          f"{f(next((x[0] - end for x in s if x[0] > end and x[3] > 2400), None)):>10}{(r[-1][4]-r[0][4])*4096/M:9.0f}")
