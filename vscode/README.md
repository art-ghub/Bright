# Bright for VS Code

[Bright](LANGUAGE.md) is a small language for the ZX Spectrum that compiles to the Z80 code you would have written by hand. The compiler is part of this extension.

**Start:** run `Bright: New Project...` from the command palette. It asks for a machine, a name and a folder, and makes a small program that runs.

The buttons are at the top right of a `.bri` file, and in the command palette under `Bright`:

| | |
| --- | --- |
| Build | Saves and compiles. Errors show up in the source. |
| Run in Emulator | Builds, then opens the `.z80` in the program your system opens such files with, or in the one `bright.emulator` names. |
| Debug with DeZog | Builds, then debugs in an emulator that speaks DZRP. The button is there when [DeZog](https://marketplace.visualstudio.com/items?itemName=maziac.dezog) is installed. |
| Clean | Removes what the compiler wrote. |

They work from any file of a program: the main one is found by its `fn main()` and its imports, or named by `bright.main`. The machine is in the status bar; click it to choose another one from the `target` and `ram` lines.

There is also go to definition, references, rename, completion, an outline, and the values of local variables while debugging. `LANGUAGE.md`, "Debugging in VS Code", has the details.

| Setting | |
| --- | --- |
| `bright.main` | the main file of the project |
| `bright.args` | more options of the compiler, such as `["--small"]` |
| `bright.emulator` | the program that Run opens, by name or path |
| `bright.port` | the port of the debugger in the emulator, 14000 unless set |
| `bright.compiler` | another compiler |
