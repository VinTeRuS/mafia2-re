#!/bin/sh
# Builds and runs bones_test.cpp against the original code from the user's mafia2.exe. Output in build/difftest.
set -e
cd "$(dirname "$0")/../.."
O=build/difftest; mkdir -p $O
python3 - > $O/bones_orig.h <<'P'
import pefile, os
pe = pefile.PE(os.path.expanduser('~/mafia2-re-data/game/pc/mafia2.exe'), fast_load=True)
arr = lambda va, n: ",".join(str(b) for b in pe.get_data(va - 0x400000, n))
print("static const struct { uint32_t va, size; unsigned char bytes[0x900]; } kCodes[] = {")
for va, end in ((0x1463ae0, 0x1464337), (0xfe73d0, 0xfe7686), (0x14704f0, 0x147053d), (0x1412700, 0x1412703), (0xfd04c0, 0xfd0560)):
    print("  {0x%xu, %du, {%s}}," % (va, end - va, arr(va, end - va)))
print("};")
print("static const struct { uint32_t va; unsigned char bytes[16]; } kConsts[] = {")
for va in (0x18f0e80, 0x18f11c4, 0x18f136c):
    print("  {0x%xu, {%s}}," % (va, arr(va, 16)))
print("};")
P
g++ -std=c++17 -m32 -O2 -msse2 -mfpmath=sse -ffp-contract=off -Itools/difftest -I$O -o $O/bones_test tools/difftest/bones_test.cpp
$O/bones_test "$@"
