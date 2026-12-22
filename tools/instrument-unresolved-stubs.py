#!/usr/bin/env python3
"""Keep reached unresolved direct/tail entries visible without changing their ABI."""
import argparse
import re
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    args = parser.parse_args()
    if not args.source.exists():
        return
    text = args.source.read_text()
    if "recomp_unresolved_stub" in text:
        return
    declaration = "extern void recomp_unresolved_stub(uint32_t va);"
    text = text.replace('#include "recomp_funcs.h"',
                        '#include "recomp_funcs.h"\n' + declaration, 1)
    pattern = r"(void sub_([0-9A-F]{8})\(void\) \{ )(g_esp \+= 4;)"
    text, count = re.subn(pattern,
                         lambda m: m[1] + f"recomp_unresolved_stub(0x{m[2]}u); " + m[3], text)
    if not count:
        raise SystemExit("Unresolved stub format changed; inspect before generation")
    args.source.write_text(text)
    print(f"Added gated diagnostics to {count} unresolved entry stubs")


if __name__ == "__main__":
    main()
