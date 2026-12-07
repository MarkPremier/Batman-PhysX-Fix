"""Capstone disassembler for 32-bit PE files: cdis.py <dll> <va|export> [maxinsns] [--follow]
Annotates import calls, strings and exports. Stops at the first ret unless --all."""
import sys, struct, pefile, capstone

def load(path):
    p = pefile.PE(path)
    base = p.OPTIONAL_HEADER.ImageBase
    mem = p.get_memory_mapped_image()
    iat = {}
    for d in getattr(p, 'DIRECTORY_ENTRY_IMPORT', []):
        for i in d.imports:
            iat[i.address] = (d.dll.decode() + '!' + (i.name.decode() if i.name else '#%d' % i.ordinal))
    exp = {}
    if hasattr(p, 'DIRECTORY_ENTRY_EXPORT'):
        for e in p.DIRECTORY_ENTRY_EXPORT.symbols:
            if e.name:
                exp[e.name.decode()] = base + e.address
    return p, base, mem, iat, exp

def cstr(mem, base, va):
    o = va - base
    if 0 <= o < len(mem):
        e = mem.find(b'\0', o)
        t = mem[o:e]
        if 3 < len(t) < 200 and all(32 <= c < 127 or c in (9, 10) for c in t):
            return t.decode()

def dis(path, start, n=400, stop_ret=True):
    p, base, mem, iat, exp = load(path)
    rexp = {v: k for k, v in exp.items()}
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md.detail = False
    code = mem[start - base:start - base + n * 16]
    out = []
    for i, ins in enumerate(md.disasm(code, start)):
        if i >= n:
            break
        note = ''
        for tok in ins.op_str.replace('[', ' ').replace(']', ' ').replace(',', ' ').split():
            if tok.startswith('0x'):
                v = int(tok, 16)
                if v in iat:
                    note = iat[v]
                elif v in rexp:
                    note = rexp[v]
                else:
                    s = cstr(mem, base, v)
                    if s:
                        note = '"%s"' % s[:100]
        out.append('%08X: %-8s %s%s' % (ins.address, ins.mnemonic, ins.op_str, ('    ; ' + note) if note else ''))
        if stop_ret and ins.mnemonic.startswith('ret'):
            break
    return out

if __name__ == '__main__':
    path = sys.argv[1]
    a = sys.argv[2]
    n = int(sys.argv[3]) if len(sys.argv) > 3 and sys.argv[3].isdigit() else 400
    _, base, _, _, exp = load(path)
    va = exp[a] if a in exp else int(a, 16)
    print('\n'.join(dis(path, va, n, '--all' not in sys.argv)))
