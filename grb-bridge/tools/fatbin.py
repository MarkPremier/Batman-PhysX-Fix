"""Parse new-style fatbins (0xBA55ED50) in a PE and list entries + kernel names."""
import re, struct, sys, collections, json


def entries(d):
    for m in re.finditer(rb'\x50\xed\x55\xba', d):
        o = m.start()
        magic, ver, hsz, fsz = struct.unpack_from('<IHHQ', d, o)
        if ver != 1 or hsz != 0x10:
            continue
        p = o + hsz
        end = p + fsz
        while p < end:
            kind, ev, ehsz, esz = struct.unpack_from('<HHIQ', d, p)
            if ehsz < 0x40 or ehsz > 0x200:
                break
            flags = struct.unpack_from('<I', d, p + 0x10)[0]
            arch = struct.unpack_from('<I', d, p + 0x1C)[0]
            name_off = struct.unpack_from('<I', d, p + 0x20)[0]
            unc = struct.unpack_from('<Q', d, p + 0x30)[0] if ehsz >= 0x38 else 0
            fname = b''
            if name_off:
                fname = d[p + name_off:d.find(b'\0', p + name_off)]
            data = d[p + ehsz:p + ehsz + esz]
            yield dict(fat=o, kind=kind, arch=arch, flags=flags, size=esz, unc=unc,
                       file=fname.decode('latin1'), data=data)
            p += ehsz + esz


if __name__ == '__main__':
    d = open(sys.argv[1], 'rb').read()
    es = list(entries(d))
    print(collections.Counter((e['kind'], e['arch'], hex(e['flags'])) for e in es))
    names = set()
    for e in es:
        if e['kind'] == 2:
            names |= set(x.decode() for x in re.findall(rb'\.nv\.info\.(_Z[A-Za-z0-9_]+)', e['data']))
        else:
            names |= set(x.decode() for x in re.findall(rb'\.entry\s+(_Z[A-Za-z0-9_]+)', e['data']))
    print('kernels', len(names))
    json.dump(sorted(names), open(sys.argv[2], 'w'), indent=0)
