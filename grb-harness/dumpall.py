"""Linear capstone dump of a PE's .text with import/string notes: dumpall.py <dll> <out.txt>"""
import sys, pefile, capstone
sys.path.insert(0, __import__('os').path.dirname(__file__))
from cdis import load, cstr

path, outp = sys.argv[1], sys.argv[2]
p, base, mem, iat, exp = load(path)
rexp = {v: k for k, v in exp.items()}
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
md.skipdata = True
with open(outp, 'w') as f:
    for s in p.sections:
        if not (s.Characteristics & 0x20000000):
            continue
        start = base + s.VirtualAddress
        code = mem[s.VirtualAddress:s.VirtualAddress + s.Misc_VirtualSize]
        for ins in md.disasm(code, start):
            note = ''
            if ins.address in rexp:
                f.write('; ---- export %s\n' % rexp[ins.address])
            for tok in ins.op_str.replace('[', ' ').replace(']', ' ').replace(',', ' ').split():
                if tok.startswith('0x') and ':' not in tok:
                    v = int(tok, 16)
                    if v in iat:
                        note = iat[v]
                    else:
                        t = cstr(mem, base, v)
                        if t:
                            note = '"%s"' % t[:100].replace('\n', '\\n')
            f.write('%08X: %-8s %s%s\n' % (ins.address, ins.mnemonic, ins.op_str, ('    ; ' + note) if note else ''))
