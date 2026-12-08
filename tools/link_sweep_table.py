#!/usr/bin/env python3
"""The table of a tools/link_sweep.sh summary: tools/link_sweep_table.py [stash/link_sweep.summary]"""
import re,sys
txt=open(sys.argv[1] if len(sys.argv) > 1 else "stash/link_sweep.summary",errors='replace').read()
print("rate[/slave]    RX edge             bulk kB/s  Nop us min/mean  SEQ reads/s  KB/s   SIO rt mean  Sidecar locks (end)  main locks  result")
for blk in txt.split('\n== ')[0:]:
    m=re.match(r'(?:== )?([\d/]+) inv (\d(?:/\d)?)',blk)
    if not m: continue
    r,i=m.groups()
    bulk=re.findall(r'\(([\d.]+) kB/s\)',blk)
    nop=re.findall(r'round trip Nop: \d+, failed (\d+), us min (\d+) mean (\d+)',blk)
    seq=re.findall(r'SEQ: \d+ passes, \d+ reads, \d+ bytes in \d+ ms: (\d+) reads/s, (\d+) bytes/s',blk)
    rt=re.findall(r'Sidecar SIO \d+ round trips, mean (\d+) us',blk)
    locks=re.findall(r'locks=(\d+) fb',blk)
    ml=re.findall(r'main link: reads \d+, timeout (\d+) torn (\d+) crc (\d+).*locks (\d+)',blk)
    res='PASS' if 'FAKE_SIO PASS' in blk else ('FAIL' if 'FAIL' in blk else '?')
    done=re.findall(r'DONE [\d.]+\s+(-?\d+)',blk)
    print(f"{r:14} {({'1':'falling','0':'rising'}.get(i) or 'main %s, sc %s' % tuple({'1':'fall','0':'rise'}[x] for x in i.split('/'))):18}  {bulk[-1] if bulk else '-':>8}  {('%s/%s'%(nop[-1][1],nop[-1][2]) + (' F%s'%nop[-1][0] if nop and nop[-1][0]!='0' else '')) if nop else '-':>14}  {seq[-1][0] if seq else '-':>10}  {int(seq[-1][1])//1024 if seq else '-':>5}  {rt[-1] if rt else '-':>10}  {locks[-1] if locks else '-':>18}  {('%s (to %s crc %s)'%(ml[-1][3],ml[-1][0],ml[-1][2])) if ml else '-':>10}  {res} DONE {done[-1] if done else '?'}")
