"""Random programs: at every statement, the locals that the .dbg file describes must have the values they have in a
direct interpreter. python3 tests/locals.py [random] 0 1000"""

import os, json, re
import compiler, fuzz
from fuzz import *


class Trace(Interp):
    """Notes the locals at the beginning of each statement."""

    def __init__(s, src):
        s.seen = []
        super().__init__(src)

    def st(s, x, env):
        now = {}
        for e in env:
            now.update({n: tuple(v) for n, v in e.items()})
        s.seen.append((x.line, now))
        super().st(x, env)


class Debugger:
    """What the editor does with the .dbg file."""

    def __init__(s, c):
        s.d = d = json.loads(c.dbg())
        s.at = {}
        for page, a, scope, exact in d["ranges"]:
            s.at[a] = scope, exact  # the last one wins
        s.swapped = {a for _, b, e in d["exx"] for a in range(b, e + 1)}

    def value(s, m, t, p):
        if p is None or isinstance(p, int):
            return p
        n = 1 if t in ("u8", "i8") else 2
        if isinstance(p, dict):
            v = int.from_bytes(m.memory[p["at"] : p["at"] + n], "little")
        else:
            other = p.endswith("'") != (m.pc in s.swapped and p[:2] not in ("ix", "iy", "a"))
            v = getattr(m, ("alt_" if other else "") + p.rstrip("'"))
        return wrap(t, v)


def stops(c, d):
    """Where a statement begins with an instruction of its own: address -> its line."""
    code = {}
    for l in c.sld().splitlines():
        r = l.split("|")
        if len(r) > 6 and r[6] == "T" and not r[0].endswith("prelude.bri"):
            code[int(r[5])] = int(r[1])
    last = {a: (scope, exact) for _, a, scope, exact in d["ranges"]}
    return {
        a: code[a] for a, (scope, exact) in last.items() if exact and a in code and d["scopes"][scope]["fn"] != "tick"
    }


# for another machine than the 48K: TARGET=next python3 tests/locals.py ...
TARGET = f"target {os.environ['TARGET']}\n" if os.environ.get("TARGET") else ""


def one(seed, n):
    R.seed(seed)
    irq = seed % 3 != 0
    src = re.sub(r"\{ (break|continue) \}", r"{\n\1\n}", Gen().prog())  # one statement in a line
    if irq:
        src = "var ticks: u8 = 0\ninterrupt fn tick() { ticks += 1 }\n" + src
    src = TARGET + src
    try:
        c = Compiler(src, f"{seed}.bri")
        c.compile()
    except CompileError:
        n["skip"] += 1
        return True
    ref = Trace(src)
    dbg = Debugger(c)
    e = Emu(c, irq=irq)
    m = e.m
    where = stops(c, dbg.d)
    end = c.syms["finished"]
    for a in where:
        m.set_breakpoint(a)
    m.set_breakpoint(end)
    i = frames = 0
    handled = False
    m.ticks_to_stop = 69888
    while True:
        if handled and m.pc in where:  # past the breakpoint with one instruction
            if not (e.next and e.z80n()):
                left, at = m.ticks_to_stop, m.pc
                m.clear_breakpoint(at)
                m.ticks_to_stop = 1
                m.run()
                m.set_breakpoint(at)
                used = 1 - m.ticks_to_stop if m.ticks_to_stop <= 1 else 1 + (1 << 32) - m.ticks_to_stop
                m.ticks_to_stop = max(1, left - (used if 0 < used < 40 else 10))
        m.run()
        handled = False
        if m.ticks_to_stop == 0 or m.ticks_to_stop > 69888:
            m.ticks_to_stop = 69888
            frames += 1
            assert frames < 400, seed
            if irq:
                m.on_handle_active_int()
            continue
        if m.pc == end:
            break
        if m.pc not in where:
            if e.next:
                e.z80n()
            continue
        handled = True
        line = where[m.pc]
        j = next((j for j in range(i, len(ref.seen)) if ref.seen[j][0] == line), None)
        scope = dbg.d["scopes"][dbg.at[m.pc][0]]
        got = {x: dbg.value(m, t, p) for x, t, p in scope["locals"]}
        bad = None
        if j is None:
            bad = "the interpreter does not come here"
        else:
            i = j + 1
            want = {x: v[1] for x, v in ref.seen[j][1].items()}
            if set(want) != set(got):
                bad = f"names {set(want) ^ set(got)}"
            else:
                bad = [(x, "got", got[x], "want", want[x]) for x in got if got[x] is not None and got[x] != want[x]]
            n["values"] += sum(v is not None for v in got.values())
            n["gone"] += sum(v is None for v in got.values())
            n["stops"] += 1
        if bad:
            open("/tmp/bad.bri", "w").write(src)
            print(f"SEED {seed} line {line}: {src.splitlines()[line - 1].strip()} at {m.pc:#x}", bad, scope)
            return False
    n["ok"] += 1
    return True


if __name__ == "__main__":
    from collections import Counter

    if "random" in sys.argv:
        sys.argv.remove("random")
        compiler.EXTRA = ["--random", "1"]
    n = Counter()
    for seed in range(int(sys.argv[1]), int(sys.argv[2])):
        if not one(seed, n):
            n["FAIL"] += 1
            if n["FAIL"] > 1:
                break
    print(dict(n))
    sys.exit(n["FAIL"] > 0)
