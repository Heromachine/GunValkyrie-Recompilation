#!/usr/bin/env python3
"""List unlifted code addresses that lifted code stores as immediates.

Generalized from Breakdown-Launcher/tools/scan_imm_function_refs.py: reads the
XBE section table and scans every code section (.text plus the library sections)
instead of one hard-coded range. Candidates are functions reachable only as
data (callbacks, vtable slots, EH funclets); hits whose first byte is int3
point into padding. Candidates only: confirm exact bytes before seeding.

Usage: scan_imm_function_refs.py [project dir]   (needs capstone)
"""
import glob, re, sys
import capstone
sys.path.insert(0, __file__.rsplit('/', 1)[0])
from xbe_sections import load_sections, code_sections, va_to_raw

proj = sys.argv[1] if len(sys.argv) > 1 else '.'
d, secs = load_sections(f'{proj}/game_files/default.xbe')
code = code_sections(secs)
txt = '\n'.join(open(f).read() for f in sorted(glob.glob(f'{proj}/src/recomp/gen/recomp_0*.c')))
funcs = {int(x, 16) for x in re.findall(r'^void sub_([0-9A-F]{8})\(void\)', txt, re.M)}
labels = {int(x, 16) for x in re.findall(r'^loc_([0-9A-F]{8}): ;', txt, re.M)}

def in_code(va):
    return any(s['va'] <= va < s['va'] + min(s['vsize'], s['rsize']) for s in code)

def byte_at(va):
    o = va_to_raw(secs, va)
    return d[o] if o is not None else None

def after_boundary(va):
    """True when va follows int3/ret/nop padding or a `ret imm16` (C2 iw).

    Gun Valkyrie's 0x000598C0 follows `ret 4`, whose last byte is 00; the old
    one-byte check missed it and the callback stayed unlifted (Resume105)."""
    if byte_at(va - 1) in (0xCC, 0xC3, 0x90):
        return True
    return byte_at(va - 3) == 0xC2


md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
hits = {}
for fs in sorted(funcs):
    o = va_to_raw(secs, fs)
    if o is None or not in_code(fs):
        continue
    for ins in md.disasm(d[o:o + 0x4000], fs):
        if ins.mnemonic == 'int3':
            break
        if ins.mnemonic not in ('mov', 'push'):
            continue
        for m in re.finditer(r'0x([0-9a-f]+)\b', ins.op_str):
            t = int(m.group(1), 16)
            if not in_code(t) or t in funcs or t in labels:
                continue
            lb = ins.op_str.rfind('[', 0, m.start())
            if lb != -1 and ']' not in ins.op_str[lb:m.start()]:
                continue                                  # inside a memory operand
            if not after_boundary(t):
                continue
            hits.setdefault(t, set()).add(ins.address)
for t in sorted(hits):
    o = va_to_raw(secs, t)
    first = next(md.disasm(d[o:o + 16], t), None)
    kind = 'DATA(int3)' if first and first.mnemonic == 'int3' else 'code'
    print(f'0x{t:08X}  {kind:10} refs ' + ' '.join(f'0x{a:08X}' for a in sorted(hits[t])[:4]) +
          (f'  first: {first.mnemonic} {first.op_str}' if first else ''))
print('TOTAL', len(hits), 'code', sum(1 for t in hits if (lambda f: f and f.mnemonic != 'int3')(
    next(md.disasm(d[va_to_raw(secs, t):va_to_raw(secs, t) + 16], t), None))))
