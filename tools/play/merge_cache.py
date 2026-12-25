# merge_cache.py OUT IN... : joins recorded SPU block files
import struct,sys
seen={}
for f in sys.argv[2:]:
    d=open(f,'rb').read(); assert d[:8]==b'SLY4SPUC',f; i=8; n0=len(seen)
    while i<len(d):
        pc,n=struct.unpack_from('<II',d,i); seen[(pc,d[i+8:i+8+n])]=1; i+=8+n
    print(f,len(seen)-n0,'new')
open(sys.argv[1],'wb').write(b'SLY4SPUC'+b''.join(struct.pack('<II',p,len(c))+c for p,c in seen)); print(len(seen),'blocks')
