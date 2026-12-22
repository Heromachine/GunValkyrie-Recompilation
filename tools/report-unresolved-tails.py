#!/usr/bin/env python3
"""Report generated direct tail calls to unresolved stubs; never promote code."""
import argparse
import json
import re
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--project', type=Path, default=Path(__file__).resolve().parents[1])
    args = parser.parse_args()
    root = args.project
    gen = root / 'src/recomp/gen'
    analysis = root / 'build/analysis'
    funcs = json.loads((analysis / 'disasm/functions.json').read_text())
    by_start = {int(f['start'], 16): f for f in funcs}
    sections = json.loads((analysis / 'xbe-analysis.json').read_text())['sections']
    stubs = {int(x, 16) for x in re.findall(
        r'void sub_([0-9A-Fa-f]{8})\(void\)\s*\{',
        (gen / 'recomp_stubs_unresolved.c').read_text())}
    targets = {}
    for source in sorted(gen.glob('recomp_*.c')):
        caller = None
        for line, text in enumerate(source.read_text().splitlines(), 1):
            match = re.match(r'void sub_([0-9A-Fa-f]{8})\(void\)', text)
            if match:
                caller = int(match[1], 16)
            match = re.search(r'/\* tail jmp 0x([0-9A-Fa-f]+) \*/', text)
            if not match or int(match[1], 16) not in stubs:
                continue
            target = int(match[1], 16)
            section = next((s for s in sections
                            if int(s['virtual_addr'], 16) <= target
                            < int(s['virtual_addr'], 16) + s['virtual_size']), None)
            item = targets.setdefault(target, {
                'target': f'0x{target:08X}',
                'section': section['name'] if section else None,
                'executable': bool(section and section['executable']),
                'callers': []})
            item['callers'].append({
                'start': f'0x{caller:08X}' if caller is not None else None,
                'discovery_method': by_start.get(caller, {}).get('detection_method'),
                'source': str(source.relative_to(root)), 'line': line})
    items = [targets[k] for k in sorted(targets)]
    report = {
        'purpose': 'Audit candidates only; executable mapping does not prove a function boundary.',
        'target_count': len(items),
        'executable_target_count': sum(x['executable'] for x in items),
        'targets': items}
    output = analysis / 'unresolved-tail-targets.json'
    output.write_text(json.dumps(report, indent=2) + '\n')
    print(f"Unresolved direct tails: {len(items)} targets, "
          f"{report['executable_target_count']} executable; audit report {output}")


if __name__ == '__main__':
    main()
