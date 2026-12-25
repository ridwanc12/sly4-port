import sys,glob
from PIL import Image,ImageDraw
d=sys.argv[1]; cols=int(sys.argv[2]) if len(sys.argv)>2 else 5; mx=int(sys.argv[3]) if len(sys.argv)>3 else 20
f=sorted(glob.glob(d+'/frames/*.png'))
if len(f)>mx: f=[f[round(i*(len(f)-1)/(mx-1))] for i in range(mx)]
def ok(p):
    try: Image.open(p).load(); return True
    except Exception: return False
f=[p for p in f if ok(p)]
w,h=384,216; im=Image.new('RGB',(cols*w,((len(f)+cols-1)//cols)*h))
for i,p in enumerate(f):
    t=Image.open(p).convert('RGB').resize((w,h)); ImageDraw.Draw(t).text((4,4),p.replace('\\','/').split('/')[-1],fill=(255,255,0)); im.paste(t,((i%cols)*w,(i//cols)*h))
im.save(d+'/sheet.png')
