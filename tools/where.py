#!/usr/bin/env python3
"""Where the SPL's memory is, from sysctl kstat dumps: tools/where.py FILE..."""
import re, sys
M = 2**20
print(f"{'MiB':42}{'held':>6}{'ARC':>6}{'caches':>8}{'in use':>8}{'magazines':>11}{'slab free':>11}{'buckets free':>14}{'ABD spans free':>16}")
for p in sys.argv[1:]:
    a = dict(l.strip().split(': ', 1) for l in open(p) if ': ' in l)
    g = lambda k: int(a.get(k, 0))
    C = {}
    for k, v in a.items():
        m = re.match(r'kstat\.unix\.kmem_cache\.(.+)\.(buf_size|buf_total|buf_inuse|buf_constructed|buf_avail)$', k)
        if m: C.setdefault(m[1], {})[m[2]] = int(v)
    # The _va_ caches are arenas' address space, which other caches are cut from.
    C = {n: c for n, c in C.items() if len(c) == 5 and '_va_' not in n}
    s = lambda f, only=None: sum(f(c) * c['buf_size'] for n, c in C.items() if only in (None, n)) // M
    b = {m[1] for k in a for m in [re.match(r'kstat\.vmem\.vmem\.(bucket_\d+)\.', k)] if m}
    free = sum(g(f'kstat.vmem.vmem.{n}.mem_total') - g(f'kstat.vmem.vmem.{n}.mem_inuse') for n in b) // M
    abd = (g('kstat.vmem.vmem.abd_cache.mem_total') - g('kstat.vmem.vmem.abd_cache.mem_inuse')) // M
    for only in (None, 'abd_chunk'):
        print(f"{p[-41:] if only is None else '  of which abd_chunk':42}"
              + (f"{g('kstat.spl.misc.spl_misc.os_mem_alloc')//M:6}{g('kstat.zfs.misc.arcstats.size')//M:6}" if only is None else ' ' * 12)
              + f"{s(lambda c: c['buf_total'], only):8}{s(lambda c: c['buf_inuse'], only):8}{s(lambda c: c['buf_constructed'], only):11}"
              + f"{s(lambda c: c['buf_avail'] - c['buf_constructed'], only):11}" + (f"{free:14}{abd:16}" if only is None else ''))
