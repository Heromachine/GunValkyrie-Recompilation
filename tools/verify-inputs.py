#!/usr/bin/env python3
"""Refuse to analyze an XBE or toolchain revision other than the pinned inputs."""

import argparse
import hashlib
import json
import subprocess
from pathlib import Path


def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--iso", action="store_true", help="also hash the source ISO")
    args = parser.parse_args()
    project = Path(__file__).resolve().parent.parent
    manifest = json.loads((project / "config/source-manifest.json").read_text())

    xbe = project / manifest["executable"]["path"]
    if not xbe.is_file() or xbe.stat().st_size != manifest["executable"]["size_bytes"]:
        raise SystemExit(f"XBE missing or wrong size: {xbe}")
    if digest(xbe) != manifest["executable"]["sha256"]:
        raise SystemExit(f"XBE hash mismatch: {xbe}")

    if args.iso:
        iso = Path(manifest["source_media"]["path"])
        if not iso.is_file() or iso.stat().st_size != manifest["source_media"]["size_bytes"]:
            raise SystemExit(f"ISO missing or wrong size: {iso}")
        if digest(iso) != manifest["source_media"]["sha256"]:
            raise SystemExit(f"ISO hash mismatch: {iso}")

    toolkit = Path(manifest["toolchain"]["path"])
    head = subprocess.check_output(["git", "-C", str(toolkit), "rev-parse", "HEAD"], text=True).strip()
    if head != manifest["toolchain"]["source_commit"]:
        raise SystemExit(f"Toolchain HEAD mismatch: {head}")
    for patch in manifest["toolchain"].get("local_patches", []):
        patch_path = project / patch["path"]
        if not patch_path.is_file() or digest(patch_path) != patch["sha256"]:
            raise SystemExit(f"Toolchain patch missing or hash mismatch: {patch_path}")
    # The patches stack: a later one may edit lines an earlier one added
    # (lifter-flags-across-split rewrites the fall-through line that
    # lifter-fallthrough-ebp introduced), so a reverse check of each patch on
    # its own against the finished tree fails although the tree is right.
    # Replay them in order from the pinned commit and compare every changed
    # file instead (verify-patch-replay.py, which also covers new files).
    result = subprocess.run(
        ["python3", str(project / "tools" / "verify-patch-replay.py")],
        capture_output=True, text=True)
    if result.returncode:
        raise SystemExit("Toolchain is not the pinned commit plus its patches:\n"
                         + (result.stderr or result.stdout))
    disassembler = manifest.get("disassembler")
    if disassembler:
        path = Path(disassembler["path"])
        disasm_head = subprocess.check_output(["git", "-C", str(path), "rev-parse", "HEAD"], text=True).strip()
        if disasm_head != disassembler["commit"]:
            raise SystemExit(f"Disassembler HEAD mismatch: {disasm_head}")
    print(f"Verified XBE {xbe.name} and toolchain {head[:12]}")


if __name__ == "__main__":
    main()
