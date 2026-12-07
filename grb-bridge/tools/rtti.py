"""List MSVC RTTI classes and their vtables (32-bit PE)."""
import pefile, struct, sys, re


class Img:
    def __init__(self, path):
        self.pe = pefile.PE(path)
        self.base = self.pe.OPTIONAL_HEADER.ImageBase
        self.mem = self.pe.get_memory_mapped_image()
        self.text = [s for s in self.pe.sections if s.Characteristics & 0x20000000]

    def u32(self, va):
        return struct.unpack_from('<I', self.mem, va - self.base)[0]

    def in_text(self, va):
        rva = va - self.base
        return any(s.VirtualAddress <= rva < s.VirtualAddress + s.Misc_VirtualSize for s in self.text)

    def valid(self, va):
        return 0 <= va - self.base < len(self.mem) - 4

    def classes(self):
        out = {}
        mem = self.mem
        # type descriptors: vtable ptr, spare, name ".?AV...@@"
        for m in re.finditer(rb'\.\?A[VU][^\x00]+?@@\x00', mem):
            td = self.base + m.start() - 8
            name = m.group()[:-1].decode()
            out[td] = name
        return out

    def vtables(self):
        tds = self.classes()
        res = []
        # COL: sig(0), offset, cdOffset, pTypeDescriptor, pClassHierarchy
        mem = self.mem
        for off in range(0, len(mem) - 20, 4):
            sig, o, cd, ptd, phd = struct.unpack_from('<5I', mem, off)
            if sig != 0 or ptd not in tds or not self.valid(phd):
                continue
            col = self.base + off
            # find vtable: a dword == col, followed by text pointers
            pat = struct.pack('<I', col)
            for m in re.finditer(re.escape(pat), mem):
                vt = self.base + m.start() + 4
                n = 0
                while self.valid(vt + 4 * n) and self.in_text(self.u32(vt + 4 * n)):
                    n += 1
                    if n > 400:
                        break
                if n:
                    res.append((tds[ptd], o, vt, n))
        return res


if __name__ == '__main__':
    img = Img(sys.argv[1])
    filt = sys.argv[2] if len(sys.argv) > 2 else ''
    for name, o, vt, n in sorted(img.vtables()):
        if filt in name:
            print(f'{name:60s} off={o:<4} vt={vt:#x} n={n}')
