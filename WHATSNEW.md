# What's new in Bright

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
