#!/usr/bin/env python3
"""Diagnostic only: count label hits inside chosen generated functions.

Inserts gv_lbl(<va>) after every loc_ label of each named sub_ in the
generated chunks. regenerate.sh discards the edit. Run with GV_LBL=1.
Usage: instrument-labels.py <gen dir> <va> [<va> ...]
"""
import glob, re, sys

gen, vas = sys.argv[1], {int(v, 16) for v in sys.argv[2:]}
for path in sorted(glob.glob(f'{gen}/recomp_0*.c')):
    out, inside, changed = [], False, False
    for line in open(path):
        m = re.match(r'void sub_([0-9A-F]{8})\(void\)$', line.rstrip())
        if m:
            inside = int(m.group(1), 16) in vas
            if inside:
                out.append('extern void gv_lbl(uint32_t);\n')
                changed = True
        out.append(line)
        if inside:
            m = re.match(r'loc_([0-9A-F]{8}): ;$', line.rstrip())
            if m:
                out.append(f'    gv_lbl(0x{m.group(1)}u);\n')
            if line.startswith('}'):
                inside = False
    if changed:
        open(path, 'w').write(''.join(out))
        print('instrumented', path)
