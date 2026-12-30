#!/bin/sh
# Build the compiler first: see README.md in the root folder. BRIGHT names another one.
# The first time this downloads a listing of the original game and takes the graphics, rooms and tunes out of it.
# They are not part of this project, and what is built with them is not to be passed on.
cd "$(dirname "$0")" || exit 1
LISTING=knightlore_v100rc7.lst.txt
if [ ! -f data.bri ]; then
    if [ ! -f $LISTING ]; then
        echo "Downloading $LISTING"
        curl -fsSL --retry 3 -o $LISTING.part https://raw.githubusercontent.com/mrcook/zx-spectrum-games/master/knight-lore/original/$LISTING || {
            rm -f $LISTING.part
            echo "That did not work. Put the file here yourself, or try again."
            exit 1
        }
        mv $LISTING.part $LISTING
    fi
    python3 tools/extract.py $LISTING || { rm -f data.bri; exit 1; }
fi
"${BRIGHT:-../../build/bright}" iso.bri --small "$@"
