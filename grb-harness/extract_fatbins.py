import sys, struct, os, re
sys.path.insert(0, sys.argv[3])
from fatbin import entries
d = open(sys.argv[1],'rb').read()
out = sys.argv[2]
fats = sorted(set(m.start() for m in re.finditer(rb'\x50\xed\x55\xba', d)))
n=0; idx=[]
for o in fats:
    magic, ver, hsz, fsz = struct.unpack_from('<IHHQ', d, o)
    if ver!=1 or hsz!=0x10: continue
    blob = d[o:o+hsz+fsz]
    es=[e for e in entries(blob)]
    kinds=[(e['kind'],e['arch'],hex(e['flags'])) for e in es]
    ptx=[e for e in es if e['kind']==1]
    names=set()
    for e in ptx: names|=set(x.decode() for x in re.findall(rb'\.entry\s+(_Z[A-Za-z0-9_]+)', e['data']))
    fn=os.path.join(out,'fat%02d.bin'%n); open(fn,'wb').write(blob)
    for j,e in enumerate(ptx):
        open(os.path.join(out,'fat%02d_ptx%d_sm%d.ptx'%(n,j,e['arch'])),'wb').write(e['data'].rstrip(b'\0')+b'\0')
    idx.append('fat%02d off=%x size=%d entries=%s kernels=%d first=%s'%(n,o,len(blob),kinds,len(names),sorted(names)[:1]))
    n+=1
open(os.path.join(out,'index.txt'),'w').write('\n'.join(idx)+'\n')
print('\n'.join(idx))
