#!/bin/sh
# Regenerates only the main image; unchanged files keep their mtime.
cd "$(dirname "$(readlink -f "$0")")/.." || exit 1
mkdir -p build/recomp/all; T=${TMPDIR:-/tmp}/m2_all_old; rm -rf "$T"; cp -a build/recomp/all "$T"
python3 -I third_party/recompkit/recomp/recomp.py -j 4 --volatile-fp --abi-calls --guard-disp --no-ret-target --functions all --split 400 --out build/recomp/all > build/recomp.log 2>&1
n=0; for f in build/recomp/all/*.c; do b=$(basename $f); if cmp -s $f $T/$b; then touch -r $T/$b $f; else n=$((n+1)); fi; done
echo "changed files: $n"; rm -rf "$T"
