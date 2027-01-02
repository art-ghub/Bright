#!/bin/sh
# Checksums of all examples. They have to be the same on every computer: sh tests/sums.sh build/bright
set -e
P=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
T=$(mktemp -d)
D="a folder, папка"
mkdir "$T/$D"
cp examples/*.bri examples/Glim/*.bri "$T/$D"
cd "$T"
for f in banks double128 fonts48 ship48 multicolour glim tunnel rotozoom; do
    "$P" "$D/$f.bri" --target all --sna --spg --nex > log || { cat log >&2; exit 1; }
done
sum() { if command -v sha256sum > /dev/null; then sha256sum; else shasum -a 256; fi | cut -d' ' -f1; }
for f in banks banks-scorpion256 banks-pentagon512 banks-pentagon1024 banks-kay1024 banks-profi banks-evo double128 fonts48 ship48 multicolour multicolour-128 multicolour-pentagon multicolour-scorpion glim; do
    for x in asm z80; do echo "$(sum < "$D/$f.$x") $f.$x"; done
done
for f in tunnel banks-tsconf; do echo "$(sum < "$D/$f.spg") $f.spg"; done
for f in rotozoom banks-next; do echo "$(sum < "$D/$f.nex") $f.nex"; done
cd / && rm -r "$T"
