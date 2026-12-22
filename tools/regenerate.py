#!/usr/bin/env python3
"""Regenerate the recompiled C for Gun Valkyrie from the player's own disc.

Nothing this produces is redistributable: src/recomp/gen/ and build/ are
derived from the game and are gitignored. Every player runs this against
their own copy.

Python rather than shell so the Windows launcher can run it too (through
tools/build_from_iso.py, with the embeddable Python it ships). regenerate.sh
is the development wrapper: it checks the pinned inputs with
tools/verify-inputs.py, keeps the previous output, then runs this with the
toolkit's venv. The steps and their arguments are regenerate.sh's, which
they replaced; the generated C must stay byte-identical to what it made.

  1. xbe_parser      the patched fork (toolchains/xboxrecomp)
  2. disasm          the pinned upstream disassembler (toolchains/
                     upstream-disasm, v0.13.1): the same JSON schema as the
                     fork's, but it bounds tail-jump aliases; Phase 0
                     compared the two on this exact XBE. With the seeds.
  3. func_id         skipped: the fork's tools.func_id hard-codes a Burnout/
                     RenderWare section map and would make false engine
                     classifications here. abi_analysis gets an empty set
                     and still inspects each function's own bytes.
  4. abi_analysis    the patched fork
  5. recomp          the patched fork, every function, 1000 per file, with
                     the trace hooks and recomp_manual.c's overrides excluded
  then tools/instrument-unresolved-stubs.py (needed: the build links its
  diagnostics) and tools/report-unresolved-tails.py (an audit report).

Every intermediate goes to build/analysis/ inside this project, never into a
toolkit, so one title's analysis cannot be read by another's build. Each
step's output is kept in build/analysis/<step>.log and echoed here, so the
launcher's build screen can show it.

Usage:  python tools/regenerate.py [--xbe PATH] [--toolkit DIR] [--upstream DIR]
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys

PROJECT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MANIFEST = os.path.join(PROJECT, "config", "source-manifest.json")
SEEDS = os.path.join(PROJECT, "config", "seeds", "seed-functions.json")
TRACE = os.path.join(PROJECT, "config", "trace-functions.json")

# Runs `python -m <module>` with the toolkit on sys.path, written out because
# `-m` alone resolves modules against the working directory, and the embedded
# Python the Windows launcher ships ignores that (its ._pth file fixes
# sys.path, as Python's embeddable distribution is meant to).
_RUN_MODULE = ("import runpy, sys; sys.path.insert(0, sys.argv[1]); "
               "sys.argv = [sys.argv[2]] + sys.argv[3:]; "
               "runpy.run_module(sys.argv[0], run_name='__main__', alter_sys=True)")


def module_cmd(toolkit, module, *args):
    return [sys.executable, "-c", _RUN_MODULE, toolkit, module, *args]


def step(title, cmd, cwd, log):
    """Run one step in cwd; its output goes to log and is echoed."""
    print(f"==> {title}", flush=True)
    with open(log, "w", encoding="utf-8", newline="\n") as out:
        proc = subprocess.Popen(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, encoding="utf-8", errors="replace", bufsize=1,
                                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        for line in proc.stdout:
            out.write(line)
            print("    " + line.rstrip(), flush=True)
        if proc.wait() != 0:
            sys.exit(f"{title} failed (exit {proc.returncode}); see {log}")


def check_xbe(xbe, want):
    """Refuse an executable that is not the one this project was built
    against. A lift from a different XBE (another region, a revision) matches
    none of the seeds, overrides or evidence here, and would fail in ways
    that look like bugs."""
    h = hashlib.sha256()
    with open(xbe, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    if h.hexdigest() != want["sha256"]:
        sys.exit(f"{xbe} is not the Gun Valkyrie retail executable this project supports "
                 f"(title ID {want['title_id']}).\n"
                 f"  sha256 {h.hexdigest()}\n  want   {want['sha256']}")


def main():
    with open(MANIFEST) as f:
        m = json.load(f)
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--xbe", default=os.path.join(PROJECT, "game_files", "default.xbe"))
    ap.add_argument("--toolkit", default=os.path.join(PROJECT, "toolchains", "xboxrecomp"),
                    help="the patched xboxrecomp fork")
    ap.add_argument("--upstream", default=os.path.join(PROJECT, "toolchains", "upstream-disasm"),
                    help="the pinned upstream disassembler")
    args = ap.parse_args()
    xbe = os.path.abspath(args.xbe)
    toolkit = os.path.abspath(args.toolkit)
    upstream = os.path.abspath(args.upstream)
    if not os.path.isfile(xbe):
        sys.exit(f"missing {xbe}: supply your own disc image")
    for d in (toolkit, upstream):
        if not os.path.isdir(os.path.join(d, "tools")):
            sys.exit(f"missing a toolkit at {d}")
    check_xbe(xbe, m["executable"])

    analysis = os.path.join(PROJECT, "build", "analysis")
    xbe_analysis = os.path.join(analysis, "xbe-analysis.json")
    disasm = os.path.join(analysis, "disasm")
    func_id = os.path.join(analysis, "func_id")
    abi = os.path.join(analysis, "abi")
    recomp = os.path.join(analysis, "recomp")
    gen = os.path.join(PROJECT, "src", "recomp", "gen")
    for d in (disasm, func_id, abi, recomp):
        os.makedirs(d, exist_ok=True)
    # Stale chunk files from an earlier lift would enter the build with
    # mismatched dispatch entries, so generation always starts empty.
    # (regenerate.sh moves a previous output aside before calling this.)
    if os.path.exists(gen):
        shutil.rmtree(gen)
    os.makedirs(gen)

    step("Parsing the XBE",
         module_cmd(toolkit, "tools.xbe_parser", xbe, "--json", xbe_analysis),
         toolkit, os.path.join(analysis, "xbe-parser.log"))
    step("Finding the game's functions",
         module_cmd(upstream, "tools.disasm", xbe, "--analysis-json", xbe_analysis,
                    "-o", disasm, "--force", "--seed-functions", SEEDS),
         upstream, os.path.join(analysis, "disasm.log"))
    with open(os.path.join(func_id, "identified_functions.json"), "w", newline="\n") as f:
        f.write("[]\n")
    step("Analysing calling conventions",
         module_cmd(toolkit, "tools.abi_analysis", xbe, "--disasm-dir", disasm,
                    "--func-id-dir", func_id, "--output-dir", abi),
         toolkit, os.path.join(analysis, "abi.log"))
    step("Recompiling every function to C",
         module_cmd(toolkit, "tools.recomp", xbe, "--all", "--split", "1000",
                    "--gen-dir", gen, "-o", recomp,
                    "--disasm-dir", disasm, "--func-id-dir", func_id, "--abi-dir", abi,
                    "--trace-functions", TRACE,
                    "--exclude-manual", os.path.join(PROJECT, "src", "recomp_manual.c")),
         toolkit, os.path.join(analysis, "recomp.log"))
    step("Marking unresolved entries",
         [sys.executable, os.path.join(PROJECT, "tools", "instrument-unresolved-stubs.py"),
          os.path.join(gen, "recomp_stubs_unresolved.c")],
         PROJECT, os.path.join(analysis, "instrument-stubs.log"))
    step("Reporting unresolved tails",
         [sys.executable, os.path.join(PROJECT, "tools", "report-unresolved-tails.py"),
          "--project", PROJECT],
         PROJECT, os.path.join(analysis, "unresolved-tails.log"))
    print(f"==> Complete: {gen}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
