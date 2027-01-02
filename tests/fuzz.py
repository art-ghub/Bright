"""Random programs: compiled code must leave the same globals as a direct interpreter."""

import random, sys, time, signal
import compiler
from emu import *
from parser import Parser

CMP = {"==", "!=", "<", ">", "<=", ">="}


class Ret(Exception):
    pass


class Brk(Exception):
    pass


class Cont(Exception):
    pass


W = {"u8": 8, "i8": 8, "u16": 16, "i16": 16}


def wrap(t, v):
    if t == "num":
        return v
    v &= (1 << W[t]) - 1
    return v - (1 << W[t]) if t[0] == "i" and v >> (W[t] - 1) else v


class Interp:
    def __init__(s, src):
        s.g = {}
        s.ty = {}
        s.fn = {}
        for d in Parser(src).module():
            if d.k == "Fn":
                s.fn[d.n] = d
            elif d.k == "Global":
                if d.ty[0] == "arr":
                    n = d.ty[1].v
                    s.g[d.n] = [x.v for x in d.init.xs] if d.init else [0] * n
                    s.ty[d.n] = d.ty[2]
                else:
                    s.g[d.n] = d.init.v if d.init else 0
                    s.ty[d.n] = d.ty
        s.call("main", [])

    def call(s, n, args):
        f = s.fn[n]
        env = [{p.n: [p.ty, wrap(p.ty, a)] for p, a in zip(f.ps, args)}]
        try:
            s.block(f.body, env)
        except Ret as r:
            return f.ret, wrap(f.ret, r.args[0]) if f.ret else None
        return None, None

    def find(s, n, env):
        for e in reversed(env):
            if n in e:
                return e[n]

    def ev(s, e, env):
        k = e.k
        if k == "Num":
            return "num", e.v
        if k == "Val":
            return e.t, e.v
        if k == "Name":
            v = s.find(e.n, env)
            return tuple(v) if v else (s.ty[e.n], s.g[e.n])
        if k == "Index":
            return s.ty[e.a.n], s.g[e.a.n][s.ev(e.i, env)[1]]
        if k == "Field":
            t, v = s.ev(e.a, env)
            return "u8", v >> (8 if e.f == "hi" else 0) & 255
        if k == "Un":
            t, v = s.ev(e.a, env)
            if e.op == "!":
                return "u8", int(not v)
            if e.op == "-":
                t = {"u8": "i8"}.get(t, t)
                return t, wrap(t, -v)
            return t, wrap(t, ~v)
        if k == "Call":
            if e.f in W:
                t, v = s.ev(e.args[0], env)
                return e.f, wrap(e.f, v)
            return s.call(e.f, [s.ev(a, env)[1] for a in e.args])
        o = e.op
        ta, a = s.ev(e.a, env)
        if o == "&&":
            return "u8", int(bool(a) and bool(s.ev(e.b, env)[1]))
        if o == "||":
            return "u8", int(bool(a) or bool(s.ev(e.b, env)[1]))
        tb, b = s.ev(e.b, env)
        if o in CMP:
            return "u8", int({"==": a == b, "!=": a != b, "<": a < b, ">": a > b, "<=": a <= b, ">=": a >= b}[o])
        if o in ("<<", ">>"):
            t = ta
        elif "num" in (ta, tb):
            x, c = (tb, a) if ta == "num" else (ta, b)
            t = x if x == "num" or W[x] == 16 or -128 <= c <= 255 else "u16"
        elif W[ta] == 16 or W[tb] == 16:
            t = ta if W[ta] == 16 else tb
        else:
            t = ta
        v = {
            "+": lambda: a + b,
            "-": lambda: a - b,
            "*": lambda: a * b,
            "/": lambda: a // b,
            "%": lambda: a % b,
            "&": lambda: a & b,
            "|": lambda: a | b,
            "^": lambda: a ^ b,
            "<<": lambda: a << b,
            ">>": lambda: a >> b,
        }[o]()
        return t, wrap(t, v)

    def block(s, ss, env):
        env = env + [{}]
        for x in ss:
            s.st(x, env)

    def st(s, x, env):
        k = x.k
        if k == "Var":
            t, v = s.ev(x.e, env)
            t = x.ty or t
            env[-1][x.n] = [t, wrap(t, v)]
        elif k == "Assign":
            l = x.l
            if l.k == "Name":
                c = s.find(l.n, env)
                t = c[0] if c else s.ty[l.n]
            elif l.k == "Index":
                t = s.ty[l.a.n]
            if l.k == "Field":
                c = s.find(l.a.n, env)
                t0 = c[0] if c else s.ty[l.a.n]
                old = c[1] if c else s.g[l.a.n]
                t = "u8"
            r = N_("Bin", x.line, op=x.op, a=l, b=x.r) if x.op else x.r
            if x.op:
                rt, rv = s.ev(x.r, env)
                r = N_("Bin", x.line, op=x.op, a=l, b=N_("Val", 0, t=rt, v=rv))
            v = wrap(t, s.ev(r, env)[1])
            if l.k == "Index":
                s.g[l.a.n][s.ev(l.i, env)[1]] = v
                return
            if l.k == "Field":
                old = c[1] if c else s.g[l.a.n]
                v = wrap(t0, old & 0xFF00 | v if l.f == "lo" else old & 255 | v << 8)
                n = l.a.n
            else:
                n = l.n
            if c:
                c[1] = v
            else:
                s.g[n] = v
        elif k == "If":
            b = x.t if s.ev(x.c, env)[1] else x.f
            if b:
                s.block(b, env)
        elif k == "Repeat":
            n = s.ev(x.n, env)[1] or 256
            for i in range(n, 0, -1):
                try:
                    s.block(x.body, env + [{x.v: ["u8", i & 255]}] if x.v else env)
                except Brk:
                    break
                except Cont:
                    pass
        elif k == "For":
            i = s.ev(x.a, env)[1] - (x.step.v if x.step else 1)
            while True:
                i += x.step.v if x.step else 1
                if i >= s.ev(x.b, env)[1]:
                    break
                try:
                    s.block(x.body, env + [{x.v: ["u8", i]}])
                except Brk:
                    break
                except Cont:
                    pass
        elif k == "Return":
            raise Ret(s.ev(x.e, env)[1] if x.e else None)
        elif k == "Break":
            raise Brk
        elif k == "Continue":
            raise Cont
        elif k == "Expr":
            s.ev(x.e, env)
        else:
            raise Exception(k)


from parser import N as N_

R = random


PIN = False


class Gen:
    def __init__(s):
        s.vars = []
        s.n = 0
        s.fns = []
        s.ro = set()

    def pick(s, w8, signed=False):
        c = [v for v in s.vars if (v[1] in ("u8", "i8")) == w8 and (v[1][0] == "i") == signed]
        return R.choice(c)[0] if c else None

    def e8(s, d, calls=True):
        r = R.random()
        if d <= 0 or r < 0.25:
            v = s.pick(True)
            if v and R.random() < 0.75:
                return v
            if R.random() < 0.3 and (w := s.pick(False)):
                return w + R.choice([".lo", ".hi"])
            return str(R.choice([0, 1, 2, 3, 7, 8, 15, 31, 127, 128, 254, 255, R.randrange(256)]))
        if r < 0.62:
            return f'({s.e8(d-1)} {R.choice("+-&|^+-")} {s.e8(d-1)})'
        if r < 0.68:
            return f'({s.v8(d-1)} {R.choice(["<<",">>"])} {R.randrange(8)})'
        if r < 0.72:
            return f"({s.v8(d-1)} * {R.randrange(1,20)})"
        if r < 0.75:
            return f'({s.v8(d-1)} {R.choice("/%")} {R.choice([1,2,4,8,16,64,128])})'
        if r < 0.82:
            return f"ga[{s.v8(d-1)} & 7]"
        if r < 0.85:
            return f"gb[{s.v8(d-1)}]"
        if r < 0.88:
            return f"u8({s.e16(d-1)})"
        if r < 0.91:
            return f"~{s.v8(d-1)}"
        if r < 0.95:
            return f"({s.cond(d-1)})"
        fs = [f for f in s.fns if f[1] == "u8"]
        return s.callf(R.choice(fs), d) if fs and calls else s.e8(d - 1)

    def v8(s, d):
        return s.pick(True) or "g0"

    def callf(s, f, d):
        return f'{f[0]}({", ".join(s.e8(d-1) if t == "u8" else s.e16(d-1) for t in f[2])})'

    def e16(s, d):
        r = R.random()
        if d <= 0 or r < 0.25:
            v = s.pick(False)
            return v if v and R.random() < 0.8 else f"u16({s.e8(0)})"
        if r < 0.55:
            return f'({s.e16(d-1)} {R.choice("+-&|^+-")} {R.choice([s.e16, s.e8])(d-1)})'
        if r < 0.65:
            return f'({s.e16(d-1)} {R.choice(["+","-","&","|","^"])} {R.randrange(65536)})'
        if r < 0.73:
            return f'({s.pick(False) or "h0"} {R.choice(["<<",">>"])} {R.randrange(16)})'
        if r < 0.78:
            return f'({s.pick(False) or "h0"} * {R.randrange(1,40)})'
        if r < 0.86:
            return f"gw[{s.v8(d-1)} & 7]"
        if r < 0.9:
            return f"u16({s.e8(d-1)})"
        fs = [f for f in s.fns if f[1] == "u16"]
        return s.callf(R.choice(fs), d) if fs else s.e16(d - 1)

    def i8(s):
        return R.choice(["s0", "s1", str(R.randrange(-128, 128)), "i8(g0)", "i8(g1)"])

    def cond(s, d):
        r = R.random()
        c = R.choice(["==", "!=", "<", ">", "<=", ">="])
        if r < 0.4:
            return f"{s.v8(d)} {c} {s.e8(d-1)}"
        if r < 0.55:
            return f'{s.pick(False) or "h0"} {c} {s.e16(d-1)}'
        if r < 0.62:
            return f'{s.pick(False) or "h0"} {c} {R.choice([0,1,255,256,65535,R.randrange(65536)])}'
        if r < 0.75:
            return f'{R.choice(["s0","s1"])} {c} {s.i8()}'
        if r < 0.8:
            return f'{s.v8(d)} & {1 << R.randrange(8)} {R.choice(["==","!="])} 0'
        if r < 0.85:
            return f"!({s.cond(d-1)})"
        if r < 0.95:
            return f'({s.cond(d-1)}) {R.choice(["&&","||"])} ({s.cond(d-1)})'
        return s.v8(d)

    def stmts(s, n, ind, loop, fn):
        out = []
        keep = list(s.vars)
        for _ in range(n):
            r = R.random()
            p = "  " * ind
            if r < 0.22 and len(s.vars) < 16:
                s.n += 1
                t = R.choice(["u8", "u8", "u16"])
                e = s.e8(2) if t == "u8" else s.e16(2)
                pin = ""
                if PIN and R.random() < 0.2:  # force some locals into the less usual places
                    pin = " in " + R.choice(
                        ["shadow b", "shadow e", "ixl", "ixh", "iyl", "mem"]
                        if t == "u8"
                        else ["shadow hl", "shadow de", "bc"]
                    )
                out.append(f"{p}var v{s.n}: {t}{pin} = {e}")
                s.vars.append((f"v{s.n}", t))
            elif r < 0.62:
                t = R.choice(["u8", "u8", "u16", "a", "w", "s", "f"])
                o = R.choice(["=", "=", "+=", "-=", "^=", "|=", "&="])
                if t == "a":
                    out.append(f"{p}ga[{s.v8(1)} & 7] {o} {s.e8(2)}")
                elif t == "w":
                    out.append(f"{p}gw[{s.v8(1)} & 7] {o} {R.choice([s.e16(2), str(R.randrange(65536))])}")
                elif t == "s":
                    out.append(f'{p}{R.choice(["s0","s1"])} {R.choice(["=","+=","-="])} {s.i8()}')
                elif t == "f":
                    out.append(
                        f'{p}{R.choice([v[0] for v in s.vars if v[1]=="u16"])}.{R.choice(["lo","hi"])} {o} {s.e8(1)}'
                    )
                else:
                    v = R.choice([v[0] for v in s.vars if v[1] == t and v[0] not in s.ro])
                    if R.random() < 0.2:
                        out.append(f'{p}{v} {R.choice(["<<=",">>="])} {R.randrange(1,8)}')
                    elif R.random() < 0.2:
                        out.append(f'{p}{v} {R.choice(["+=","-="])} {R.randrange(1,4)}')
                    else:
                        out.append(f'{p}{v} {o} {s.e8(3) if t == "u8" else s.e16(3)}')
            elif r < 0.8:
                out.append(f"{p}if {s.cond(2)} {{")
                out += s.stmts(R.randrange(1, 4), ind + 1, loop, fn)
                if R.random() < 0.5:
                    out.append(p + "} else {")
                    out += s.stmts(R.randrange(1, 3), ind + 1, loop, fn)
                out.append(p + "}")
            elif r < 0.92 and loop < 2:
                s.n += 1
                v = f"i{s.n}"
                s.ro.add(v)
                h = R.choice(
                    [
                        f"repeat {R.randrange(1,7)}",
                        f"repeat {R.randrange(1,7)} as {v}",
                        f"for {v} in {R.randrange(4)}..{R.randrange(5,9)}",
                        f"for {v} in 0..{s.v8(1)} & 7",
                        f"for {v} in 250..256",
                        f"for {v} in 1..9 step 3",
                        f"repeat {s.v8(0)} & 3 | 1",
                    ]
                )
                out.append(f"{p}{h} {{")
                kv = list(s.vars)
                if v in h:
                    s.vars.append((v, "u8"))
                out += s.stmts(R.randrange(1, 4), ind + 1, loop + 1, fn)
                s.vars = kv
                out.append(p + "}")
            elif loop and r < 0.95:
                out.append(f'{p}if {s.cond(1)} {{ {R.choice(["break","continue"])} }}')
            elif s.fns and r < 0.99:
                f = R.choice(s.fns)
                v = R.choice([v[0] for v in s.vars if v[1] == f[1] and v[0] not in s.ro])
                out.append(f"{p}{v} = {s.callf(f, 1)}")
        s.vars = keep
        return out or ["  " * ind + "g0 += 1"]

    def prog(s):
        gl = [("g0", "u8"), ("g1", "u8"), ("h0", "u16"), ("h1", "u16")]
        o = [f'var {n}: {t} = {R.randrange(256 if t == "u8" else 65536)}' for n, t in gl]
        o += [f"var s{i}: i8 = {R.randrange(128)}" for i in (0, 1)]
        o += [
            f'var ga: u8[8] = [{", ".join(str(R.randrange(256)) for _ in range(8))}]',
            f'var gw: u16[8] = [{", ".join(str(R.randrange(65536)) for _ in range(8))}]',
            f'table gb: u8[256] aligned = [{", ".join(str(R.randrange(256)) for _ in range(256))}]',
        ]
        for i in range(R.randrange(3)):
            ps = [(f"p{i}{j}", R.choice(["u8", "u16"])) for j in range(R.randrange(1, 4))]
            rt = R.choice(["u8", "u16"])
            s.vars = gl + ps
            o += (
                [f'{R.choice(["", "", "inline "])}fn f{i}({", ".join(f"{a}: {b}" for a, b in ps)}) -> {rt} {{']
                + s.stmts(R.randrange(0, 4), 1, 0, True)
                + [f'  return {s.e8(2) if rt == "u8" else s.e16(2)}', "}"]
            )
            s.fns.append((f"f{i}", rt, [b for _, b in ps]))
        s.vars = list(gl)
        return "\n".join(o + ["fn main() {"] + s.stmts(R.randrange(3, 8), 1, 0, False) + ["}"]) + "\n"


# for another machine than the 48K: TARGET=next python3 tests/fuzz.py ...
TARGET = f"target {os.environ['TARGET']}\n" if os.environ.get("TARGET") else ""


def one(seed):
    global PIN
    R.seed(seed)
    # two thirds of the programs run with a live interrupt, which also makes iy available
    irq = seed % 3 != 0
    PIN = seed % 3 == 2
    src = Gen().prog()
    if irq:
        src = (
            "var ticks: u8 = 0\nvar noise: u16 = 1\ninterrupt fn tick() { ticks += 1\n noise = noise * 5 + ticks }\n"
            + src
        )
    src = TARGET + src
    try:
        c = Compiler(src, f"{seed}.bri")
        c.compile()
    except CompileError as e:
        if any(
            x in e.msg
            for x in (
                "would be overwritten",
                "cannot encode",
                "needs the stack",
                "cannot meet",
                "register",
                "use .lo",
                "does not fit",
                "never negative",
                "out of range for",
                "range is empty",
                "hl",
                "operand",
                "unreachable",
            )
        ):
            return (
                "skip:"
                + e.msg[:34]
                + (
                    f" [{seed}: {src.split(chr(10))[e.line-1].strip()}]"
                    if "no register" in e.msg and R.random() < 0.1
                    else ""
                )
            )
        print(e.line, e.msg, src.split(chr(10))[e.line - 1], "| seed", seed)
        return "FAIL"
    if seed % 20 == 0 and SJ:
        compare(c)
    ref = Interp(src)
    e = Emu(c, irq=irq)
    used = e.run(400, c.syms["finished"])
    if used is None:
        print(src)
        raise Exception(f"seed {seed}: did not finish")
    bad = (
        []
        if used <= c.main.w + 60 + (4000 if TARGET else 0) + (5700 + (e.frames + 1) * (c.irq.w + 30) if irq else 0)
        else [("bound", used, c.main.w)]
    )
    for n, t in ref.ty.items():
        if n in ("gb", "ticks", "noise"):
            continue
        a = c.syms.get("_" + n)
        if a is None:
            continue
        w = W[t] // 8
        v = ref.g[n]
        for i, x in enumerate(v if isinstance(v, list) else [v]):
            got = int.from_bytes(e.m.memory[a + i * w : a + i * w + w], "little")
            if got != x & (1 << W[t]) - 1:
                bad.append((n, i, "got", got, "want", x & (1 << W[t]) - 1))
    if e.m.sp != c.stack:
        bad.append(("sp", hex(e.m.sp)))
    if bad:
        open(f"/tmp/f{seed}.bri", "w").write(src)
        print(src if len(src) < 2500 else "")
        print("SEED", seed, bad)
        return "FAIL"
    return "ok"


if __name__ == "__main__":
    if "random" in sys.argv:  # any registers that work, however bad, instead of the best: reaches more of the code generator
        sys.argv.remove("random")
        compiler.EXTRA = ["--random", "1"]
    a, b = int(sys.argv[1]), int(sys.argv[2])
    from collections import Counter

    n = Counter()
    t = time.time()
    lim = float(sys.argv[3]) if len(sys.argv) > 3 else 1e9
    for i in range(a, b):
        r = one(i)
        n[r] += 1
        if r == "FAIL" and n[r] >= 2:
            break
        if time.time() - t > lim:
            break
    print(dict(n), f"{time.time()-t:.0f}s")
