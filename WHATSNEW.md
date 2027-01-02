# What's new in Bright

## 0.1.3

**ZX Spectrum Next**

- `target next`, with 1024K or `ram 2048`. `--nex` writes a file for the real machine.
- The compiler uses the new instructions of its processor: `mul()`, `scr()`, `down`, shifts, products and array elements are faster there. Nothing has to be changed in the source.
- `nextreg $07, 3` writes a register of the machine, and `asm` knows all new instructions.
- `examples/rotozoom.bri` turns and zooms a picture in 256 colours.

**Fixed**

- `aligned` did nothing for arrays with more than 256 elements. They begin at a page boundary now.

## 0.1.2

**Memory has its own line**

- `target` names the machines and `ram` the memory: `target pentagon, scorpion` and `ram 512`. Each machine gets its smallest size that is big enough.
- `ram 128, 512` builds the program for both, and `--ram 512` chooses one.
- `MACHINE` is only the platform now: `PENTAGON` and `SCORPION` instead of `PENTAGON512` and `SCORPION256`. Use `BANKS` for the size. Names like `pentagon512` still work in `target` and `--target`.

**Many banks**

- `with bank n` works with a variable.
- `bank 64..72 { table music: u8[_] = incbin "music.bin" }` spreads a file over several banks. Variables in such a block exist once in each bank.
- `music.bank` is the first bank of it.
- `atan2(y, x)` works at compile time.

**More machines**

- `plus3`, for programs that depend on time. It is also for the +2A.
- The Pentagon with 2048K and 4096K, the Scorpion with 1024K and 2048K, and the KAY with 256K to 4096K.
- `profi`, with all its banks.
- `evo` and `tsconf`, the two configurations of the ZX Evolution. `tsconf` can use 3.5 megabytes, and `--spg` writes a file for the real machine.
- `examples/tunnel.bri` fills 3 megabytes with pictures and plays them at 50 a second.
- `atm2`, as a 128K with its own timing.

**Scorpion**

- It begins every instruction at an even T-state, and the compiler did not know that. Code in `exact` was up to 10% slower than it said, and so was the report. Both are right now. A program that only just fitted its `budget` may not fit any more.
- `SCREEN_T` is 14344 instead of 14335.

**Other things**

- Programs for the Pentagon 1024K no longer turn on the turbo mode of machines that have one.
- `examples/multicolour.bri` runs on 8 machines, and `examples/banks.bri` on 7, in 11 sizes.

## 0.1.1

**Code that keeps time with the electron beam**

- `exact 224 { ... }` takes exactly that many T-states, whichever way the code goes. The compiler makes the quicker branches wait, adds what is left at the end, or tells by how much the code is too slow.
- `wait until N` goes on N T-states after the interrupt that ended `wait frame`.
- `FRAME_T`, `LINE_T` and `SCREEN_T` are the times of the machine that you build for.
- `examples/multicolour.bri` shows what it is good for: 16 columns with new colours on every scan line, without assembly.

**Stack blocks**

- `sp = address` moves the pointer, to `pop` in one place and `push` in another.
- `pop()` fills any pair: also `ix`, `iy` and the shadow registers.

**Machines**

- `pentagon128`, for programs that depend on time. Others for the 128K run on a Pentagon as they are.

**Better code**

- Fewer switches between the register sets.
- Pairs in the shadow registers are added where they are: `add hl,de` instead of a way through the main registers.

**VS Code**

- Colours and completion for all of this, and help when the mouse is over `exact`, `wait`, `stack`, `sp` and the times.

**Other things**

- `print` takes constants of the language, like `print LINE_T at 1, 1`.
- Releases have the compiler and the extension for Linux too.
- Releases have the examples as programs that are ready to run.
- `examples/Isometric/build.sh` downloads what it needs.

## 0.1.0

The first release: the compiler in C++20 for macOS, Linux and Windows, the standard library, the examples, and the extension for VS Code with projects, navigation and debugging.
