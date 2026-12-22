#!/bin/sh
# Assemble the Windows release folder:
#
#   <OUT>/GunValkyrie.exe            the launcher (build.sh)
#   <OUT>/README.txt
#   <OUT>/recomplauncher.json        for RecompLauncher (the committed file at the
#                                    repository root), next to the program
#   <OUT>/tools/VERSION
#   <OUT>/tools/python/              embeddable Python + capstone, cmake, ninja
#   <OUT>/tools/zig/                 zig (the C compiler)
#   <OUT>/tools/shims/               zcc/zar/zranlib/zrc.exe, which CMake runs
#   <OUT>/tools/implib/              libxinput.a, libd3dcompiler.a, libsynchronization.a
#   <OUT>/tools/toolkit/             the xboxrecomp fork at the pinned commit,
#                                    with this project's patches applied
#   <OUT>/tools/upstream-disasm/     upstream xboxrecomp at the pinned commit
#                                    (function discovery only)
#   <OUT>/tools/dsp56300/            the audio DSP library (MIT), prebuilt
#   <OUT>/tools/project/             this repository's COMMITTED sources that
#                                    the build runs, and nothing else
#
# No game data: the player's disc is the only input, on their own machine.
#
# Only committed files ship. The project goes in by an allowlist (what
# tools/build_from_iso.py runs), so developer tools, research, logs and the
# mod presets stay out however the tree grows. The toolkit is rebuilt here
# from its pinned commit and the patches in config/source-manifest.json, then
# compared with toolchains/xboxrecomp, so the release has exactly the code the
# development builds were tested with. The manifest itself ships reduced to
# what the build reads (the XBE's identity): its paths are this machine's.
#
#   OUT         default ./GunValkyrie-Windows
#   VERSION     default 0.1.0
#   ZIG         zig for building the launcher here (default zig on PATH)
#   CACHE       downloads from fetch_toolchain.sh
set -e
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT=$(dirname "$HERE")
OUT=${OUT:-./GunValkyrie-Windows}
VERSION=${VERSION:-0.1.0}
CACHE=${CACHE:-$HOME/.cache/breakdown-win-toolchain}
MANIFEST=$PROJECT/config/source-manifest.json
GITSAFE="-c safe.directory=*"
manifest() { python3 -I -c "import json,sys;m=json.load(open(sys.argv[1]));print(eval(sys.argv[2]))" "$MANIFEST" "$1"; }

if [ -n "$(git $GITSAFE -C "$PROJECT" status --porcelain --untracked-files=no)" ]; then
    echo "WARNING: $PROJECT has uncommitted changes; only committed files ship." >&2
fi

"$HERE/fetch_toolchain.sh"
OUT="$HERE/out" "$HERE/build.sh"

STAGE=$(mktemp -d "${TMPDIR:-/tmp}/gv-release.XXXXXX")
trap 'rm -rf "$STAGE"' EXIT
T=$STAGE/tools
mkdir -p "$T/python/Lib/site-packages" "$T/toolkit" "$T/upstream-disasm" "$T/project" "$T/dsp56300"

cp "$HERE/out/GunValkyrie.exe" "$STAGE/"
cp "$HERE/README.txt" "$STAGE/README.txt"
# RecompLauncher reads this file from the release, never from the repository.
# The committed one ships, and it has to be valid JSON.
git $GITSAFE -C "$PROJECT" show HEAD:recomplauncher.json > "$STAGE/recomplauncher.json"
python3 -I -c "import json,sys;json.load(open(sys.argv[1], encoding='utf-8'))" "$STAGE/recomplauncher.json"
printf '%s\n' "$VERSION" > "$T/VERSION"

# Python. Its ._pth file fixes sys.path (the embeddable distribution ignores
# PYTHONPATH and the working directory), so site-packages is added there.
unzip -q "$CACHE/python-3.14.7-embed-amd64.zip" -d "$T/python"
printf 'python314.zip\n.\nLib\\site-packages\n' > "$T/python/python314._pth"
for w in "$CACHE"/wheels/*.whl; do unzip -q -o "$w" -d "$T/python/Lib/site-packages"; done
# Unzipping is not installing: a wheel's <name>.data/scripts (ninja.exe) is
# moved into place by pip. Put them beside python.exe, where the ninja
# package looks when there is no Scripts folder.
for d in "$T"/python/Lib/site-packages/*.data; do
    [ -d "$d/scripts" ] && mv "$d"/scripts/* "$T/python/"
    rm -rf "$d"
done

# zig, the shims CMake runs it through, and the import libraries the game
# links that zig's MinGW lacks (made from zig's own .def files).
unzip -q "$CACHE/zig-x86_64-windows-0.14.1.zip" -d "$STAGE"
mv "$STAGE/zig-x86_64-windows-0.14.1" "$T/zig"
cp -r "$HERE/out/shims" "$T/shims"
mkdir -p "$T/implib"
DEFS=$T/zig/lib/libc/mingw/lib-common
"${ZIG:-zig}" dlltool -d "$DEFS/xinput1_4.def" -l "$T/implib/libxinput.a" -m i386:x86-64
"${ZIG:-zig}" dlltool -d "$DEFS/d3dcompiler_47.def" -l "$T/implib/libd3dcompiler.a" -m i386:x86-64
# Rust's std inside dsp56300 links "synchronization" (WaitOnAddress), which is
# MinGW's alias for this API set.
"${ZIG:-zig}" dlltool -d "$DEFS/api-ms-win-core-synch-l1-2-0.def" -l "$T/implib/libsynchronization.a" -m i386:x86-64

# The toolkit: the pinned fork commit, then this project's patches in the
# manifest's order, checked against the development tree file by file.
FORK=$(manifest "m['toolchain']['source_path']")
PIN=$(manifest "m['toolchain']['source_commit']")
git $GITSAFE -C "$FORK" archive "$PIN" | tar -x -C "$T/toolkit"
# (git apply outside a repository applies to the files, as patch(1) would.)
for p in $(manifest "' '.join(e['path'] for e in m['toolchain']['local_patches'])"); do
    (cd "$T/toolkit" && git apply "$PROJECT/$p")
done
DEV=$PROJECT/toolchains/xboxrecomp
(cd "$DEV" && git $GITSAFE ls-files -c -o --exclude-standard) | sort > "$STAGE/dev-files"
(cd "$T/toolkit" && find . -type f | sed 's|^\./||') | sort > "$STAGE/rel-files"
if ! cmp -s "$STAGE/dev-files" "$STAGE/rel-files"; then
    echo "ERROR: the rebuilt toolkit's files differ from $DEV:" >&2
    diff "$STAGE/dev-files" "$STAGE/rel-files" | head -20 >&2
    exit 1
fi
while read -r f; do
    cmp -s "$DEV/$f" "$T/toolkit/$f" || { echo "ERROR: toolkit file differs from $DEV: $f" >&2; exit 1; }
done < "$STAGE/dev-files"
echo "toolkit: $PIN + $(manifest "len(m['toolchain']['local_patches'])") patches, identical to $DEV"

# The upstream disassembler at its pinned commit.
UP=$PROJECT/toolchains/upstream-disasm
UPPIN=$(manifest "m['disassembler']['commit']")
git $GITSAFE -C "$UP" archive "$UPPIN" | tar -x -C "$T/upstream-disasm"

# dsp56300: the header, the library and its licenses; not its tools.
DSP=$PROJECT/toolchains/dsp56300/dsp56300-0.1.3-x86_64-pc-windows-gnu
echo "$(manifest "m['dsp56300']['sha256']")  $PROJECT/$(manifest "m['dsp56300']['path']")" | sha256sum -c --quiet
cp -r "$DSP/include" "$DSP/lib" "$DSP"/LICENSE "$DSP"/THIRDPARTY-* "$T/dsp56300/"

# The project: committed files the build runs, by allowlist.
(cd "$PROJECT" && git $GITSAFE ls-files -c -z -- CMakeLists.txt src config/seeds config/trace-functions.json \
    tools/build_from_iso.py tools/xiso_extract.py tools/regenerate.py \
    tools/instrument-unresolved-stubs.py tools/report-unresolved-tails.py \
    | xargs -0 tar -c) | tar -x -C "$T/project"
python3 -I -c "
import json, sys
m = json.load(open(sys.argv[1]))
e = m['executable']
out = {'schema': m['schema'], 'executable': {k: e[k] for k in ('disc_name', 'size_bytes', 'sha256', 'title', 'title_id')}}
open(sys.argv[2], 'w').write(json.dumps(out, indent=2) + '\n')" "$MANIFEST" "$T/project/config/source-manifest.json"

# Line endings the Windows tools and Notepad both read.
sed -i 's/$/\r/' "$STAGE/README.txt"

mkdir -p "$OUT"
rm -rf "$OUT/tools" "$OUT/GunValkyrie.exe" "$OUT/README.txt" "$OUT/recomplauncher.json"
cp -r "$STAGE"/. "$OUT"/
rm -f "$OUT/dev-files" "$OUT/rel-files"
echo "release $VERSION assembled in $OUT ($(du -sh "$OUT" | cut -f1))"
