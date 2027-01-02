# Bright

A small language for the ZX Spectrum that compiles to the Z80 code you would have written by hand. It is named after the attribute bit.

```
bright game.bri --report      # game.asm, game.z80, game.map, and game.tap for 48K
```

`README.md` tells how to build the compiler. The `.asm` is in sjasmplus syntax, with your source lines as comments.

## Ideas

1. **Nothing hides a loop or a call.** `*` needs a constant, shifts need a constant, `/` and `%` need a power of two. For the rest you call `mul()` or use a table.
2. **The compiler places locals by measuring.** It starts with every local in memory, moves them between registers, counts the T-states of the real output, and keeps the cheapest version. `var p: u8* in hl` pins one.
3. **Cost is part of the language.** `fn f() budget 9000` fails to compile if the worst path can exceed 9000T.
4. **Interrupt state and the mapped bank are known at compile time.** Mistakes with either are compile errors, not crashes.
5. **Locals are static**, so there are no stack frames and no recursion. A function used by both `main` and the interrupt is compiled twice, so the two never share locals.

## Types and values

| Type | Meaning |
|---|---|
| `u8` `i8` `u16` `i16` `bool` | `bool` is a `u8` |
| `T*` | pointer |
| `T[N]` | array; `_` takes the size from the initialiser. `T*[N]` is an array of pointers, `T[2][3]` is 2 rows of 3 |
| `struct` | packed, no padding |
| `fn(T, ...) -> T` | the address of a function; see [Function pointers](#function-pointers) |
| `bits` | a `u8` whose bits have names; see [Data](#data) |

- `w.hi` and `w.lo` are the two bytes of any 16-bit value. This makes `u16` a natural 8.8 fixed-point type.
- `u8 + u8` is `u8` and wraps. Mixing in a 16-bit value widens. Going from 16 to 8 bits needs `.lo`, `.hi` or `u8(x)`.
- `word(hi, lo)`, `u8()`, `i8()`, `u16()`, `i16()` and `ptr()` convert.
- Precedence, loosest first: `||`, `&&`, comparisons, `|`, `^`, `&`, shifts, `+ -`, `* / %`. So `a & 7 == 0` means `(a & 7) == 0`.
- In `x op= e`, `e` is evaluated first and then `x` is read and written.
- `p[i]`, `*p++` and the statement `p++` step by whole elements. `p + n` and `p += n` count bytes, and `n` may be a `u8`.
- Numbers: `42`, `$FF`, `0xFF`, `0b1010`, `'A'`. Strings end with a zero byte.

## Data

```
const SPEED = 2
var lives: u8 = 3
struct Enemy { x: u8, y: u8, w: u16 }
var enemies: Enemy[8]
var ports: Enemy[2] = [[10, 20, 0], [30, 40, 500]]

table wave: i8[64] = |i| round(sin(i * 6.28318 / 64) * 20)   // computed at compile time
table rows: u8*[192] split = |y| scr(0, y)                   // low bytes in one page, high bytes in the next
table bits: u8[8] aligned = |i| 128 >> i                     // page aligned: index is just "ld l,i"
table tune: u8[_] = incbin "tune.bin"
var buffer: u8[6144] at $6000                                // fixed address, not part of the program file
```

A `var` placed with `at` starts with whatever was in memory, so clear it first. A byte array of up to 256 elements on a page boundary is indexed as fast as an `aligned` table. `high(&buffer)` and `low(&buffer)` give the bytes of an address. See [Memory map](#memory-map) for placing buffers without addresses.

**Enums** number names for you, from 0 or from a value you give:

```
enum Kind {
    NONE, MOTH, CRAB,        // 0, 1, 2
    TOAD = 10, SPARK         // 10, 11
}
var kind: Kind = MOTH        // the same as u8, or u16 if a value is over 255
table speed: u8[len(Kind)] = ...   // len is one more than the biggest value
```

The names are ordinary constants and must be unique in the program. When all cases of a `match` come from one enum, the compiler warns if some are missing and there is no `else`.

**Named bits** are a `u8` with a name for each bit you use, from 0 up or as given:

```
bits Flags { near, ignored, moves = 4, solid, deadly = 7 }
struct Thing { x: u8, flags: Flags }

if t.flags.solid && !t.flags.near { }
t.flags.moves = 1                         // "set 4,(ix+1)"
t.flags.solid = t.x > 100
t.flags.near ^= 1
t.flags = Flags.moves | Flags.deadly      // Flags.moves is the mask: 16
```

Changing one bit of any byte, as in `v |= 8` or `v &= ~8`, uses `set` and `res`.

**Lists of different lengths** can stand in a table wherever a pointer is expected. Each is stored on its own, and the table gets its address:

```
struct Box { x: u8, w: u8 }
struct Room { colour: u8, boxes: Box*, exits: u8* }
table waves: u8*[3] = [[1, 2, 3, 0], [4, 0], "text"]
table rooms: Room[2] = [[6, [[1, 2], [3, 4]], [9, 0]],
                        [5, [[5, 6]],         [0]]]
```

Nothing records how long a list is, so end it with a value of your choice or store a count. Behind a pointer to a struct, `[1, 2]` is one struct and `[[1, 2], [3, 4]]` is a list of them.

**Asserts** stop the build if something you rely on stops being true. They cost nothing in the program, and work inside functions too:

```
assert sizeof(Enemy) == 4
assert len(tune) < 256, "the tune is too long for a u8 index"
```

`table` is read-only. Compile-time functions: `sin cos abs min max round int pow atan2 len sizeof` (of a type or a variable), plus `scr`, `cell`, `attr`, `ink` and `paper` with constant arguments. Two also work on values that are not constant: `abs(x)` of an `i8`, and `distance(a, b)`, the difference of two `u8` whichever is bigger.

A local that never changes costs nothing: a number becomes a constant, and a pointer to something with a fixed address, like `var boss: Enemy* = &enemies[3]`, makes `boss.x` as fast as a global.

## Statements

```
if a > 3 && !key(Q) { } else if b { } else { }
while p != 0 bound 20 { }     // "bound" gives the cost checker a limit
loop { break }
repeat 8 { }                  // djnz when b is free
repeat 8 as n { }             // n counts 8, 7 ... 1
repeat d bound 14 { }         // a variable count, with a limit for the cost checker
for i in 0..32 step 4 { }     // the end is tested again on each pass
for e in enemies { e.x += 1 } // e is a pointer, usually ix
unroll 16 as i { }            // i is a constant in each copy
```

A label in front of a loop lets `break` and `continue` reach it from a loop inside:

```
next_enemy: for e in enemies {
    for s in shots {
        if hit(e, s) { continue next_enemy }
    }
}
```

`match` picks a case by an 8-bit value or a range of them, both ends included. With eight or more cases close together it becomes a jump table.

```
match a.kind {
  MOTH       { move_moth(a) }
  CRAB, TOAD { move_walker(a) }
  16..21, 40 { move_ghost(a) }
  else       { }
}
```

A `repeat` with a variable count of 0 runs 256 times, as `djnz` does.

### Function pointers

The name of a function without brackets is its address. Its type is written `fn(types) -> type`:

```
struct Thing { x: u8, update: fn(Thing*) }
table moves: fn(Thing*)[3] = [walk, fly, wait]

t.update = moves[2]
t.update(t)
moves[t.x & 1](t)
```

- A call costs 21T more than a direct one, plus fetching the address.
- The arguments come in fixed registers: a pointer to a struct in `ix`, others in `de`, `bc` or their halves. Too many is an error.
- The compiler takes such a call for the worst of all functions that are used as values and have this type. That decides which registers it saves, what the call costs, and whether it could be recursion, which is an error.
- The interrupt cannot call through a pointer, and an `inline fn` has no address.

`inline fn` pastes its body at the call. Its only `return` is the last statement. `import "file.bri"` includes another file.

## Registers

The compiler chooses, and normally you say nothing. To pin a local or a parameter, name its place:

```
var n: u8 in ixl = 8            // b c d e h l, ixh ixl iyh iyl
var p: u8* in hl = &buffer      // bc de hl ix iy
var t: u8 in shadow b = 0       // the shadow set: b c d e h l bc de hl
var k: u8 in mem = 0            // a memory location
```

- **ix and iy** suit pointers to structs. Their halves are good loop counters when bc, de and hl are busy.
- **iy** is available only in programs with an `interrupt fn` or with `interrupts off`. Otherwise the ROM handler runs, and it needs iy.
- **Shadow registers** cost 8T more for each visit, because the compiler switches sets with `exx`. Visits in a row share one switch.
- `*d++ = *s++` becomes a single `ldi` when d is in de, s in hl and bc is free.
- An `interrupt fn` saves registers with `ex af,af'` and `exx` if nothing else in the program uses the shadow set, and with `push` otherwise.

## Rendering

| Form | Result |
|---|---|
| `scr(x, y)` | address of the byte holding pixel x, y |
| `cell(col, row)` | top line of a character cell |
| `attr(col, row)` | attribute address |
| `down p` | move a screen pointer one pixel line down |
| `down p in cell` | the same, only `inc h`, when you know you stay inside a cell |

With constant arguments the address is worked out by the compiler: `*scr(3, 5) = 255` is `ld a,$FF` and `ld ($4500),a`.

### Sprites

A sprite is a picture drawn as text in the source. The compiler turns it into bytes, and writes one drawing routine for each sprite and mode that you use.

```
sprite gem 8 by 8 {
  "...##..."
  "..#..#.."
  ".#....#."
  "#......#"
  "#......#"
  ".#....#."
  "..#..#.."
  "...##..."
}
draw gem at x, y set
```

The width is a multiple of 8. This one is 8 bytes in memory, a byte for each row, without a header: `$18,$24,$42,$81,$81,$42,$24,$18`. Width and height are only known to the drawing routine.

**The pixels**

| | Plain sprite | `masked` or `loose` sprite |
|---|---|---|
| `#` | ink | ink |
| `.` | not ink: paper with `set`, the background stays with `or` and `xor` | see-through, the background stays |
| `o` | an error | paper, hides what is behind |

A plain sprite has one bit for a pixel, so it cannot tell paper from see-through. `masked` adds a second one, the mask. Before every byte of the picture comes a byte with a 1 where the background stays, and drawing does `screen = (screen AND mask) OR picture`:

```
sprite gem 8 by 8 masked {
  "...##..."                // mask $E7, picture $18
  "..#oo#.."                // mask $C3, picture $24: the inside is solid
  ...
}
```

**Modes** say how the picture gets on the screen. They come after the position:

| Mode | For | What it does |
|---|---|---|
| `set` | plain | overwrites everything under the sprite |
| `or` | plain | adds the ink |
| `xor` | plain | turns pixels over; drawing again at the same place removes the sprite |
| `mask` | `masked`, `loose` | draws ink and paper, keeps the background where the sprite is see-through |
| `erase` | plain, `masked` | clears the whole byte columns under the sprite; it does not need the picture |

**Options** follow the size, in any order:

| Option | What it does |
|---|---|
| `shifts N` | N is 1, 2, 4 or 8, for steps of 8, 4, 2 or 1 pixels across. Without it a sprite only stands on 8-pixel columns: `x = 43` is the same place as `x = 40` |
| `masked` | adds the mask |
| `frames N` | N pictures of the same size one below the other, for animation: `draw walker[frame] at x, y xor` |
| `mirrored` | adds a copy of every frame that faces the other way. With `frames 6 mirrored`, frames 6 to 11 are the copies |
| `loose` | another kind of sprite, see [below](#loose-sprites) |

A byte on the screen holds 8 pixels, so a sprite between two columns has to be moved sideways bit by bit, which is slow. `shifts` stores copies that have already been moved. Each is a byte wider, because the picture spills over:

```
"...##..." with shifts 8      shift 0  $18,$00   00011000 00000000
                              shift 3  $03,$00   00000011 00000000
                              shift 4  $01,$80   00000001 10000000
```

**Memory** in bytes is `(width / 8 + 1) * height * shifts * frames`, twice that with `masked`, and twice again with `mirrored`. The `+ 1` is only there with 2 shifts or more. If there is more than one picture, a table with their addresses is added, 2 bytes for each.

| | Bytes |
|---|---|
| `8 by 8` | 8 |
| `8 by 8 shifts 8` | 128 + 16 |
| `8 by 8 masked shifts 4` | 128 + 8 |
| `16 by 16 masked shifts 4` | 384 + 8 |

- `draw ... to NAME` draws into a buffer instead of the screen: a page-aligned `u8[N]` with 32 bytes per line. Compose there and copy to the screen, and nothing flickers.
- Drawing does not clip. A sprite past the right edge wraps, and one past line 191 writes into the attributes.
- `--report` lists the size and time of every drawing routine, and the `.asm` file has the bytes under the name of the sprite, like `_gem_data`.

### Loose sprites

Loose sprites are stored once, without shifted copies. They are shifted while they are drawn, can be flipped, and can be picked at run time whatever their size:

```
sprite cube 32 by 28 loose { ... }            // always masked: # ink   . see-through   o solid paper
sprite man  24 by 24 loose { ... }
table pictures: u8*[2] = [cube, man]          // the name is an address

draw *pictures[t.kind] at t.x, t.y mask to work flip t.turned
draw cube at 10, 20 mask to work
```

- They are drawn only in `mask` mode and only in a buffer: page-aligned, 32 bytes per line, up to 256 lines.
- A row costs about 100T, plus 80T for each byte, or 36T when `x` is a multiple of 8. The cube takes 11,600T.
- `flip` takes `MIRROR` (64), `UPSIDE` (128), both or 0. The sprite itself is turned in memory when it is not already that way round, which costs about 150T a byte. So two things that show the same sprite in different directions turn it back and forth all the time. The other bits are ignored, so a byte of flags can be passed as it is.
- `picture[0] & 63` is the width in bytes and `picture[1]` the height.
- What is above the top or below the bottom is cut off: `y` from 256 minus the height counts as negative. The right edge wraps.
- They need tables of 3.5K, or 3.75K with `flip`, which are filled before `main` starts (about 30 ms, 50 ms with `flip`). Give them a place with `shifts $F000` in the `memory` block, or they become part of the program file.
- Interrupts are off while one is drawn.

| | Fixed (`shifts N`) | Loose |
|---|---|---|
| Memory for 32 by 28 | 280 bytes for each shift | 226 bytes, plus the tables once |
| Drawing 32 by 28 | about 7,500T | about 11,600T |
| Drawing on the screen | yes | no, only in a buffer |

### Stack blits

`push` and `pop` are the fastest way to write and read memory: 11T and 10T for two bytes. A `stack` block points `sp` at an address of your choice, and turns interrupts off. At its end it puts both back. `push` and `pop()` work only inside such a block.

```
stack $5800 { repeat 192 { unroll 16 { push w } } }
stack &tiles { var w = pop() ... }
```

- `pop()` reads upwards from the address. `push` writes downwards: the first one fills the two bytes below it. So begin at the end of what you want to fill.
- `sp = address` moves the pointer in the middle of a block, to read in one place and write in another.
- Up to 8 pairs can be on the way at once: `hl`, `de`, `bc`, the same three with `shadow`, `ix` and `iy`. The last two take 4T more.
- Calls are rejected inside, because the return address would end up in your data.

```
stack &from {                               // copies 4 bytes
    var a: u16 in ix = pop()
    var b: u16 in shadow hl = pop()
    sp = &to + 4
    push b
    push a
}
```

### Text and fonts

Also: `cls(attr)`, `print "TEXT" at col, row`, `print number at col, row`, `fill(address, count, value)`, `copy(to, from, count)`, `border c`.

**Fonts.** `print` uses the ROM font unless you name one of your own. A font can have any height up to 64, and is 1 to 8, 16, 24 or 32 pixels wide. Letters are drawn side by side, under a string that names them, with a space between drawings:

```
font tiny 4 by 6 {
  "ABC"
  ".#.. ##.. .##."      // # ink   . paper
  "#.#. #.#. #..."
  "###. ##.. #..."
  "#.#. #.#. #..."
  "#.#. ##.. .##."
  ".... .... ...."
  "DEF"                 // more letters, as many groups as you like
  ...
}
font book 8 by 9 proportional { ... }        // each letter is as wide as it is drawn, up to 8
font other 8 by 8 incbin "other.ch8"         // characters from the space on, w / 8 (rounded up) * h bytes each

print "ABC" at col, row font tiny            // from a character cell
print score at pixel x, y font tiny          // from any pixel
```

**Print options** follow the position, in any order, each at most once:

```
print "SCORE" at 1, 0 colour CYAN font tiny
print lives at 24, 1 digits 1 colour WHITE | BRIGHT
print n at 3, 4 to back digits 3
```

| Option | Meaning |
|---|---|
| `font NAME` | a font of your own instead of the ROM font |
| `colour C` | give every cell the text touches this colour, once it is printed. Without it colours stay as they are |
| `digits N` | the last N digits of a number, 1 to 5 (a constant), with leading zeros. Without it there are always 5. An `i8` or `i16` gets a sign in front, `-` or a space, that is not counted |
| `to back` | print on the hidden 128K screen |

`at pixel` needs a font of your own.

- The gaps between letters and lines are part of the drawing. A font without a drawn space still prints one by moving on, except a proportional font, which needs to know how wide it is.
- Letters replace what is under them, exactly their own width.
- Fonts of 8, 16, 24 or 32 pixels are copied in whole bytes, so `at pixel` rounds x down to a multiple of 8. Narrow and proportional fonts are shifted to the exact pixel, which is slower: an 8 by 8 letter takes about 400T, a 4 by 6 one up to 3,600T.
- The compiler reports characters that a printed text or number needs and the font lacks. It can't check a `u8*` text; undrawn characters between the first and the last come out blank, others are garbage.
- In your own routines the name of a font is a `u8*` to where character 0 would be: `tiny + u16(ch) * 6` is the first row of a letter, for a font with 6 bytes a letter.
- `to back` and `bank` blocks work as for sprites. Printing does not clip at the right edge.

## Interrupts

```
var ticks: u8 = 0
interrupt fn frame() budget 2000 { ticks += 1 }

fn main() { loop { wait frame; ... } }
```

Declaring an `interrupt fn` sets up IM 2, its vector table and the handler. The handler saves only the registers it changes, or swaps to the shadow set if that is unused.

- `critical { }` runs with interrupts off. Where they are already off it costs nothing, and a function called from there gets a version that does not turn them back on.
- Changing a variable that the interrupt also writes, such as `score += 1`, is an error outside `critical`. Changes made through pointers are not checked.
- `wait frame` where interrupts are off is an error, because it would hang.

## Exact times

```
exact 224 { ... }             // takes 224T, whichever way the code goes
wait until 14107              // goes on 14107T after the interrupt that ended "wait frame"
```

The compiler measures the finished code. Where branches meet, it makes the quicker one wait, so an `if` takes the same time whether its condition holds or not. What is left it adds at the end of the block. If the code takes longer than you said, that is an error that tells by how much.

This is what effects need that race the electron beam, such as new colours on every scan line:

```
wait frame
stack attr(24, 0) {
    wait until SCREEN_T - 228
    unroll 192 as y { exact LINE_T { ... } }
}
```

| Constant | T-states |
|---|---|
| `FRAME_T` | in a frame |
| `LINE_T` | in a scan line |
| `SCREEN_T` | from the interrupt until the ULA reads the first byte of the picture |

Their values on each machine are in [Machines and build options](#machines-and-build-options).

- Inside there can be anything that takes a known time: conditions, `match`, loops with a constant count, `copy` and `fill` with a constant count, other `exact` blocks, `asm` without loops. A loop with a variable count, `while`, or leaving a loop with `break` is an error.
- A function can be called if it always takes the same time. Put its body into `exact` to be sure.
- `abs()` and `distance()` of values that are not constant take different times and cannot be evened out. Use a table.
- Waiting needs at least 4T, and 5T or 6T are not possible either. It changes only `a` and the flags.
- `wait until` belongs after a `wait frame` in the same function and the same loop. Everything between the two has to take a known time, and so does the `interrupt fn`. `halt` notices the interrupt up to 3T late, so everything can be that much later in some frames.
- An interrupt in the middle of an `exact` block adds its own time.
- The time is right for fast memory. While the ULA draws the 192 lines it slows down reading and writing from `$4000` to `$7FFF`, and odd banks of the 128K, or banks 4 to 7 of the +3. It leaves the last 96T of each line alone (99T on the 128K and the +3), so do it then. The other machines never slow down.
- The Scorpion begins every instruction at an even T-state. An instruction with an odd time takes 1T more there, like `push` with 12T. The compiler counts that, in `exact`, `budget` and the report, so a block that fits elsewhere may be too slow there. All times on it are even.

`examples/multicolour.bri` uses all of this.

## Machines and build options

```
target pentagon, scorpion        // the machines this program is for; the first one is the default
ram 512                          // it needs at least 512K
```

| Target | Machine | Memory, K | `FRAME_T` | `LINE_T` | `SCREEN_T` |
|---|---|---|---|---|---|
| `48` (also without a target line) | Spectrum 48K | 48 | 69888 | 224 | 14335 |
| `128` | Spectrum 128K, +2 | 128 | 70908 | 228 | 14361 |
| `plus3` | Spectrum +2A, +3 | 128 | 70908 | 228 | 14364 |
| `pentagon` | Pentagon | 128, 512, 1024, 2048, 4096 | 71680 | 224 | 17988 |
| `scorpion` | Scorpion ZS-256, with GMX for 2048K | 256, 1024, 2048 | 69888 | 224 | 14344 |
| `kay` | KAY | 256, 1024, 2048, 4096 | 69888 | 224 | 16128 |
| `profi` | Profi | 1024 | 69888 | 224 | 12580 |
| `atm2` | ATM Turbo 2, 2+ | 128 | 69888 | 224 | 14395 |
| `evo` | ZX Evolution, base configuration | 1024 | 71680 | 224 | 17990 |
| `tsconf` | ZX Evolution, TS configuration | 4096 | 71680 | 224 | 17990 |
| `next` | ZX Spectrum Next | 1024, 2048 | 70908 | 228 | 14426 |

**`ram`** says how much memory the program needs. Each machine is built with its smallest size that is big enough: `ram 512` is a Pentagon 512K, but a Scorpion 1024K, because there is none with 512K. A program without the line gets the smallest size of each machine. It is an error if a machine has no size that is big enough.

Several sizes make several programs, and `when BANKS > 8` chooses what goes into each:

```
target pentagon, scorpion
ram 128, 512                     // Pentagon 128K and 512K, Scorpion 256K and 1024K
```

All get a `.z80` file, the 48K also a `.tap`.

    bright game.bri                         # the first machine in the first size: game.z80
    bright game.bri --ram 512               # the first machine with 512K: game-pentagon512.z80
    bright game.bri --target scorpion       # the Scorpion in the first size: game-scorpion256.z80
    bright game.bri --target scorpion1024   # one size of it: game-scorpion1024.z80
    bright game.bri --target all            # every machine in every size
    bright game.bri --set DEBUG=1           # changes "const DEBUG = 0" of the source
    bright game.bri --small                 # functions share equal endings: smaller, 12T for each jump
    bright game.bri --sna                   # game.sna too, for tools that want the memory without packing
    bright game.bri --spg                   # game.spg too, for a ZX Evolution with the TS configuration
    bright game.bri --nex                   # game.nex too, for a ZX Spectrum Next
    bright game.bri --sld                   # game.sld and game.dbg too, for a debugger: see "Debugging in VS Code"

`BANKS` (the memory divided by 16K, 0 on the 48K, 224 on the `tsconf`, 48 or 112 on the `next`) and `MACHINE` (`SPECTRUM48`, `SPECTRUM128`, `PENTAGON`, `SCORPION` and so on, the targets in capitals) are constants. An `if` on them inside a function costs nothing: only the branch that applies is compiled. For declarations there is `when`:

```
when BANKS > 8 {
    bank 9 { table more: u8[_] = incbin "more.bin" }
} else {
    const LEVELS = 4
}
```

- `--ram` takes one of the sizes in the `ram` line, or the real size of the machine that comes from it. The file name has the size only if the machine is built in more than one.
- A name with the size, like `pentagon512`, also works in the `target` line. The `ram` line does not change it. So `target pentagon512, scorpion256` needs no `ram`.
- `128` is the Sinclair 128K and the +2. All other machines of the table run such programs too, because they page the first 8 banks the same way. `plus3`, `atm2` and a `pentagon` with 128K are only for programs that use `exact`, `wait until` or the constants for timing, or a budget that has to match a frame.
- `plus3` is also for the +2A. Its modes with RAM at 0 are not supported. The ATM has more banks than 8, but only TR-DOS can reach them.
- `evo` is the ZX Evolution with the base configuration, which pages like a Pentagon 1024K but numbers the banks in another order. `tsconf` is the one with the TS configuration. 224 of its 256 banks can be used; the system needs the others.
- `--spg` writes an `.spg` too. That is what the real machine loads, and emulators of it. Its banks are packed with MegaLZ where that saves something. The program starts at 3.5 MHz with bank 0 mapped. The special ports of the machine are there for `out`: `out $20AF, 2` is 14 MHz, and `out $01AF, bank` shows a bank as the screen. `examples/tunnel.bri` uses both.
- `when` takes constants declared outside it. `else when` works. Inside can be anything except `target` and `ram`, also `import` and `memory`.
- The part that is not chosen must still be correct syntax, but its files are not opened and its banks need not exist.
- 48K and 128K programs have different layouts (see [Memory map](#memory-map)), so a program for both needs two `memory` blocks, each in a `when`, if it has any.
- A program for more than 128K checks at the start that the memory is there. If not, it prints, for example, NEEDS A SCORPION 256K and stops.
- The low three bits of a bank are always bits 0 to 2 of port `$7FFD`. The others are:

  | | 8 | 16 | 32 | 64 | 128 |
  |---|---|---|---|---|---|
  | `scorpion` | `$1FFD` bit 4 | `$1FFD` bit 6 | `$1FFD` bit 7 | | |
  | `scorpion` with 2048K | `$1FFD` bit 4 | `$DFFD` bit 0 | `$DFFD` bit 1 | `$DFFD` bit 2 | |
  | `kay` | `$1FFD` bit 4 | `$1FFD` bit 7 | `$7FFD` bit 7 | `$7FFD` bit 6 | `$7FFD` bit 5 |
  | `pentagon` | `$7FFD` bit 6 | `$7FFD` bit 7 | `$7FFD` bit 5 | `$DFFD` bit 0 | `$DFFD` bit 1 |
  | `evo` | `$7FFD` bit 5 | `$7FFD` bit 6 | `$7FFD` bit 7 | | |
  | `profi` | `$DFFD` bit 0 | `$DFFD` bit 1 | `$DFFD` bit 2 | | |
  | `tsconf` | port `$13AF` has the whole number, `$7FFD` is not used | | | | |
  | `next` | registers `$56` and `$57` have the whole number, `$7FFD` is not used | | | | |

  On a Pentagon with 1024K or more and on the `evo`, the program writes `$10` to port `$EFF7` first to allow more than 512K. The pages of the `.z80` file have the same numbers as the banks.
- The `.z80` format has no numbers for the KAY, the Profi, the ATM and the ZX Evolution. The files use 64 to 68, and 69 for the Next, which not every emulator knows. If yours does not, choose the machine there yourself.

## Paging


```
target 128
bank 3 {
  table level: u8[2048] = incbin "level1.bin"
  fn unpack() { ... }
}
fn load() { with bank 3 { unpack() } }
```

- Banks 0, 1, 3, 4, 6 and 7, and all from 8 up on bigger machines, can hold code and data at `$C000`. Everything else is in fixed memory from `$8000`.
- Bank 0 is mapped when `main` starts. `with bank N` maps a bank for its block and then restores the one before.
- Reading banked data or calling banked code while another bank is mapped is an error. So is code that would page itself out.
- An interrupt can use `with bank` too. It restores whatever bank it interrupted, even halfway through a switch.
- Banks whose bits are also in `$1FFD` or `$DFFD` (see the table above) take about 40T more for each of these ports that changes. Where `$7FFD` has all bits, all switches cost the same.
- The number can be a variable: see below. `NAME.bank` is the bank that a name lives in, as a constant.
- Pointers do not remember their bank. If you keep one, map its bank yourself before using it.

**Many banks:** `bank A..B { }` declares something that every bank from A to B - 1 has, at the same address. `with bank` takes any `u8` then:

```
target pentagon
ram 2048
bank 64..72 { table music: u8[_] = incbin "music.bin" }       // a file of up to 128K
bank 80..120 {                                                // 40 levels
    table map: u8[2048] = incbin "maps.bin"                   // the first 2048 bytes are in bank 80, the next in 81
    var seen: u8[256]                                         // each bank has its own
}
fn load(level: u8) { with bank map.bank + level { unpack(map) } }
```

- A table gets a part of its file in each bank, as long as its type says. `u8[_]` is a whole bank, 16384 bytes. What the file does not fill is 0. It is an error if the file is too long for the banks.
- Such a block can only have `var` without a value, and `table` with `incbin`. Two of them can have the same banks, but not only some of them in common. An ordinary `bank 80 { }` can add more to one of the banks.
- Inside `with bank` with a variable, only names of such blocks can be used. The compiler does not check that the number is one of their banks. Other data and code in banks need a constant number, also there: `with bank 9 { }` inside it is fine.
- To map a bank and restore the one before takes 200T to 400T with a variable number, and 110T to 220T with a constant.

**Double buffering:** `flip` swaps the visible screen. Inside `with bank 7`, `back_scr`, `back_cell`, `back_attr`, `draw ... to back` and `print ... to back` write to the hidden one. When a program uses `flip`, bank 7 cannot hold anything else.

## Hardware and assembly

```
if key(SPACE) { }             // A-Z, 0-9, ENTER, SPACE, SHIFT, SYM
var j = in(31)
out $FE, 7
ay(8, 15)                     // AY register, value

asm {
  ld a,{x}                    ; a local: its register, or (address)
  ld hl,{buffer}              ; a global: its address
again: djnz again
}
```

`refresh()` reads the `r` register, which nobody can predict once a player is involved: good for starting a random generator. `rnd()` gives a random byte.

The compiler works out which registers an `asm` block changes and keeps live values away from them.

## ZX Spectrum Next

`target next` is for its own processor and memory. The same source works there as on other machines, and some of it gets faster because the compiler uses the new instructions:

| In Bright | Z80 | Next |
|---|---|---|
| `mul(a, b)` | about 500T | 8T, and loading the two registers |
| `scr(x, y)` | about 110T | 16T |
| `down p` | 27T to 59T | 8T |
| a `u16` shifted by 5 | 80T | 23T |
| `u16(x) * 20` | 74T | 23T |
| a `u8` added to a pointer | 20T | 8T |

- `nextreg $07, 3` writes a register of the machine. The first number is a constant. To read one: `out $243B, number`, then `in($253B)`.
- All the other new instructions can be used in `asm`, written as in sjasmplus: `mirror a`, `ldirx`, `test 7`, `push 1000`. On other machines they are an error, so put them inside `when MACHINE == NEXT { }`.
- A program starts at 3.5 MHz, so all the times that the compiler tells are right. `nextreg $07, 3` is 28 MHz: everything takes an eighth of the time then, a frame is eight times as long in T-states, and some reads wait a little. Do not use `exact` there.
- The machine keeps 256K for itself. That leaves banks 0 to 47 with 1024K, and 0 to 111 with `ram 2048`.
- The program in a `.nex` begins with the registers as NextZXOS leaves them: no Layer 2, no sprites. Layer 2 shows three banks in a row. `bank 9..12 { var lines: u8[16384] }` is the usual place, and `examples/rotozoom.bri` shows how to draw there.
- `flip` uses register `$69`, which also turns Layer 2 on and off. Do not use both in one program.

## Memory map

Without instructions the compiler uses this map:

| | 48K | 128K and more |
|---|---|---|
| Program, tables, variables | from `$8000` | from `$8000` |
| Interrupt table and jump, if there is an `interrupt fn` | `$FD00-$FE00`, `$FEFE` | `$BD00-$BE00`, `$BEBE` |
| Stack | below the table, or below `$FF00` | below the table, or below `$C000` |
| Banks | none | `$C000-$FFFF` |

A `memory` block changes any part of it. Every line is optional:

```
memory {
    program    $7400..$E3FF     // where the program starts, and the last byte it may use
    stack      $FC00..$FCFF     // a range, or one address: the stack grows down from there
    interrupts $FD00            // the 257-byte table; the jump is a page and a bit higher
    shifts     $EE00            // the tables of loose sprites, if there are any
//  interrupts off              // or: no interrupts at all, from the first instruction on
    slow       $5B00..$73FF     // any other name is a region for buffers
    fast       $E400..$FBFF
}
var colours: u8[768]  at slow           // the lowest free place in the region
var picture: u8[5632] at fast aligned   // the same, on a page boundary
var fixed:   u8[16]   at $5B00          // an address still works
```

- Buffers are placed in the order they are declared, and small ones fill gaps left by alignment.
- Anything that overlaps, or does not fit in its range or region, is an error that names both sides.
- `--report` prints the final map with the free gaps.
- Memory from `$4000` to `$7FFF` is slowed down by the ULA. If the program starts below `$8000`, tables, sprites and texts come first, and the code and variables last, where memory is fast. The interrupt table must be at `$8000` or higher, or the screen shows snow.
- With `interrupts off` the program never turns them on. That frees `iy` and the system variables at `$5C00`, but `wait frame` cannot be used.
- The program can start at `$5E00` or later. On the 128K everything from `$C000` up belongs to `bank` blocks.

Avoid the names `port_7ffd`, `port_high`, `back_hi`, `start` and `finished` as `asm` labels.

## Errors and warnings

The compiler reports up to 20 errors in one run. It looks for them in three steps: syntax, then declarations, then functions. A step with errors is the last one, so the next kind may show up after you fix them. A program with errors writes no files.

Warnings do not stop the build:

- a variable, parameter, table, sprite or font that is never used, or a variable that is only written
- a function that is never called. Its code is not checked for more than syntax
- a `match` that forgets names of an enum

A name that begins with `_` is never warned about. Neither is one that only another machine or setting uses, inside a `when`.

## Limits

- T-states, also those of `exact`, leave out contended memory, so code that writes to the screen while the ULA is drawing runs slower than the report says. The figures are otherwise upper bounds.
- An expression that needs more registers than exist is an error that asks you to split it. The compiler never spills silently.
- 128K programs come out as `.z80` only, not `.tap`. +3 special paging is not supported.
- Fixed sprites are not clipped, and loose ones only at the top and bottom.
- The halves of ix and iy use instructions that Zilog never documented. Every real Z80 has them, but a few clones do not.

## Debugging in VS Code

[DeZog](https://github.com/maziac/DeZog) shows the `.bri` source while the program runs in an emulator that speaks its DZRP protocol: breakpoints, stepping by line, variables, call stack. The extension in `vscode/` of this folder adds colours, navigation, building, and local variables.

1. Build the extension with `cmake --build build --target vsix`, and install the file it names: "Install from VSIX..." in the menu of the Extensions panel. The compiler is inside. Install DeZog from the same panel.
2. Make a project: `Bright: New Project...` in the command palette. Or open a folder that has `.bri` files.
3. In the emulator run a machine and turn its debugger on. The extension expects it on port 14000; `bright.port` changes that. The machine has to be the one the program is built for.
4. Set a breakpoint and press the debug button at the top right of a `.bri` file. It builds the program and runs it up to the breakpoint. In a new project F5 does the same.

**Buttons:** Build, Run, Debug and Clean are at the top right of a `.bri` file. They work from any file of a program: the main file is the one that has `fn main()` and imports the others, or the one that the setting `bright.main` names. Run opens the `.z80` in the program your system opens such files with, or in the one that `bright.emulator` names. Clean removes what the compiler wrote. The machine is in the status bar; click it to choose another one of the `target` and `ram` lines. `bright.args` has more options of the compiler, such as `["--small"]`.

**Finding things** works in all files of the folder that is open, also while the source has errors: go to definition (F12 or Cmd+click), all references (Shift+F12), another name for something (F2), names of the file (Cmd+Shift+O) and of all files (Cmd+T), completion, and the parameters of a function while its call is typed. The comment above a declaration shows in a hover over its name. An imported file belongs to the programs that import it, so two games in one folder do not mix.

**Tasks:** Cmd+Shift+B builds too. A new project has a task for it, and this is one for another folder:

```
{ "version": "2.0.0", "tasks": [{ "type": "bright", "file": "game.bri", "group": { "kind": "build", "isDefault": true } }] }
```

That is `.vscode/tasks.json`; `"target": "scorpion"` and `"args": ["--small"]` can be added. The setting `bright.compiler` names another compiler than the one in the extension. `vscode/launch.json` is a sample for F5 in a folder with many programs.

**Values:** while the program stands still, the panel **Bright** in the debug sidebar has the locals and globals with their types, and opens structs, arrays and pointers. Values also appear behind the lines, and in a hover over a name like `enemies[2].x`.

- They are right when a line begins. In the middle of one, after "step into" or when a call returns, a value can be half way to its next one, and the panel says so.
- The compiler gives a register to something else after the last use of a local. From there on the panel says "not used any more".
- Only the function that runs now is there, not the ones that called it.
- `--sld` writes this into `game.dbg`, next to `game.sld`. DeZog's own VARIABLES and WATCH do not know it.

The configurations say `"remoteType": "cspect"` because DeZog 3.7 has no other name for such an emulator. In 3.8, `"remoteType": "dzrp", "dzrp": { "port": 14000 }` is the same.

- **Step over** goes to the next line. **Step into** executes one Z80 instruction.
- Global variables have their names in WATCH. A local in memory is `function.local` there; a local in a register has no name.
- `// LOGPOINT n=${b@(n)}` after a statement prints without stopping, once log points are turned on in DeZog. `// ASSERTION` works the same way, and `// WPMEM` after a global variable watches it.
- Code generated by `draw` and `print` has no source line: DeZog shows its disassembly.
- DeZog loads `.z80` and `.sna` only for the 48K and 128K. For a bigger machine the debug button asks you to open the `.z80` in the emulator first. Then it takes the running program and starts it again from the beginning.
- The machine looks like a ZX Next to DeZog: a bank of 16K number N is two banks of 8K, 2N and 2N+1.
