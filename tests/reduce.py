import sys, fuzz, io, contextlib
from emu import *


def bad(src):
    try:
        c = Compiler(src)
        c.compile()
        ref = fuzz.Interp(src)
        e = Emu(c, irq=False)
        if e.run(200, c.syms["finished"]) is None:
            return False
    except Exception:
        return False
    for n, t in ref.ty.items():
        a = c.syms.get("_" + n)
        if a is None or n == "gb":
            continue
        w = fuzz.W[t] // 8
        v = ref.g[n]
        for i, x in enumerate(v if isinstance(v, list) else [v]):
            if int.from_bytes(e.m.memory[a + i * w : a + i * w + w], "little") != x & (1 << fuzz.W[t]) - 1:
                return True
    return False


L = open(sys.argv[1]).read().split("\n")
assert bad("\n".join(L))
ch = True
while ch:
    ch = False
    for n in (12, 8, 6, 5, 4, 3, 2, 1):
        i = 0
        while i < len(L):
            M = L[:i] + L[i + n :]
            if bad("\n".join(M)):
                L = M
                ch = True
            else:
                i += 1
print("\n".join(l for l in L if not l.startswith("table")))
