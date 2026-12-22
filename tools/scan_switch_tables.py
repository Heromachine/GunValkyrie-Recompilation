#!/usr/bin/env python3
"""List lifted switch jump tables whose case targets have no lifted code.

Generalized from Breakdown-Launcher/tools/scan_switch_tables.py (reads XBE
sections instead of a hard-coded .text). Candidates only.

Usage: scan_switch_tables.py [project dir]
"""
import glob, re, struct, sys
sys.path.insert(0, __file__.rsplit('/', 1)[0])
from xbe_sections import load_sections, va_to_raw

proj = sys.argv[1] if len(sys.argv) > 1 else '.'
d, secs = load_sections(f'{proj}/game_files/default.xbe')

def rd(va):
    o = va_to_raw(secs, va)
    return struct.unpack_from('<I', d, o)[0] if o is not None and o + 4 <= len(d) else None

txt = '\n'.join(open(f).read() for f in sorted(glob.glob(f'{proj}/src/recomp/gen/recomp_0*.c')))
funcs = {int(x, 16) for x in re.findall(r'^void sub_([0-9A-F]{8})\(void\)', txt, re.M)}
labels = {int(x, 16) for x in re.findall(r'^loc_([0-9A-F]{8}): ;', txt, re.M)}
pat = re.compile(r'^void sub_([0-9A-F]{8})\(void\)|'
                 r'_jt = MEM32\(\w+ \* 4 \+ 0x([0-9A-F]+)\); /\* switch: (\d+) entries', re.M)
seen, out, fn = set(), [], 0
for m in pat.finditer(txt):
    if m.group(1):
        fn = int(m.group(1), 16)
        continue
    base = int(m.group(2), 16)
    if (fn, base) in seen:
        continue
    seen.add((fn, base))
    ents, va = [], base
    while len(ents) < 1024:
        t = rd(va)
        if t is None or not (fn <= t < base):
            break
        ents.append(t)
        va += 4
    miss = sorted({t for t in ents if t not in funcs and t not in labels})
    if miss:
        out.append(f'sub_{fn:08X} table 0x{base:08X}: {len(ents)} entries, lifter said '
                   f'{m.group(3)}; MISSING ' + ' '.join(f'0x{x:08X}' for x in miss))
print(f'switch tables: {len(seen)}  with missing targets: {len(out)}')
print('\n'.join(out))
