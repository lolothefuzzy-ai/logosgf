import numpy as np, sys
TX={'csgo':120,'ducks':80,'sc':80,'mc3':120,'hui':120}
def H(counts):  # counts: (K, 16) -> total bits of static coding per row, plus model cost
    n=counts.sum(1,keepdims=True); p=np.where(counts>0,counts/np.maximum(n,1),1)
    return -(counts*np.log2(p)).sum(), 97*(n[:,0]>0).sum()
for clip in sys.argv[1:]:
    raw=np.fromfile(clip+'.bin',dtype=np.uint8); rs=4+3*256*4; nt=len(raw)//rs; raw=raw[:nt*rs].reshape(nt,rs)
    hd=raw[:,:4].copy().view(np.uint16); fr=hd[:,0].astype(int); tid=hd[:,1].astype(int)
    rec=raw[:,4:].reshape(nt,3,256,4); sym=rec[...,0].astype(int); ctx=rec[...,1].astype(int); nraw=rec[...,2].astype(int); lsb=rec[...,3].astype(int)
    coded=ctx!=255
    # tile heat per (frame,tile): mean sym over 3x256
    heat=np.where(coded,sym,0).mean(axis=(1,2))
    prev={}; tb=np.zeros(nt,int)
    q=np.quantile(heat,[0.25,0.5,0.75])
    hb=np.searchsorted(q,heat)+1  # 1..4, 0 = tile not coded last frame
    key={(f,t):i for i,(f,t) in enumerate(zip(fr,tid))}
    for i,(f,t) in enumerate(zip(fr,tid)):
        j=key.get((f-1,t)); tb[i]=hb[j] if j is not None else 0
    # border neighbour bucket: left/above tile (same frame) mean sym along adjacent edge
    tx=TX[clip]; nbb=np.zeros((nt,3,256),int)
    rows=np.arange(256)//16; cols=np.arange(256)%16
    for i,(f,t) in enumerate(zip(fr,tid)):
        jl=key.get((f,t-1)) if t%tx else None; ju=key.get((f,t-tx))
        for ch in range(3):
            if jl is not None:
                e=np.where(coded[jl,ch,cols==15],sym[jl,ch,cols==15],0); nbb[i,ch,cols==0]=1+np.minimum(e,5)//2  # per row
            if ju is not None:
                e=np.where(coded[ju,ch,rows==15],sym[ju,ch,rows==15],0); nbb[i,ch,rows==0]=np.maximum(nbb[i,ch,rows==0],1+np.minimum(e,5)//2)
    frames=np.unique(fr)[1:]  # skip keyframe
    tot={'base':0,'T':0,'B':0,'TB':0}; lsbbits=0; lsbH=0; lsbH2=0; nsym=0
    for f in frames:
        m=(fr==f); c=coded[m]; s=sym[m][c]; cx=ctx[m][c]; nsym+=c.sum()
        tbx=np.broadcast_to(tb[m][:,None,None],c.shape)[c]; nb=nbb[m][c]
        for name,k in (('base',cx),('T',cx*5+tbx),('B',cx*4+np.minimum(nb,3)),('TB',(cx*5+tbx)*4+np.minimum(nb,3))):
            cnt=np.zeros((k.max()+1,16)); np.add.at(cnt,(k,s),1); h,mc=H(cnt); tot[name]+=h+mc
        nr=nraw[m][c]; lb=lsb[m][c]; sel=nr>0
        lsbbits+=nr.sum()
        top=(lb[sel]>>(nr[sel]-1))&1
        for kk,acc in ((s[sel],'s'),(cx[sel]*16+s[sel],'cs')):
            cnt=np.zeros((kk.max()+1,2)); np.add.at(cnt,(kk,top),1); h,_=H(np.pad(cnt,((0,0),(0,14))))
            if acc=='s': lsbH+=h
            else: lsbH2+=h
    nf=len(frames); base=tot['base']; total=base+lsbbits
    print(f"{clip}: MSB {base/8e6/nf:.2f} MB/f  LSB raw {lsbbits/8e6/nf:.2f} MB/f  (LSB share {lsbbits/total:.0%})")
    for k in ('T','B','TB'): print(f"   ctx {k:3s}: MSB {100*(tot[k]/base-1):+.2f}%  -> payload {100*(tot[k]-base)/total:+.2f}%")
    sv=sum(1 for _ in [0])
    ntop=(nraw[np.isin(fr,frames)]>0).sum()
    print(f"   top LSB bit adaptive: by sym {100*(lsbH-ntop)/total:+.2f}%   by ctx+sym {100*(lsbH2-ntop)/total:+.2f}% of payload (raw top bits {ntop/total:.1%} of payload bits)")
