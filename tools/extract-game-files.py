#!/usr/bin/env python3
"""Recreate ignored game_files from the pinned, read-only source ISO."""

import argparse
import hashlib
import json
import os
import subprocess
from pathlib import Path


def sha256(path):
    h = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--all", action="store_true", help="extract all disc files for runtime work")
    args = parser.parse_args()

    project = Path(__file__).resolve().parent.parent
    manifest = json.loads((project / "config/source-manifest.json").read_text())
    iso = Path(manifest["source_media"]["path"])
    expected = manifest["source_media"]["sha256"]
    if not iso.is_file() or iso.stat().st_size != manifest["source_media"]["size_bytes"]:
        raise SystemExit(f"ISO missing or wrong size: {iso}")
    if sha256(iso) != expected:
        raise SystemExit(f"ISO hash mismatch: {iso}")

    toolkit = Path(manifest["toolchain"]["path"])
    python = os.environ.get("XBOXRECOMP_PYTHON", os.path.join(os.environ.get("XBOXRECOMP", "../xboxrecomp-fork"), ".venv", "bin", "python"))
    output = project / "game_files"
    output.mkdir(exist_ok=True)
    if args.all:
        cmd = [python, "-m", "tools.xiso", "unpack", str(iso), "-o", str(output)]
    else:
        cmd = [python, "-m", "tools.xiso", "get", str(iso), "default.xbe", "-o", str(output)]
    subprocess.run(cmd, cwd=toolkit, check=True)

    xbe = output / "default.xbe"
    if not xbe.is_file() or xbe.stat().st_size != manifest["executable"]["size_bytes"]:
        raise SystemExit(f"Extracted XBE missing or wrong size: {xbe}")
    if sha256(xbe) != manifest["executable"]["sha256"]:
        raise SystemExit(f"Extracted XBE hash mismatch: {xbe}")
    print("Verified extracted default.xbe")


if __name__ == "__main__":
    main()
