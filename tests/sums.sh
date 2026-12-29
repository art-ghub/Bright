#!/bin/sh
# Checksums of all examples. They have to be the same on every computer: sh tests/sums.sh build/bright
set -e
T=$(mktemp -d)
D="$T/a folder, папка"
mkdir "$D"
cp examples/*.bri examples/Glim/*.bri "$D"
for f in banks double128 fonts48 ship48 glim; do
    "$1" "$D/$f.bri" --target all --sna > "$T/log" || { cat "$T/log" >&2; exit 1; }
done
cd "$D"
for f in banks banks-scorpion256 banks-pentagon512 banks-pentagon1024 double128 fonts48 ship48 glim; do
    for x in asm z80; do echo "$(cksum < "$f.$x") $f.$x"; done
done
rm -r "$T"
