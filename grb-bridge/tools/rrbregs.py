"""Extract CUDA registrations (functions, vars, textures) from RRB.dll host code."""
import pefile, re, json, sys

RRB = r'P:/SteamLibrary/steamapps/common/Batman Arkham Asylum GOTY/Binaries/RRB.dll'
p = pefile.PE(RRB)
base = p.OPTIONAL_HEADER.ImageBase
mem = p.get_memory_mapped_image()


def cstr(va):
    o = va - base
    if not (0 <= o < len(mem)):
        return None
    e = mem.find(b'\0', o)
    return mem[o:e].decode('latin1')


iat = {}
for d in p.DIRECTORY_ENTRY_IMPORT:
    for i in d.imports:
        if i.name:
            iat[i.address] = i.name.decode()
lines = open('rrb_dis.txt').read().splitlines()
ins = []
for l in lines:
    m = re.match(r'\s+([0-9A-F]{8}): (\S+)\s*(.*)$', l)
    if m:
        ins.append((int(m.group(1), 16), m.group(2), m.group(3).strip()))
thunk = {}
for a, op, arg in ins:
    m = re.match(r'dword ptr ds:\[([0-9A-F]{8})h\]', arg)
    if op == 'jmp' and m and int(m.group(1), 16) in iat:
        thunk[a] = iat[int(m.group(1), 16)]


def target(op, arg):
    if op != 'call':
        return None
    m = re.match(r'dword ptr ds:\[([0-9A-F]{8})h\]', arg)
    if m:
        return iat.get(int(m.group(1), 16))
    m = re.match(r'([0-9A-F]{8})$', arg)
    if m:
        return thunk.get(int(m.group(1), 16))


NARGS = {'__cudaRegisterFunction': 10, '__cudaRegisterVar': 8, '__cudaRegisterTexture': 7,
         '__cudaRegisterFatBinary': 1, '__cudaRegisterShared': 2}


def val(arg, regs):
    m = re.match(r'([0-9A-F]+)h$', arg)
    if m:
        return int(m.group(1), 16)
    if re.match(r'^[0-9]+$', arg):
        return int(arg)
    return regs.get(arg, arg)


out = {'func': [], 'var': [], 'tex': [], 'fat': []}
for idx, (a, op, arg) in enumerate(ins):
    t = target(op, arg)
    if t not in NARGS:
        continue
    n = NARGS[t]
    pushes = []
    regs = {}
    j = idx - 1
    # collect register constants too (mov reg, imm) seen before pushes
    while j >= 0 and len(pushes) < n and idx - j < 60:
        _, op2, arg2 = ins[j]
        if op2 == 'push':
            pushes.append(arg2)
        j -= 1
    # resolve regs: scan forward from j to idx for mov reg,imm
    for k in range(j, idx):
        _, op2, arg2 = ins[k]
        m = re.match(r'(e[a-z]{2}),([0-9A-F]+)h$', arg2)
        if op2 == 'mov' and m:
            regs[m.group(1)] = int(m.group(2), 16)
        m = re.match(r'(e[a-z]{2}),(e[a-z]{2})$', arg2)
        if op2 == 'xor' and m and m.group(1) == m.group(2):
            regs[m.group(1)] = 0
    args = [val(x, regs) for x in pushes]  # pushes[0] = first arg (last pushed)
    rec = {'at': hex(a), 'args': [hex(x) if isinstance(x, int) else x for x in args]}
    if t == '__cudaRegisterFunction':
        rec['name'] = cstr(args[3]) if isinstance(args[3], int) else None
        rec['host'] = args[1]
        out['func'].append(rec)
    elif t == '__cudaRegisterVar':
        rec['name'] = cstr(args[3]) if isinstance(args[3], int) else None
        rec['size'] = args[5]; rec['const'] = args[6]; rec['global'] = args[7]
        out['var'].append(rec)
    elif t == '__cudaRegisterTexture':
        rec['name'] = cstr(args[3]) if isinstance(args[3], int) else None
        rec['dim'] = args[4]; rec['norm'] = args[5]
        out['tex'].append(rec)
    elif t == '__cudaRegisterFatBinary':
        rec['fat'] = args[0]
        out['fat'].append(rec)
json.dump(out, open('rrb_regs.json', 'w'), indent=1, default=str)
for k in out:
    print(k, len(out[k]))
for r in out['var']:
    print('VAR', r['name'], r['size'], r['const'], r['global'])
print('funcs sample', [r['name'] for r in out['func'][:8]])
print('unnamed funcs', sum(1 for r in out['func'] if not r['name']))
print('tex sample', [(r['name'], r['dim'], r['norm']) for r in out['tex'][:8]])
