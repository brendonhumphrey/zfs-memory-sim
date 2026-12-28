#!/usr/bin/env python3
"""tools/stalls.py DIR ...: what the system was doing in its stalls, for each
hang.sh run.  Times in seconds.  The heartbeat starts new programs all the time;
the tick is one small process that starts nothing.
What the heartbeat waited for comes from spindump.  "free page" is our reading
of kernel addresses in macOS 27.3.1 (26C91): it's where page faults and file
reads all sleep.  Other builds need new addresses."""
import collections, csv, datetime, re, statistics as st, sys
WAIT, FAULT, BLOCK = '0a07d940', '0a0e07e0', '09f95f4c'
f = lambda x: float(x or 0)

def col(p):
    try: return [f(r[0]) for r in list(csv.reader(open(p)))[1:] if r and r[0]]
    except OSError: return []

def gaps(t, t0, lim):
    g = [y - x for x, y in zip(t, t[1:]) if t0 <= x < t0 + 60]
    return max(g, default=0), sum(x for x in g if x > lim)

def leaves(th):
    """(count, stack) for the samples that end at each frame"""
    L = []
    for l in th.split('\n')[1:]:
        m = re.match(r'( *\*?)(\d+) ', l)
        if m: L.append((len(m.group(1)), int(m.group(2)), l))
    stack = []
    for i, (ind, n, l) in enumerate(L):
        stack = [x for x in stack if x[0] < ind] + [(ind, l)]
        kids, j = 0, i + 1
        if j < len(L) and L[j][0] > ind:
            c = L[j][0]
            while j < len(L) and L[j][0] > ind:
                if L[j][0] == c: kids += L[j][1]
                j += 1
        if n > kids: yield n - kids, l, ' '.join(x[1] for x in stack)

def spin(d):
    t = open(d + '/spindump.txt', errors='replace').read()
    P = []
    for p in re.split(r'\n(?=Process: )', t)[1:]:
        n = re.match(r'Process: +(.+?) \[(\d+)\]', p)
        q = re.search(r'Parent: +\S+ \[(\d+)\]', p)
        c = re.search(r'CPU Time: +<?([\d.]+)s', p)
        if n: P.append((n.group(1), n.group(2), q and q.group(1), f(c.group(1)) if c else 0, p))
    by = {p[1]: p for p in P}
    B = collections.Counter(by[p[2]][2] for p in P if p[0] == 'sysctl' and p[2] in by
        and by[p[2]][2] not in (None, '1')).most_common(1)
    tot = collections.Counter()
    if B:
        beat = {B[0][0]}
        for _ in range(3): beat |= {p[1] for p in P if p[2] in beat}
        for p in P:
            if p[1] not in beat or p[1] == B[0][0] or p[0] not in ('bash', 'perl', 'sysctl'): continue
            for th in re.split(r'\n(?=  Thread 0x)', p[4])[1:]:
                for n, l, s in leaves(th.split('Binary Images')[0]):
                    if 'blocked by wait4' in l: continue
                    tot['ZFS' if 'openzfsonosx' in s else 'page' if WAIT in s and BLOCK in l
                        else 'CPU' if 'runnable' in l else 'running' if '(running' in l else 'other'] += n
    w = sum(tot.values()) or 1
    k = next((p[4] for p in P if p[0] == 'kernel_task'), '')
    vm = sum(f(x) for x in re.findall(r'Thread name "VM_[^\n]*?cpu time ([\d.]+)s', k))
    cpu = next((p[3] for p in P if p[0] == 'kernel_task'), 0)
    return [100 * tot[x] / w for x in ('page', 'CPU', 'ZFS')], cpu, vm

print('%-24s | %-13s | %-13s | %-18s | %-11s | %5s | %s' % ('run', 'beat gaps', 'tick gaps',
    'beat waits for, %', 'kernel CPU', 'swap', 'rounds'))
print('%-24s | %6s %6s | %6s %6s | %5s %5s %6s | %5s %5s | %5s |' % ('', 'max', '>2 all', 'max',
    '>.5all', 'page', 'CPU', 'ZFS', 'all', 'VM_*', '+MB'))
for d in sys.argv[1:]:
    t0 = f(open(d + '/pressure-start').read())
    b, k = gaps(col(d + '/beat.csv'), t0, 2), gaps(col(d + '/tick.csv'), t0, .5)
    (pg, c, z), cpu, vm = spin(d)
    sw = 0
    try:
        u = [f(re.search(r'used = ([\d.]+)M', open(d + x).read()).group(1)) for x in ('/swap-before', '/swap-after')]
        sw = u[1] - u[0]
    except OSError: pass
    try: r = sum('round' in l for l in open(d + '/rounds.txt'))
    except OSError: r = 0
    print('%-24s | %6.1f %6.1f | %6.1f %6.1f | %5.0f %5.0f %6.0f | %5.0f %5.0f | %5.0f | %d' % (
        d.rstrip('/').split('/')[-1], *b, *k, pg, c, z, cpu, vm, sw, r))
