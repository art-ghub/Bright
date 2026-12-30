**VS Code extension**, with the compiler inside. In the Extensions panel choose `…` → "Install from VSIX…":

| | |
| --- | --- |
| Mac with Apple silicon | `bright-…-darwin-arm64.vsix` |
| Mac with Intel | `bright-…-darwin-x64.vsix` |
| Windows 10 and 11 | `bright-…-win32-x64.vsix` |
| Linux, 64-bit PC | `bright-…-linux-x64.vsix` |

**Only the compiler**, for the command line: `bright-…-macos.tar.gz` (Apple silicon and Intel), `bright-…-windows.zip` or `bright-…-linux.tar.gz` (64-bit PC, any distribution).

**Examples, ready to run:** `bright-…-examples.zip` has the games and demos as `.z80` and `.tap` files for an emulator.

The programs are not signed. If a Mac refuses to open the downloaded compiler, run `xattr -d com.apple.quarantine bright` once. On Windows choose "More info" → "Run anyway".
