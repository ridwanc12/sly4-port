"""piccmp.py JOB [NEWTAG [OLDTAG [PNG]]]: pictures of two programs at the same places. For each place: blocks of 16 x 16 pixels of the
new pictures that lie outside the range of the old ones. Pictures are grouped by likeness (places), since times differ a little.
Pictures larger than 1280 x 720 are made smaller first. PNG: up to five places, each with the old picture, the new one and 4 x the difference."""
import sys,glob
import numpy as np
from PIL import Image
from concurrent.futures import ThreadPoolExecutor
j=sys.argv[1]; nt=sys.argv[2] if len(sys.argv)>2 else 'new'; ot=sys.argv[3] if len(sys.argv)>3 else 'old'
def load(f):
    i=Image.open(f).convert('RGB'); i=i if i.width<=1280 else i.resize((1280,720),Image.BOX)
    a=np.asarray(i,dtype=np.float32); h,w=a.shape[0]//16*16,a.shape[1]//16*16
    return a[:h,:w].reshape(h//16,16,w//16,16,3).mean((1,3))
def all_(t):
    fs=sorted(glob.glob('out/pic_%s_%s/*.png'%(t,j)))
    with ThreadPoolExecutor(4) as p: return fs,list(p.map(load,fs))
nf,n=all_(nt); of,o=all_(ot); O=np.stack(o); print(j,len(n),'new',len(o),'old')
bad=[]
for f,p in zip(nf,n):
    d=np.abs(O-p).max(-1); near=np.sort(d.mean((1,2)))[0]; k=np.argsort(d.mean((1,2)))[:12]
    lo=O[k].min(0)-6; hi=O[k].max(0)+6; out=((p<lo)|(p>hi)).any(-1)
    bad.append((float(out.mean()),float(near),f,of[k[0]]))
b=np.array([x[0] for x in bad]); print('blocks outside the range: median %.2f %%, 90%% %.2f %%, worst %.2f %%'%(100*np.median(b),100*np.quantile(b,.9),100*b.max()))
for x in sorted(bad,reverse=True)[:5]: print('  %.2f %%, nearest %.2f  %s  %s'%(100*x[0],x[1],x[2].split('/')[-1],x[3].split('/')[-1]))
still=sorted([x for x in bad if x[1]<5],reverse=True); print('still pictures',len(still),'median outside %.2f %%'%(100*np.median([x[0] for x in still]) if still else 0))
for x in still[:4]: print('  %.2f %%, nearest %.2f  %s  %s'%(100*x[0],x[1],x[2],x[3]))
if len(sys.argv)>4:
    # One row for each place: the pair that is most alike, without loading screens (dark) and without places that are already shown.
    def full(f):
        i=Image.open(f).convert('RGB'); return i if i.width<=1280 else i.resize((1280,720),Image.BOX)
    pairs=[]
    for f,p in zip(nf,n):
        if (p.max(-1)>12).mean()<.6: continue
        d=np.abs(O-p).mean((1,2,3)); k=int(d.argmin()); pairs.append((float(d[k]),f,of[k],p))
    rows=[]
    for x in sorted(pairs,key=lambda x:x[0]):
        if len(rows)<5 and all(np.abs(x[3]-r[3]).mean()>12 for r in rows): rows.append(x)
    W=640; S=Image.new('RGB',(3*W,360*max(1,len(rows))))
    for y,(v,a,b,_) in enumerate(rows):
        a,b=full(a),full(b); d=np.abs(np.asarray(a,int)-np.asarray(b,int)).max(-1)
        for x,t in enumerate((b,a,Image.fromarray(np.uint8(np.clip(d*4,0,255))).convert('RGB'))): S.paste(t.resize((W,360)),(x*W,360*y))
        print('  row %d: mean difference %.2f of 255  %s  %s'%(y+1,v,rows[y][1],rows[y][2]))
    S.save(sys.argv[4])
