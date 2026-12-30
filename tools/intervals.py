#!/usr/bin/env python3
"""Compares runs of mac/pressure.sh with different REAP: tools/intervals.py DIR...
Seconds and MiB.  "back": from the ARC's collapse until held has fallen by 500.
"held-ARC": what is held beyond the ARC, on average during the pressure.
CPU is kernel_task's, over the whole run."""
import csv, os, re, sys
M = 2**20
def kv(p): return dict(l.rstrip('\n').split(': ', 1) for l in open(p) if ': ' in l)
def cpu(s):
    s = (s.strip() or '0').split(':'); return sum(float(x) * 60**i for i, x in enumerate(reversed(s)))
print(f"{'run':14}{'back':>7}{'least held':>11}{'held-ARC':>9}{'raised s':>9}{'swapped':>9}{'pause':>7}"
      f"{'ARC mean':>9}{'hit %':>7}{'reads k':>9}{'reaped GiB':>11}{'XNU allocs':>11}{'waits':>6}{'CPU s':>7}")
for d in sys.argv[1:]:
    d = d.rstrip('/')
    ph = {l.strip().split(',')[1]: float(l.split(',')[0]) for l in open(d + '/phases.csv')}
    t0 = ph['record']; T = lambda r: float(r['t_ms']) / 1000
    r = [x for x in csv.DictReader(open(d + '/record.csv')) if x.get('timeouts')]
    n = lambda x, c: float(x[c] or 0)
    a, b = kv(d + '/before.txt'), kv(d + '/after.txt')
    D = lambda k: int(b.get(k, 0)) - int(a.get(k, 0))
    q = [x for x in r if ph['take'] - t0 <= T(x) < ph['after'] - t0]
    c = next((T(x) for x in q if n(x, 'arc_size') < 300 * M), None)
    was = next((n(x, 'spl_held') for x in r if T(x) == c), 0)
    back = c and next((T(x) - c for x in r if T(x) >= c and n(x, 'spl_held') < was - 500 * M), None)
    least = min(n(x, 'spl_held') for x in r if T(x) > 15) / M
    hits, miss = (n(r[-1], k) - n(r[0], k) for k in ('arc_hits', 'arc_misses'))
    pause = max(float(x['seconds']) for x in csv.DictReader(open(d + '/beat.csv')) if x.get('seconds'))
    w = 'kstat.spl.misc.spl_misc.'
    raised = sum(n(x, 'level') > 1 for x in r) / len(r) * T(r[-1])
    print(f"{os.path.basename(d):14}{'-' if back is None else f'{back:.1f}':>7}{least:11.0f}"
          f"{sum(n(x,'spl_held')-n(x,'arc_size') for x in q)/len(q)/M:9.0f}{raised:9.1f}"
          f"{(n(r[-1],'swapouts')-n(r[0],'swapouts'))*4096/M:9.0f}{pause:7.2f}{sum(n(x,'arc_size') for x in r)/len(r)/M:9.0f}"
          f"{100*hits/(hits+miss):7.1f}{(hits+miss)/1000:9.0f}"
          f"{D(w+'kmem_depot_reap_bytes')/2**30:11.2f}{D('kstat.vmem.vmem.abd_cache.parent_alloc')+D(w+'spl_osif_malloc'):11}"
          f"{n(r[-1],'timeouts')-n(r[0],'timeouts'):6.0f}{cpu(b.get('kernel_task_cpu', ''))-cpu(a.get('kernel_task_cpu', '')):7.1f}")
