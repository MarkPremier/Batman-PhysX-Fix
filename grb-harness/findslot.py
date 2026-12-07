"""findslot.py <dll> <string> [<string>...]: for each string, find code that references its
address, take the nearest preceding address that some .rdata dword points at (a vtable slot or
function-pointer table entry), and list the vtables (runs of code pointers) holding it."""
import sys, struct, bisect, pefile

path = sys.argv[1]
p = pefile.PE(path)
base = p.OPTIONAL_HEADER.ImageBase
m = p.get_memory_mapped_image()
text = [s for s in p.sections if s.Characteristics & 0x20000000][0]
t0, t1 = text.VirtualAddress, text.VirtualAddress + text.Misc_VirtualSize
rdata = [s for s in p.sections if s.Name.startswith(b'.rdata')][0]
r0, r1 = rdata.VirtualAddress, rdata.VirtualAddress + rdata.Misc_VirtualSize

def is_code(va):
    return t0 <= va - base < t1

ptrs = {}  # code va -> [rdata offsets]
for j in range(r0, r1 - 3, 4):
    v = struct.unpack_from('<I', m, j)[0]
    if is_code(v):
        ptrs.setdefault(v, []).append(j)
targets = sorted(ptrs)

def vt_of(j):
    k = j
    while k - 4 >= r0 and is_code(struct.unpack_from('<I', m, k - 4)[0]):
        k -= 4
    return base + k, (j - k) // 4

for s in sys.argv[2:]:
    so = m.find(s.encode() + b'\0')
    if so < 0:
        print(s, 'string not found'); continue
    pat = struct.pack('<I', base + so)
    i = t0
    while True:
        i = m.find(pat, i, t1)
        if i < 0: break
        ref = base + i
        n = bisect.bisect_right(targets, ref) - 1
        f = targets[n]
        print('%-36s ref %08X  func %08X (+%X)  slots %s' % (
            s, ref, f, ref - f, [(hex(a), b) for a, b in (vt_of(j) for j in ptrs[f])]))
        i += 1
