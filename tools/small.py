#!/usr/bin/env python3
"""tools/small.py results/mac/small: the small-file runs side by side.  MiB; "squeeze" is while memory is taken, or the same time in a calm run."""
import csv,sys,glob,re
M=2**20; S=sys.argv[1]
kv=lambda p:dict(l.rstrip('\n').split(': ',1) for l in open(p) if ': ' in l)
def cpu(a):
    v=a['kernel_task_cpu'].strip().split(':'); return sum(float(x)*60**i for i,x in enumerate(reversed(v)))
for kind in('14g','calm'):
    print(kind)
    for s in('stock','5off','5on'):
        for n in(1,2,3):
            d=f'{S}/{kind}-{s}-{n}'; ph={l.strip().split(',')[1]:float(l.split(',')[0]) for l in open(d+'/phases.csv')}
            f=[x for x in csv.DictReader(open(d+'/files.csv')) if x.get('longest_ms')]; r=[x for x in csv.DictReader(open(d+'/record.csv')) if x.get('timeouts')]
            N=lambda x:sum(int(x[k]) for k in('read','stat','rewrite','remake','list'))
            def rate(a,b):
                w=[x for x in f if a<=float(x['time'])<=b]; return (N(w[-1])-N(w[0]))/(float(w[-1]['time'])-float(w[0]['time']))
            T=[(float(x['t_ms'])/1000,)+tuple(int(x[k])/M for k in('spl_held','spl_private','arc_size')) for x in r]; tk=ph['take']-ph['record']; en=ph['after']-ph['record']
            hit=lambda a,b:(lambda w:100*(int(w[-1]['arc_hits'])-int(w[0]['arc_hits']))/max(1,sum(int(w[-1][k])-int(w[0][k]) for k in('arc_hits','arc_misses'))))([x for x in r if a<=float(x['t_ms'])/1000<=b])
            avg=lambda i,a,b:(lambda w:sum(w)/len(w))([x[i] for x in T if a<=x[0]<=b])
            sw=[x for x in r if tk<=float(x['t_ms'])/1000<=en]
            beat=max((float(x['late_ms']) for x in r if x['late_ms']),default=0)
            a,b=kv(d+'/before.txt'),kv(d+'/after.txt'); P='kstat.unix.kmem_cache.'
            R=ph['record']; tot=N(f[-1])
            print('%5s %d  ops/s first %6.0f squeeze %6.0f after %6.0f | hit %4.1f %4.1f %4.1f | held start %4.0f avg squeeze %4.0f least %4.0f private least %4.0f after-avg ARC %4.0f held %4.0f | swap %5.0f waits %3d | kcpu/M ops %5.1f s'%(s,n,rate(R+1,ph['take']),rate(ph['take'],ph['after']),rate(ph['after'],ph['end']),hit(1,tk),hit(tk,en),hit(en,en+34),avg(1,0,tk),avg(1,tk,en),min(x[1] for x in T if tk<x[0]),min(x[2] for x in T if x[0]>tk),avg(3,en,en+34),avg(1,en,en+34),(int(r[-1]['swapouts'])-int(r[0]['swapouts']))*4096/M,int(r[-1]['timeouts'])-int(r[0]['timeouts']),(cpu(b)-cpu(a))/tot*1e6))
