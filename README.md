# Bright

A language and compiler for the ZX Spectrum. The language is described in `LANGUAGE.md`. `WHATSNEW.md` lists what has changed.

![Colours that change on every scan line](examples/multicolour.gif)

## Building the compiler

It is C++20 without any libraries, for macOS, Linux and Windows. CMake 3.16 or later is needed.

    cmake -B build
    cmake --build build --config Release

The compiler is then `build/bright` (`build/Release/bright.exe` with Visual Studio). It needs no other files: the standard library, `prelude.bri`, is also inside it. `cmake --install build` puts it on the PATH.

## Using it

    build/bright examples/ship48.bri --report

Then open `examples/ship48.z80` in an emulator. `examples/banks.bri` builds for the 128K and its clones, with up to 1024K:

    build/bright examples/banks.bri --target all

`examples/tunnel.bri` is for the ZX Evolution with the TS configuration: it keeps 192 pictures in 3 megabytes and shows 50 a second. `examples/rotozoom.bri` is for the ZX Spectrum Next: a picture that turns in 256 colours.

Two whole games, each with its own `README.md` and `build.sh`:

- `examples/Glim`: a puzzle platformer for the 48K
- `examples/Isometric`: an isometric game engine, compared with hand-written assembly. Its graphics are not included, `build.sh` downloads them

All options: `build/bright`

## VS Code

    cmake --build build --config Release --target vsix

This builds the compiler and packs it into an extension, `build/bright-VERSION-PLATFORM.vsix`. Install it with "Install from VSIX..." in the menu of the Extensions panel, or with `code --install-extension FILE`. It has projects, buttons to build, run, debug and clean, navigation, and local variables while debugging with DeZog: see `vscode/README.md`. It runs on the platform it was built on. `-DCMAKE_OSX_ARCHITECTURES=x86_64` makes one for Intel Macs.

The Windows version can also be built on Linux: see `cmake/mingw.cmake`.

To work on the extension itself, link it instead: `ln -s "$PWD/vscode" ~/.vscode/extensions/bazarkin.bright-dev`. Then it runs the compiler in `build/`.

## Source

| File | |
| --- | --- |
| `base` | names, registers, text, errors |
| `ast`, `parser` | types, and the tree of a program |
| `compiler` | declarations, constants, and the search for the cheapest registers |
| `checks` | errors and warnings about the whole program |
| `pictures` | sprites and fonts |
| `codegen`, `statements` | Z80 code for one function with given registers |
| `layout` | peephole, sharing code, placing everything in memory |
| `timing` | `exact` and `wait until`: measures the finished code and adds waiting |
| `z80asm` | the assembler |
| `output` | .asm, .map, .z80, .spg, .nex, .tap, .sna, .sld, .dbg, the report |

The search compiles each function thousands of times, so `codegen` has to stay fast: names, types and instructions exist once and are compared by address, and nodes of the tree are never freed one by one.

The same source gives the same program on every computer.

Tests: `tests/README.md`

## Releases

Set `version` in `vscode/package.json`, describe it at the top of `WHATSNEW.md`, commit, and push a tag with the same number: `git tag v0.1.1 && git push origin v0.1.1`. `.github/workflows/release.yml` builds and tests the Mac, Windows and Linux versions, checks that all make the same programs, and leaves a draft of the release on GitHub. The programs of the examples are part of it: `examples/pack.sh` builds them, and leaves out those that do not build.

## License

MIT, see `LICENSE`.
