# jobsheet.py OUTDIR [COLS]: per warp of a tour, the last pictures before the next warp, labelled; prints the goal states
import re,sys,os,glob
from PIL import Image,ImageDraw
d=sys.argv[1]; per=int(sys.argv[2]) if len(sys.argv)>2 else 3
log=open(d+'/log.txt',encoding='utf8',errors='replace').read()
ev=[(float(a),b.strip()) for a,b in re.findall(r'dev: ([\d.]+) s (start job .*|teleport .*)',log)]
fr=sorted((os.path.getmtime(p),p) for p in glob.glob(d+'/frames/*.png'))
t0=None
m=re.search(r'dev: ([\d.]+) s',log)
# clock of the run: the program writes START when it can; else the log file's creation time
t0=os.path.getctime(d+'/log.txt')
W,H=400,225; rows=[]
for i,(t,name) in enumerate(ev):
    e=ev[i+1][0] if i+1<len(ev) else 1e9
    f=[p for mt,p in fr if t+1<mt-t0<e+0.5]
    rows.append((t,name,f))
def load(p):
    try: im=Image.open(p); im.load(); return im.convert('RGB').resize((W,H))
    except Exception: return None
def dark(im):
    h=im.resize((40,22)).convert('L').histogram(); return sum(h[:12])>0.86*880
cells=[]
for t,name,f in rows:
    good=[]
    for p in reversed(f):
        im=load(p)
        if im and not dark(im): good.append((im,p))
        if len(good)==per: break
    cells.append((name,good[::-1]))
rowsper=1 if per>3 else 2
import math
n=len(cells); R=math.ceil(n/rowsper)
out=Image.new('RGB',(W*per*rowsper,H*R))
for i,(name,g) in enumerate(cells):
    for k,(im,p) in enumerate(g):
        ImageDraw.Draw(im).text((4,4),(name if k==0 else '')+' '+os.path.basename(p)[6:12],fill=(255,255,0))
        out.paste(im,((i%rowsper*per+k)*W,i//rowsper*H))
out.save(d+'/jobs.png'); print(out.size,[ (n,len(g)) for n,g in cells][-3:])
