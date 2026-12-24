#!/usr/bin/env python3
"""perm-tables.js 生成: numpy default_rng(7).permutation(N)%32 を事前計算。
JSでnumpyのSeedSequence+PCG64を再現する代わりに、よくある解像度の
スロット数Nについてテーブル化し、Python版とID割当を互換にする。"""
import numpy as np, json, os
RES=[(720,1280),(1080,1920),(540,960),(480,854),(360,640),(1280,720),(1920,1080),
(854,480),(640,360),(1080,1080),(720,720),(1080,1350),(720,900),(576,1024),
(1440,2560),(2560,1440),(3840,2160),(2160,3840),(720,1600),(1080,2400),
(1440,1080),(1080,1440),(480,720),(720,480)]
tables={}
for W,H in RES:
    S=20 if min(W,H)>=360 else 10
    rows,cols=H//S,W//S
    pairs=rows*len(range(0,cols-1,2))+cols*len(range(0,rows-1,2))
    if pairs in tables: continue
    perm=np.random.default_rng(7).permutation(pairs)
    tables[pairs]=''.join('0123456789abcdefghijklmnopqrstuv'[int(p%32)] for p in perm)
out=os.path.join(os.path.dirname(__file__),'..','perm-tables.js')
with open(out,'w') as f:
    f.write('// Python版 numpy default_rng(7).permutation(N) % 32 の事前計算テーブル（N=スロット数）\n')
    f.write('const PERM_TABLES='+json.dumps(tables)+';\n')
    f.write('if (typeof module!=="undefined") module.exports=PERM_TABLES;\n')
print('wrote',out,sorted(tables))
