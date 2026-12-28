#!/usr/bin/env python3
"""tools/copies.py DIR ...: one line for each phase of a vm/guest/copy.sh run.
stalls    frames of the stand-in app that took over 100 ms: how many a minute,
          the seconds a minute they add up to, and the longest, in ms
cpu/mem   how much of that was waiting for a CPU, and how much for memory
plain     the worst wait of a thread at an ordinary priority; file: the worst
          4K read from the startup disk; both in ms
XNU       blocks a second handed back to macOS and asked for, and MB/s back"""
import csv, sys
f = lambda x: float(x or 0)

def num(p):
    out = []
    for r in csv.reader(open(p, errors='replace')):
        try: out.append([f(x) for x in r])
        except ValueError: pass
    return [r for r in out if r]

print('%-10s %5s | %5s %6s %7s | %4s %4s | %6s %6s | %5s %5s %3s %6s | %7s %7s %6s | %5s' % ('phase', 's',
    'n/min', 's/min', 'max ms', 'cpu%', 'mem%', 'plain', 'file', 'arc', 'held', 'lvl', 'swap',
    'freed/s', 'asked/s', 'MB/s', 'write'))
for d in sys.argv[1:]:
    print(d.rstrip('/').split('/')[-1])
    F, S = [], []
    for l in open(d + '/frames.csv', errors='replace'):
        r = l.strip().split(',')
        try:
            if r[0] == 'F' and len(r) == 7: F.append([float(x) for x in r[1:]])
            if r[0] == 'S' and len(r) == 6: S.append([float(x) for x in r[1:]])
        except ValueError: pass
    Y = [r for r in num(d + '/sys.csv') if len(r) == 10]
    # iostat has no clock: one line a second, from about when sys.csv starts
    io = []
    for l in open(d + '/iostat.txt', errors='replace'):
        p = l.split('\t')
        if len(p) >= 7:
            try: io.append(float(p[6]))
            except ValueError: io.append(0)
    for r in list(csv.reader(open(d + '/phases.csv')))[1:]:
        name, a, b = r[0], f(r[1]), f(r[2]); m = (b - a) / 60
        fr = [x for x in F if a <= x[0] < b and x[1] > 100]
        se = [x for x in S if a <= x[0] < b]
        ys = [x for x in Y if a <= x[0] < b]
        tot = sum(x[1] for x in fr) or 1
        cpu, mem = sum(x[2] + x[3] for x in fr), sum(x[4] + x[5] for x in fr)
        mean = lambda i: sum(y[i] for y in ys) / len(ys) if ys else 0
        rate = lambda i: (ys[-1][i] - ys[0][i]) / (ys[-1][0] - ys[0][0]) if len(ys) > 1 else 0
        w = io[max(int(a - Y[0][0]), 0):int(b - Y[0][0])] if Y else []
        print('  %-8s %5.0f | %5.0f %6.1f %7.0f | %4.0f %4.0f | %6.0f %6.0f | %5.0f %5.0f %3.0f %6.0f | %7.0f %7.0f %6.0f | %5.0f' % (
            name, b - a, len(fr) / m, sum(x[1] for x in fr) / 1000 / m, max([x[1] for x in fr], default=0),
            100 * cpu / tot, 100 * mem / tot, max([x[4] for x in se], default=0), max([x[3] for x in se], default=0),
            mean(1) / 2**20, mean(2) / 2**20, max([y[4] for y in ys], default=0),
            (ys[-1][9] - ys[0][9]) if ys else 0, rate(5), rate(7), rate(6) / 2**20,
            sum(w) / max(len(w), 1) / 1e6))
