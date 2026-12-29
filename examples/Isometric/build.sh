#!/bin/sh
cd "$(dirname "$0")" || exit 1
if [ ! -f data.bri ]; then
    echo "data.bri is missing: the graphics, rooms and tunes of the original, which are not part of this project."
    echo "Make it once from the listing:"
    echo
    echo "    curl -LO https://raw.githubusercontent.com/mrcook/zx-spectrum-games/master/knight-lore/original/knightlore_v100rc7.lst.txt"
    echo "    python3 tools/extract.py knightlore_v100rc7.lst.txt"
    exit 1
fi
# Build the compiler first: see README.md in the root folder. BRIGHT names another one.
"${BRIGHT:-../../build/bright}" iso.bri --small "$@"
