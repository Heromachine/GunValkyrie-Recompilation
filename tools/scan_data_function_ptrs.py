#!/usr/bin/env python3
"""List unlifted code addresses stored in data sections (vtables, callback tables).

Companion to scan_imm_function_refs.py, which only sees immediates inside lifted
code. A virtual method reachable only through a vtable in .rdata/.data (Gun
Valkyrie's 0x00108C50, slot at 0x001C56A8) is invisible there and fails at run
time as an unresolved ICALL, unbalancing the guest stack.

A dword qualifies when it is 4-byte aligned in a non-code section, points into a
code section, is not a lifted function or label, starts after a function
boundary byte (int3/ret/nop), and has a neighbouring dword (+-4) that is also a
code pointer, as vtable entries do. Candidates only: confirm exact bytes in
Ghidra before seeding.

Usage: scan_data_function_ptrs.py [project dir]   (needs capstone)
"""
import glob, re, struct, sys
import capstone
sys.path.insert(0, __file__.rsplit('/', 1)[0])
from xbe_sections import load_sections, code_sections, va_to_raw

proj = sys.argv[1] if len(sys.argv) > 1 else '.'
d, secs = load_sections(f'{proj}/game_files/default.xbe')
code = code_sections(secs)
data = [s for s in secs if s not in code]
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
for s in data:
    n = min(s['vsize'], s['rsize']) // 4
    words = struct.unpack_from(f'<{n}I', d, s['raw']) if n else ()
    for i, t in enumerate(words):
        if not in_code(t) or t in funcs or t in labels:
            continue
        if not after_boundary(t):
            continue
        near = [words[j] for j in (i - 1, i + 1) if 0 <= j < n]
        if not any(in_code(w) for w in near):
            continue
        hits.setdefault(t, []).append(s['va'] + i * 4)

for t in sorted(hits):
    o = va_to_raw(secs, t)
    first = next(md.disasm(d[o:o + 16], t), None)
    kind = 'DATA(int3)' if first and first.mnemonic == 'int3' else 'code'
    print(f'0x{t:08X}  {kind:10} slots ' + ' '.join(f'0x{a:08X}' for a in hits[t][:4]) +
          (f'  first: {first.mnemonic} {first.op_str}' if first else ''))
print('TOTAL', len(hits))
