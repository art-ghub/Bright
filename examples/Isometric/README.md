# Isometric: Bright against hand-written assembly

The rules of Knight Lore (Ultimate, 1984) written again in Bright, to see how the compiler compares with a program that was written in assembly by experts. It is a test, not a game to pass on: the code is new, but it needs the graphics, rooms and tunes of the original.

    ./build.sh                                              # writes iso.z80 and iso.tap
    pip install z80
    python3 tools/compare.py knightlore_v100rc7.lst.txt     # runs both side by side
    python3 tools/compare.py knightlore_v100rc7.lst.txt --speed

The first time `build.sh` downloads a listing of the original from [mrcook/zx-spectrum-games](https://github.com/mrcook/zx-spectrum-games), and `tools/extract.py` makes `data.bri` from it. It needs curl and Python 3.

`data.bri` and everything built from it are in `.gitignore`.

Keys: the bottom row turns, A to G and H to ENTER walk, Q to P jump, the numbers pick up and drop, SPACE stops the game.

## Results

| | Original | Bright |
|---|---|---|
| Code | 8,952 bytes | 8,943 bytes |
| Free memory, from $5B00 up | 0 | 36 bytes |
| A frame, as played | 319,500T | 299,600T (6% faster) |
| A frame, without waits and sounds | 255,500T | 235,700T (8% faster) |
| Entering a room | 1,824,000T | 1,519,000T (17% faster) |
| Source | 4,352 instructions | 2,400 lines |

Averages over 60 random games, with the delays of the slow memory below $8000 as on a real 48K. The `z80` package does not have those delays, so `--speed` prints figures for both that are 3 to 5% lower. Code is the machine code of the functions, without tables, texts and tunes.

The comparison gives both programs the same random numbers and the same keys. After every frame it compares all 40 things in the room and the screen. Menus and the texts at the end are different and are not compared.

## What the memory looks like

    $5B00-$5B9F  drawing queue and stack
    $5BA0-$60FF  the 40 things and the state of the game
    $6100-$D8FF  graphics and rooms, then from $B479 the code, in fast memory
    $D900-$F0FF  the picture before it is shown
    $F100-$FFFF  tables for shifting and mirroring sprites

## Differences from the original

- The order of drawing is worked out with a few comparisons that stop early, instead of a table with 27 cases.
- Things have 30 bytes instead of 32, and the areas to refresh are worked out again instead of being kept on the stack.
- Empty places in the list of things are skipped.
- Texts are different.
