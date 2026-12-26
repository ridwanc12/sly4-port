# merge_cache.py OUT IN... : joins recorded SPU block files, each code once
import struct,sys
seen={}
for f in sys.argv[2:]:
    d=open(f,'rb').read(); assert d[:8]==b'SLY4SPUC',f; i=8; n0=len(seen)
    while i<len(d):
        pc,n=struct.unpack_from('<II',d,i); seen.setdefault(d[i+8:i+8+n],pc); i+=8+n
    print(f,len(seen)-n0,'new')
open(sys.argv[1],'wb').write(b'SLY4SPUC'+b''.join(struct.pack('<II',p,len(c))+c for c,p in seen.items())); print(len(seen),'blocks')
