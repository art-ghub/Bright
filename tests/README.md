Build the compiler first. The tests run `build/bright`, or the program that the variable `BRIGHT` names.

    pip install z80 zx
    python3 tests/features.py               # run from the project folder
    python3 tests/fuzz.py 0 200             # random programs against an interpreter
    python3 tests/fuzz.py 0 200 60 random   # the same with random registers, for 60 seconds
    TARGET=next python3 tests/fuzz.py 0 200 # for another machine than the 48K, also with locals.py
    python3 tests/locals.py 0 200           # what .dbg says about locals, at every statement; also with random

If `sjasmplus` is on the PATH, output is also compared with it byte for byte.
`zx` is needed only for the tests that use the real ROM.
`parser.py` serves only the interpreter in `fuzz.py`. `reduce.py` makes a failing program shorter.

The most thorough check of the compiler itself:

    cmake -B build/check -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_FLAGS="-O1 -fsanitize=address,undefined"
    cmake --build build/check
    ASAN_OPTIONS=detect_leaks=0 BRIGHT=build/check/bright python3 tests/features.py
