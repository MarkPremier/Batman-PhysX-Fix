import pefile,re,sys
class D:
    def __init__(s,dll,dis):
        p=pefile.PE(dll); s.base=p.OPTIONAL_HEADER.ImageBase; s.mem=p.get_memory_mapped_image()
        s.iat={i.address:i.name.decode() for d in p.DIRECTORY_ENTRY_IMPORT for i in d.imports if i.name}
        s.L=open(dis).read().splitlines(); s.idx={}
        for n,l in enumerate(s.L):
            m=re.match(r'\s+([0-9A-F]{8}):',l)
            if m: s.idx[int(m.group(1),16)]=n
    def u32(s,va): import struct; return struct.unpack_from('<I',s.mem,va-s.base)[0]
    def cstr(s,v):
        o=v-s.base
        if 0<=o<len(s.mem):
            e=s.mem.find(b'\0',o); t=s.mem[o:e]
            if 3<len(t)<160 and all(32<=c<127 or c in (9,10) for c in t): return t.decode()
    def fn(s,a,n=300,full=True):
        i=s.idx[a]; out=[]
        # follow incremental-link thunk
        l=s.L[i]; m=re.search(r': jmp\s+([0-9A-F]{8})$',l)
        if m: return s.fn(int(m.group(1),16),n,full)
        for l in s.L[i:i+n]:
            if 'int         3' in l: break
            extra=''
            m=re.search(r'dword ptr ds:\[([0-9A-F]{8})h\]',l)
            if m and int(m.group(1),16) in s.iat: extra=' ; '+s.iat[int(m.group(1),16)]
            m=re.search(r'([0-9A-F]{8})h',l)
            if m and not extra:
                t=s.cstr(int(m.group(1),16))
                if t: extra=' ; "'+t.strip()[:90]+'"'
            if full or 'call' in l or extra: out.append(l.strip()+extra)
            if re.search(r': ret',l) and full=='stop': break
        return out
