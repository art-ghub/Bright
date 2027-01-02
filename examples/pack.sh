#!/bin/sh
# Builds all examples and packs the programs: sh examples/pack.sh build/bright examples.zip
# An example that does not build is left out. So is Isometric: it has the graphics of another game in it,
# which are not to be passed on.
set -e
export BRIGHT="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
OUT="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")"
cd "$(dirname "$0")/.."
T=$(mktemp -d)
mkdir "$T/pack"
git ls-files examples | tar cf - -T - | tar xf - -C "$T"
cp LICENSE "$T/pack/LICENSE.txt"
cd "$T/examples"
built=0
for f in *.bri */build.sh; do
    if [ "$f" = Isometric/build.sh ]; then continue; fi
    case $f in
        */*) name=$(dirname "$f"); sh "$f" --target all --spg --nex > "$T/log" 2>&1 && ok=1 || ok=0 ;;
        *) name=${f%.bri}; "$BRIGHT" "$f" --target all --spg --nex > "$T/log" 2>&1 && ok=1 || ok=0 ;;
    esac
    if [ $ok = 1 ]; then
        echo "$name"
        built=$((built + 1))
        for x in "${f%/*}"/*.z80 "${f%/*}"/*.tap "$name"*.z80 "$name"*.tap "$name"*.spg "$name"*.nex; do
            if [ -f "$x" ]; then mv "$x" "$T/pack/"; fi
        done
    else
        echo "$name is left out:"
        sed 's/^/    /' "$T/log"
        if [ -n "$GITHUB_ACTIONS" ]; then echo "::warning::The example $name does not build"; fi
    fi
done
[ $built -gt 0 ] # none at all is an error
cat > "$T/pack/README.txt" <<'TEXT'
Programs made with Bright, https://github.com/art-ghub/Bright. The sources are in the folder examples there.

Open a .z80 in an emulator. A .tap is for the 48K, also a real one.
An .spg is for the ZX Evolution with the TS configuration, and a .nex for the ZX Spectrum Next.
The end of the name tells the machine. Without one it is the 48K, or the 128K for banks and double128.

glim          a puzzle platformer
multicolour   new colours on every scan line. Take the file for your machine: the timing has to fit
banks         prints a line from every memory bank
double128     sprites on two screens, with a tune
rotozoom      a picture that turns in 256 colours. Only for the Next
tunnel        192 pictures in 3 megabytes, 50 a second. Only for the TS configuration
fonts48       fonts of all sizes
ship48        a ship among stars: O, P, Q and A move it
TEXT
rm -f "$OUT"
(cd "$T/pack" && zip -q "$OUT" *)
rm -r "$T"
