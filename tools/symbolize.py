#!/usr/bin/env python3
"""tools/symbolize.py KEXT_EXECUTABLE spindump.txt: names the ZFS functions in
a spindump report.  Kernel frames stay as addresses."""
import bisect, re, struct, sys
d = open(sys.argv[1], 'rb').read()
n = struct.unpack_from('<I', d, 16)[0]; o = 32; text = None
for _ in range(n):
    c, l = struct.unpack_from('<2I', d, o)
    if c == 0x19 and d[o + 8:o + 24].rstrip(b'\0') == b'__TEXT_EXEC': text = struct.unpack_from('<Q', d, o + 24)[0]
    elif c == 2: so, ns, sto, _s = struct.unpack_from('<4I', d, o + 8)
    o += l
S = []
for i in range(ns):
    st, t, sec, _d, v = struct.unpack_from('<IBBHQ', d, so + 16 * i)
    if not t & 0xe0 and t & 0xe == 0xe and sec == 3: S.append((v, d[sto + st:d.index(b'\0', sto + st)].decode().lstrip('_')))
S.sort(); K = [s[0] for s in S]
t = open(sys.argv[2], errors='replace').read()
m = re.search(r'\*?0x(fffffe[0-9a-f]+) - +0x(fffffe[0-9a-f]+) +org\.openzfsonosx\.zfs.*__TEXT_EXEC', t)
lo, hi = int(m.group(1), 16), int(m.group(2), 16)
def r(x):
    a = int(x.group(1), 16)
    if lo <= a <= hi:
        v = a - lo + text; j = bisect.bisect_right(K, v) - 1
        return 'ZFS %s+%#x' % (S[j][1], v - S[j][0])
    return 'kernel %s' % x.group(1)[-8:]
sys.stdout.write(re.sub(r'\?\?\? \([^\[\n]*\) \[0x(fffffe[0-9a-f]+)\]', r, t))
