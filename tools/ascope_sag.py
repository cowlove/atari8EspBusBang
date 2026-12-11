#!/usr/bin/env python3
"""A15 sag in tools/ascope_capture.py captures (2026-12-11): the last hold before
each capture's trigger (50 us windows whose minimum stays above 2.8 V for 1 ms+),
then the decay of the lower envelope (the held 6502's A15; ANTIC's DMA cycles keep
the upper percentiles high): time from 2.9 V to 2.0/1.0/0.3 V and the floor.
Usage: ascope_sag.py traces/ascope/as.*.csv"""
import sys, glob, os, math
W=50.0
def load(fn):
    t=[];v=[]
    for line in open(fn):
        if line[0] in '#t': continue
        p=line.split(',')
        t.append(float(p[0])); v.append(float(p[4]))
    return t,v
def analyze(fn):
    t,v=load(fn)
    b={}
    for ti,vi in zip(t,v): b.setdefault(math.floor(ti/W),[]).append(vi)
    ks=sorted(b); mins=[(k*W/1000, min(b[k]), sorted(b[k])[len(b[k])//2]) for k in ks if len(b[k])>=50]
    # the last hold before the trigger: the last run of windows (before t=0) whose min > 2.8, at least 1 ms long
    pre=[m for m in mins if m[0] < 0.0]
    best=None; i=0
    while i < len(pre):
        if pre[i][1] > 2.8:
            j=i
            while j < len(pre) and pre[j][1] > 2.8: j+=1
            if (j-i)*W >= 1000: best=(i,j)
            i=j
        else: i+=1
    if not best: return None
    i,j=best
    start=pre[i][0]; onset=pre[j][0] if j < len(pre) else None
    if onset is None: return dict(start=start,onset=None)
    res=dict(start=start, onset=onset, held_ms=onset-start)
    # decay from onset: time to reach each level (window min), and the floor
    for lv in (2.0,1.0,0.3):
        res[lv]=None
        for m in pre[j:]:
            if m[1] <= lv: res[lv]=(m[0]-onset)*1000; break
    tail=[m[1] for m in pre[j:]]
    res['floor']=min(tail) if tail else None
    # the lower envelope's settled level: median of window mins over the last 1 ms of the sag
    k=j
    while k < len(pre) and pre[k][1] < 2.8: k+=1
    seg=pre[j:k]
    res['sag_ms']=len(seg)*W/1000
    res['late_min_med']=sorted(m[1] for m in seg[-20:])[len(seg[-20:])//2] if seg else None
    res['late_med_med']=sorted(m[2] for m in seg[-20:])[len(seg[-20:])//2] if seg else None
    return res
for fn in sys.argv[1:]:
    r=analyze(fn)
    name=os.path.basename(fn)[3:18]
    if not r or r.get('onset') is None: print(name, 'no hold/sag found', r); continue
    f=lambda x: f'{x:6.0f}' if x is not None else '     -'
    print(f"{name} hold from {r['start']:6.1f} ms, held {r['held_ms']:5.1f} ms before the sag; to 2.0V {f(r[2.0])} us, 1.0V {f(r[1.0])} us, 0.3V {f(r[0.3])} us; floor {r['floor']:.2f} V; sag lasted {r['sag_ms']:.1f} ms, late window-min median {r['late_min_med']:.2f} V, late median {r['late_med_med']:.2f} V")
