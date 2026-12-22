#!/usr/bin/env python3
"""Replay the pinned runtime patches and compare every local source delta."""
import json
import subprocess
import tempfile
from pathlib import Path


def main():
    root = Path(__file__).resolve().parents[1]
    manifest = json.loads((root / 'config/source-manifest.json').read_text())
    toolkit = Path(manifest['toolchain']['path'])
    def git(*args):
        return subprocess.check_output(['git', '-C', str(toolkit), *args])
    tracked = git('diff', '--name-only', 'HEAD', '-z').decode().split('\0')
    untracked = git('ls-files', '--others', '--exclude-standard', '-z').decode().split('\0')
    tracked = [p for p in tracked if p]
    paths = sorted(set(tracked + [p for p in untracked if p]))
    with tempfile.TemporaryDirectory(prefix='gv-patch-replay-') as directory:
        replay = Path(directory)
        for name in tracked:
            dest = replay / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(git('show', f"{manifest['toolchain']['source_commit']}:{name}"))
        for entry in manifest['toolchain']['local_patches']:
            subprocess.run(['git', '-C', str(replay), 'apply', str(root / entry['path'])],
                           check=True, capture_output=True)
        mismatches = [name for name in paths
                      if not (replay / name).is_file()
                      or (replay / name).read_bytes() != (toolkit / name).read_bytes()]
    report = {'source_commit': manifest['toolchain']['source_commit'],
              'patches': manifest['toolchain']['local_patches'],
              'compared_files': paths, 'mismatches': mismatches}
    output = root / 'build/phase2/toolchain-patch-replay.json'
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(report, indent=2) + '\n')
    if mismatches:
        raise SystemExit('Patch replay differs from local files: ' + ', '.join(mismatches))
    print(f"Pinned patches reproduce all {len(paths)} local toolchain source/test deltas")


if __name__ == '__main__':
    main()
