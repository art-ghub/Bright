#!/bin/sh
# Proves that every room can be finished: runs the real game code on a Z80 core and searches for winning keys.
# Needs python3 with "pip install z80 zx pillow" and a C++17 compiler.
set -e
cd "$(dirname "$0")"; ../build.sh > /dev/null
T=$(mktemp -d); HERE=$(pwd)
pip download -q z80 --no-deps --no-binary :all: -d "$T"; tar xf "$T"/z80-*.tar.gz -C "$T"; cp "$T"/z80-*/z80.h "$T"/
python3 - "$T" <<'P'
import sys, os, zx
tap = open('../glim.tap','rb').read(); i = 0
while i < len(tap): n = tap[i] | tap[i+1] << 8; head, block = (block if i else b''), tap[i+3:i+1+n]; i += n + 2
org = head[13] | head[14] << 8  # where the header says the program goes
open(sys.argv[1]+'/img.bin','wb').write(block.ljust(65536-org, b'\0'))  # the last block is the program
open(sys.argv[1]+'/org','w').write(str(org))
open(sys.argv[1]+'/rom48.bin','wb').write(open(os.path.dirname(zx.__file__)+'/roms/Spectrum48.rom','rb').read())
P
c++ -std=c++17 -O3 -w -I"$T" -o "$T/solve" solve.cpp
ROOMS=$(sed -n 's/^const ROOMS = \([0-9]*\).*/\1/p' ../rooms.bri); cd "$T"
# A quick search first; rooms where enemies are everywhere need the slower ones. The bonus room is number ROOMS.
prove() {
    for how in "60 1 1.5" "300 1 -150" "600 3 -300"; do
        ./solve img.bin "$(cat org)" "$HERE/../glim.map" "$1" $how > "$1.txt" && return
    done
}
r=0
while [ $r -le $ROOMS ]; do
    prove $r & r=$((r+1))
    [ $r -le $ROOMS ] && { prove $r & r=$((r+1)); }
    wait
done
r=0
while [ $r -le $ROOMS ]; do cat $r.txt; r=$((r+1)); done | tee "$HERE/routes.txt" | cut -d' ' -f1-7
! grep -v '^OK' "$HERE/routes.txt"
