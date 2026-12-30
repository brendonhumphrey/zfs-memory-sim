#!/usr/bin/env python3
"""tools/intervals.py's figures for the simulator's -G files: FILE.csv...
Seconds and MiB.  "back": from the ARC's collapse until held has fallen by 500.
"<2500": until held is under 2,500.  "pause" is the longest gap in the
programs' work, from the output beside it (FILE.txt)."""
import csv, os, re, sys
print(f"{'run':16}{'ARC mean':>9}{'min':>6}{'back':>7}{'<2500':>7}{'least held':>11}{'raised s':>9}{'swapped':>9}{'pause':>7}")
for f in sys.argv[1:]:
    r = [{k: float(v) for k, v in x.items()} for x in csv.DictReader(open(f)) if x.get('no_grow')]
    c = next((x for x in r if x['arc'] < 300), None)
    def after(mib):
        t = c and next((x['t'] - c['t'] for x in r if x['t'] >= c['t'] and x['held'] < mib), None)
        return '-' if t is None else f'{t:.1f}'
    out = f[:-4] + '.txt'
    m = re.search(r'longest gap ([\d.]+)', open(out).read()) if os.path.exists(out) else None
    print(f"{os.path.basename(f)[:-4]:16}{sum(x['arc'] for x in r)/len(r):9.0f}{min(x['arc'] for x in r):6.0f}"
          f"{after(c['held'] - 500 if c else 0):>7}{after(2500):>7}{min(x['held'] for x in r):11.0f}"
          f"{sum(x['level'] > 0 for x in r)/4:9.1f}{r[-1]['swapped']-r[0]['swapped']:9.0f}{m[1] if m else '-':>7}")
