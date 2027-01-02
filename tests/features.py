"""Feature tests: rendering, interrupts, paging, budgets, diagnostics, output files."""

import json
from emu import *
from compiler import BRIGHT, scr_addr, cell_addr, attr_addr
import random
import re


def go(src, frames=60, irq=True, **kw):
    c = build(src)
    e = Emu(c, irq=irq)
    t = e.run(frames, c.syms["finished"])
    assert t is not None, "did not finish"
    assert e.m.sp == c.stack, "stack imbalance"
    e.t = t
    return e


def err(src, *want):
    try:
        Compiler(src).compile()
    except CompileError as x:
        for w in want:
            assert w in x.msg, (w, x.msg)
        print("   ", x.line, x.msg)
        return
    raise AssertionError("expected an error: " + want[0])


T = []
test = T.append


@test
def screen_addresses():
    for sig, f, xs, ys in (("scr", scr_addr, 256, 192), ("cell", cell_addr, 32, 24), ("attr", attr_addr, 32, 24)):
        src = f"var out: u16[4]\nvar x: u8 = 0\nvar y: u8 = 0\nfn main() {{ out[0] = {sig}(x, y)\n out[1] = {sig}(x, 17)\n out[2] = {sig}(21, y)\n var p in bc = {sig}(x, y)\n out[3] = p }}"
        c = build(src)
        for _ in range(60):
            x, y = random.randrange(xs), random.randrange(ys)
            e = Emu(c, irq=False)
            e.m.memory[c.syms["_x"]] = x
            e.m.memory[c.syms["_y"]] = y
            e.run(2, c.syms["finished"])
            got = [
                int.from_bytes(e.m.memory[c.syms["_out"] + i * 2 : c.syms["_out"] + i * 2 + 2], "little")
                for i in range(4)
            ]
            assert got == [f(x, y), f(x, 17), f(21, y), f(x, y)], (sig, x, y, got)


@test
def down_walks_the_screen():
    e = go("var a: u16[192]\nfn main() { var p = scr(40, 0)\n for i in 0..192 { a[i] = p\n down p } }")
    b = e.peek(e.c.syms["_a"], 384)
    assert all(b[i * 2] | b[i * 2 + 1] << 8 == scr_addr(40, i) for i in range(192))


@test
def sprites_every_mode_and_shift():
    art = ["#.o#..##", ".oo#.#.#", "########", "oooooooo", "#......#"]
    plain = [r.replace("o", ".") for r in art]
    for mode in ("set", "or", "xor", "mask", "erase"):
        for sh in (1, 2, 4, 8):
            m = mode == "mask"
            rows = art if m else plain
            src = (
                f'var x: u8 = 0\nvar y: u8 = 0\nsprite s 8 by 5 {"masked" if m else ""} shifts {sh} {{\n'
                + "\n".join(f'"{r}"' for r in rows)
                + "\n}\nfn main() { fill($4000, 6144, $A5)\n draw s at x, y "
                + mode
                + " }"
            )
            c = build(src, check=sh == 8)
            for _ in range(3):
                x, y = random.randrange(0, 240), random.randrange(0, 187)
                e = Emu(c, irq=False)
                e.m.memory[c.syms["_x"]] = x
                e.m.memory[c.syms["_y"]] = y
                e.run(10, c.syms["finished"])
                qx = (x & ~7) + (x & 7) // (8 // sh) * (8 // sh)
                W = 1 + (sh > 1)
                for j in range(5):
                    for i in range(W * 8):
                        px = (x & ~7) + i
                        bg = 0xA5 >> (7 - (px & 7)) & 1
                        k = px - qx
                        ch = rows[j][k] if 0 <= k < 8 else "."
                        ink = ch == "#"
                        want = {
                            "set": ink,
                            "or": bg | ink,
                            "xor": bg ^ ink,
                            "mask": 1 if ink else 0 if ch == "o" else bg,
                            "erase": 0,
                        }[mode]
                        got = e.peek(scr_addr(px & 255, y + j)) >> (7 - (px & 7)) & 1
                        assert got == want, (mode, sh, x, y, i, j)


@test
def pointers_structs_tables():
    e = go("""struct P { a: u8, w: u16, b: i8 }
var ps: P[5]
var dst: u8[16]
var tot: u16 = 0
var last: u16 = 0
var n: u16 = 0
var ws: u16[4] = [1, 2, 3, 4]
table src: u8[_] = "HELLO"
table sq: u16[200] split = |i| i * i
table ptrs: u8*[2] = [&src, &dst]
fn main() {
  var i: u8 = 0
  for p in ps { p.a = i; p.w = u16(i) * 1000 + 7; p.b = -i; i += 1 }
  ps[3].w += 500
  ps[i - 1].w -= 3
  for p in ps { tot += p.w; if p.b < -1 { n += 1 } }
  var d: u8* = ptrs[1]
  var s: u8* = ptrs[0]
  while *s != 0 { *d++ = *s++ + 1 }
  copy(&dst + 6, &dst, 5)
  last = sq[150]
  var q: u16* = &ws
  *q++ = 700
  *q += 40
  var r: u16 = *q++
  *q = r + 1
}""")
    s = e.c.syms
    w = lambda a: e.peek(a) | e.peek(a + 1) << 8
    assert e.var("tot", 2) == sum(i * 1000 + 7 for i in range(5)) + 497 and e.var("n", 2) == 3
    assert bytes(e.peek(s["_dst"], 11)) == b"IFMMP\0IFMMP" and e.var("last", 2) == 22500
    assert [w(s["_ws"] + i * 2) for i in range(4)] == [700, 42, 43, 4]


@test
def print_mul_rnd_cls():
    src = "var a: u16[4]\nfn main() { cls(ink(RED) | paper(YELLOW))\n a[0] = mul(200, 251)\n a[1] = mul(7, 0)\n print 65535 at 3, 5\n print u16(1042) at 0, 20\n repeat 3 { a[2] = rnd() } }"
    e = go(src)
    w = lambda i: e.peek(e.c.syms["_a"] + i * 2) | e.peek(e.c.syms["_a"] + i * 2 + 1) << 8
    assert w(0) == 50200 and w(1) == 0 and set(e.peek(0x5800, 768)) == {0x32}
    g = lambda ch: [e.peek(0x3C00 + ord(ch) * 8 + i) for i in range(8)]
    for txt, c, r in (("65535", 3, 5), ("01042", 0, 20)):
        for i, ch in enumerate(txt):
            assert [e.peek(cell_addr(c + i, r) + 256 * k) for k in range(8)] == g(ch)


@test
def stack_blit_and_pop():
    e = go(
        "var src: u8[8] = [1,2,3,4,5,6,7,8]\nvar out: u16[4]\nfn main() { var d: u16* in hl = &out\n stack &src { repeat 4 { var w in de = pop()\n *d++ = w } } }"
    )
    assert bytes(e.peek(e.c.syms["_out"], 8)) == bytes(range(1, 9))


@test
def interrupts_do_not_disturb_main():
    src = """var t: u16 = 0
var sum: u16 = 0
var busy: u8[64]
fn churn(k: u8) -> u8 { var a: u8 = k\n repeat 5 { a = a * 3 + 1 }\n return a }
interrupt fn tick() { t += 1\n busy[t.lo & 63] = churn(t.lo) }
fn main() { repeat 4000 { sum += churn(7) } }"""
    e = go(src, 400)
    a = 7
    for _ in range(5):
        a = a * 3 + 1 & 255
    assert e.var("sum", 2) == a * 4000 & 65535 and abs(e.var("t", 2) - e.frames) <= 1 and e.frames > 5


@test
def critical_sections_specialise():
    # flush() masks interrupts itself; called from inside critical it must not re-enable them
    src = "var t: u8 = 0\nvar q: u8 = 0\ninterrupt fn f() { t += 1 }\nfn flush() { critical { q += 1 } }\nfn main() { flush()\n critical { flush()\n t += 1 } }"
    c = build(src)
    a = c.asm()
    body = a[a.index("_flush_crit:") :]
    body = body[: body.index("ret")]
    assert "ei" not in body and "di" not in body
    Emu(c).run(3)


@test
def paging_restores_banks():
    src = """target 128
var log: u8[6]
var hits: u16 = 0
var bad: u16 = 0
bank 1 { table a: u8[4] = [11,12,13,14]\nfn geta(i: u8) -> u8 { return a[i & 3] } }
bank 3 { table b: u8[4] = [21,22,23,24] }
bank 4 { table c: u8[4] = [31,32,33,34] }
bank 0 { table z: u8[2] = [5,6] }
fn pick(i: u8) -> u8 { var r: u8 = 0\n with bank 3 { r = b[i] }\n return r }
interrupt fn isr() { with bank 4 { if c[2] != 33 { bad += 1 }\n hits += 1 } }
fn main() {
  log[0] = z[1]
  with bank 1 { log[1] = geta(2)\n log[2] = pick(1)\n log[3] = a[3] }
  log[4] = z[0]
  log[5] = pick(3)
  repeat 3000 { with bank 1 { if geta(1) != 12 { critical { bad += 1 } }\n if pick(2) != 23 { critical { bad += 1 } }\n if a[0] != 11 { critical { bad += 1 } } } }
}"""
    e = go(src, 200)
    assert list(e.peek(e.c.syms["_log"], 6)) == [6, 13, 22, 14, 5, 24]
    assert e.var("bad", 2) == 0 and e.var("hits", 2) > 5 and e.port7 == 0x10


@test
def flip_from_interrupt_is_race_free():
    src = """target 128
var bad: u8 = 0
var n: u8 = 0
bank 3 { table b: u8[1] = [77] }
interrupt fn isr() { flip\n n += 1 }
fn main() { repeat 6000 { with bank 3 { if b[0] != 77 { bad = 1 } } } }"""
    e = go(src, 200)
    assert e.var("bad") == 0 and e.var("n") > 3 and (e.port7 >> 3 & 1) == e.var("n") & 1, (e.port7, e.var("n"))


@test
def inline_asm():
    e = go(
        "var r: u8 = 0\nvar g: u8 = 9\nfn main() { var k: u8 = 5\n var m: u8 = 3\n asm { ld a,{k}\n again: add a,{m} ; comment\n dec {m}\n jr nz,again\n ld ({r}),a }\n g = k }"
    )
    assert e.var("r") == 11 and e.var("g") == 5


@test
def signed_words():
    src = "var a: i16 = 0\nvar b: i16 = 0\nvar o: u8[6]\nfn main() { o[0] = a < b\n o[1] = a >= b\n o[2] = a > b\n o[3] = a < 0\n o[4] = a > -300\n o[5] = a <= 1000 }"
    c = build(src)
    vals = [0, 1, -1, -300, -299, 1000, 1001, 32767, -32768, 12345, -12345]
    for a in vals:
        for b in vals:
            e = Emu(c, irq=False)
            for n, v in (("_a", a), ("_b", b)):
                e.m.memory[c.syms[n]] = v & 255
                e.m.memory[c.syms[n] + 1] = v >> 8 & 255
            e.run(2, c.syms["finished"])
            assert list(e.peek(c.syms["_o"], 6)) == [
                int(x) for x in (a < b, a >= b, a > b, a < 0, a > -300, a <= 1000)
            ], (a, b, list(e.peek(c.syms["_o"], 6)))


@test
def keyboard():
    c = build("var o: u8[3]\nfn main() { o[0] = key(Q)\n if key(SPACE) && !key(5) { o[1] = 1 }\n o[2] = key(5) }")
    e = Emu(c)
    e.keys = {(0xFB, 0), (0x7F, 0)}
    e.run(3)
    assert list(e.peek(c.syms["_o"], 3)) == [1, 1, 0]


@test
def match_table_and_chain():
    for n in (3, 12):
        cs = "\n".join(f"    {i*2+1}, {i*2+40} {{ return {i+100} }}" for i in range(n))
        src = f"var i: u8 = 0\nvar o: u8[80]\nfn pick(k: u8) -> u8 {{ match k {{\n{cs}\n else {{ return 7 }} }} }}\nfn main() {{ for j in 0..80 {{ o[j] = pick(j) }} }}"
        src2 = src.replace(", " + "{", "{")
        e = go(src)
        want = {}
        for i in range(n):
            want[i * 2 + 1] = want[i * 2 + 40] = i + 100
        assert list(e.peek(e.c.syms["_o"], 80)) == [want.get(j, 7) for j in range(80)], n
    e = go(
        "var o: u8[16]\nfn main() { for j in 0..16 { match j {\n"
        + "\n".join(f"{i+2} {{ o[j] = {i+50}\n if j == 6 {{ continue }} }}" for i in range(10))
        + "\n}\n o[j] += 1 } }"
    )
    assert list(e.peek(e.c.syms["_o"], 16)) == [(j + 48 if 2 <= j < 12 else 0) + (j != 6) for j in range(16)]


@test
def buffer_drawing_and_mirrors():
    art = ["###.....", "#oo.....", ".o.#...."]
    tot = 0
    src = (
        "var work: u8[6144] at $6000\nvar x: u8 = 0\nvar y: u8 = 0\nvar f: u8 = 0\nsprite s 8 by 3 masked mirrored shifts 4 {\n"
        + "\n".join(f'"{r}"' for r in art)
        + "\n}\nfn main() { fill(&work, 6144, $A5)\n draw s[f] at x, y mask to work }"
    )
    c = build(src)
    for _ in range(20):
        x, y, f = random.randrange(0, 120) * 2, random.randrange(0, 189), random.randrange(2)
        e = Emu(c, irq=False)
        for n, v in (("x", x), ("y", y), ("f", f)):
            e.m.memory[c.syms["_" + n]] = v
        e.run(10, c.syms["finished"])
        buf = e.peek(0x6000, 6144)
        for j in range(3):
            row = art[j][::-1] if f else art[j]
            for i in range(-4, 16):
                px = x + i
                if not 0 <= px < 256:
                    continue
                ch = row[i] if 0 <= i < 8 else "."
                want = 1 if ch == "#" else 0 if ch == "o" else 0xA5 >> (7 - (px & 7)) & 1
                assert buf[(y + j) * 32 + (px >> 3)] >> (7 - (px & 7)) & 1 == want, (x, y, f, j, i)


@test
def pointer_stepped_inside_an_argument():
    e = go(
        "var src: u8[6] = [3,1,4,1,5,9]\nvar o: u8[6]\nvar n: u8 = 0\nfn put(v: u8, i: u8) { o[i] = v + 1\n n += mul(v, i).lo }\nfn main() { var s: u8* = &src\n var i: u8 = 0\n repeat 6 { put(*s++, i)\n i += 1 } }"
    )
    assert list(e.peek(e.c.syms["_o"], 6)) == [4, 2, 5, 2, 6, 10]


@test
def calls_inside_arguments_and_addresses():
    e = go(
        "var o: u8[8]\nvar g: u8 = 3\nfn f(a: u8 in mem, b: u8 in mem) -> u8 { return a * 3 + b }\nfn id(p: u16, q: u8) -> u8 { return q }\nfn main() { o[0] = f(g, f(2, g))\n o[1] = f(f(1, 1), f(g, f(1, 2)))\n var v = g + 1\n o[v & 7] = id(500, v + v) }"
    )
    assert list(e.peek(e.c.syms["_o"], 5)) == [18, 26, 0, 0, 8], list(e.peek(e.c.syms["_o"], 5))


@test
def clearing_flags():
    e = go(
        "const F = 128\nvar g: u8 = 255\nvar a: u8[3] = [255, 200, 7]\nvar h: u8 = 0\nfn main() { g &= ~F\n h = a[0] & ~F\n a[1] &= ~F\n var i: u8 = 2\n a[i] ^= ~F\n repeat a[1] & ~F { h += 1 } }"
    )
    assert e.var("g") == 127 and list(e.peek(e.c.syms["_a"], 3)) == [255, 72, 120] and e.var("h") == 127 + 72


@test
def c_style_types():
    e = go("""struct S {
    p: u8*
    q: u8[2][3]
}
var s: S
var last: u8*
var g: u8[2][3] = [[1, 2, 3], [4, 5, 6]]
table names: u8*[2] = ["AB", "CD"]
fn at(p: u8*, i: u8) -> u8* {
    return p + i
}
fn main() {
    s.p = names[1]
    last = at(s.p, 1)
    g[0][2] = *last
    s.q[1][0] = g[1][1]
}""")
    assert list(e.peek(e.c.syms["_g"], 6)) == [1, 2, ord("D"), 4, 5, 6] and e.peek(e.c.syms["_s"] + 5) == 5
    err("fn main() { var p: *u8 = $4000 }", "come after the type")
    err("var a: [4]u8\nfn main() { }", "come after the type")


@test
def spare_registers():
    # every kind of home for a local, with a live interrupt and calls that spoil registers
    homes = ["b", "ixl", "iyh", "shadow b", "shadow l", "mem"]
    pairs = ["hl", "shadow hl", "shadow bc", "mem"]
    for a, b in [(a, b) for a in homes for b in homes if a != b]:
        for p in pairs:
            if p == "hl" and "b" == "h":
                continue
            src = f"""var t: u8 = 0
var o: u8[8]
var w: u16 = 0
interrupt fn i() {{
    t += 1
}}
fn mix(x: u8, y: u8) -> u8 {{
    var k: u8 = x
    repeat 3 {{ k = k * 3 + y }}
    return k
}}
fn main() {{
    var x: u8 in {a} = 7
    var y: u8 in {b} = 200
    var q: u8* in {p} = &o
    x += y
    y -= 3
    *q++ = x
    *q++ = mix(x, y)
    *q++ = x ^ y
    if x < y {{ *q++ = 1 }} else {{ *q++ = 2 }}
    q += 1
    *q = *q + y
    w = q - &o
    repeat x & 15 {{ y += 1 }}
    o[7] = y
}}"""
            try:
                e = go(src)
            except CompileError as x:
                clash = ("shadow l", "shadow hl"), ("shadow b", "shadow bc")
                assert any(x1 in (a, b) and p == x2 for x1, x2 in clash), (a, b, p, x.msg)  # they share a register
                continue
            k = 207
            for _ in range(3):
                k = k * 3 + 197 & 255
            assert (
                list(e.peek(e.c.syms["_o"], 8)) == [207, k, 207 ^ 197, 2, 0, 197, 0, 212 & 255] and e.var("w", 2) == 5
            ), (a, b, p)
    a = build(src.replace(f"in {b} ", "").replace(f"in {a} ", "").replace(f"in {p} ", "")).asm()
    assert "reti" not in a


@test
def two_struct_pointers_and_ldi():
    e = go("""struct V { x: u8, y: u8, z: u16 }
var a: V[3] = [[1, 2, 300], [3, 4, 500], [5, 6, 700]]
var b: V[3]
var c: u8[40]
interrupt fn i() { }
fn swap(p: V*, q: V*) {
    var t: u16 = p.z
    p.z = q.z
    q.z = t
    p.x += q.y
}
fn main() {
    var d: u8* = &b
    var s: u8* = &a
    repeat 12 { *d++ = *s++ }
    swap(&b, &b + 8)
    var u: u8* in shadow de = &c
    var v: u8* in shadow hl = &b
    repeat 12 { *u++ = *v++ }
}""")
    want = bytes([7, 2, 188, 2, 3, 4, 244, 1, 5, 6, 44, 1])
    assert bytes(e.peek(e.c.syms["_b"], 12)) == want == bytes(e.peek(e.c.syms["_c"], 12)) and "ldi" in e.c.asm()


@test
def interrupt_saves_with_the_shadow_set():
    a = build("var t: u16 = 0\ninterrupt fn i() { t += 1 }\nfn main() { }").asm()
    assert "ex af,af'" in a and "push" not in a
    a = build("var t: u16 = 0\ninterrupt fn i() { t += 1 }\nfn main() { var k: u8 in shadow b = 1\n border k }").asm()
    assert "ex af,af'" not in a and "push af" in a
    err("fn main() { var k: u8 in iyl = 1\n border k }", "belongs to the ROM")
    err("fn main() { var k: u8 in shadow ix = 1 }", "no shadow ix")


@test
def memory_block():
    src = """memory {
    low        $5B00..$5FFF
    program    $9000..$9FFF
    stack      $A000..$A0FF
    interrupts $8000
}
var a: u8[100] at low
var b: u8[256] at low aligned
var c: u8[50] at low
var d: u8[16] at $C000
var n: u8 = 0
interrupt fn i() { n += 1 }
fn main() {
    fill(&a, 100, 1)
    fill(&b, 256, 2)
    fill(&c, 50, 3)
    var k: u8 = 199
    k += 1
    b[k] = 9
    repeat 3 { wait frame }
    d[0] = n
}"""
    e = go(src)
    y = e.c.syms
    assert (y["_a"], y["_b"], y["_c"], y["_d"]) == (0x5B00, 0x5C00, 0x5B64, 0xC000)  # c fills the gap before b
    assert e.c.stack == 0xA100 and e.m.ir >> 8 == 0x80 and y["start"] == 0x9000 and e.peek(0xC000) in (3, 4)
    assert e.peek(0x5B63) == 1 and e.peek(0x5B64) == 3 and e.peek(0x5C00 + 200) == 9 and "high(_b)" in e.c.asm()
    t = "fn main() { a[0] = 1 }\n"
    err("memory { r $5B00..$5B0F }\nvar a: u8[17] at r\n" + t, "does not fit in r")
    err("memory { stack $8010 }\nvar a: u8[1] at $6000\n" + t, "overlap")
    err("var a: u8[9] at $8001\n" + t, "the program", "overlap")
    err("memory { interrupts $7000 }\nvar a: u8[9] at $6000\n" + t, "snow")
    err("memory { interrupts $9010 }\nvar a: u8[9] at $6000\n" + t, "page boundary")
    err("memory { program $8000..$8003 }\nvar a: u8[9] at $6000\n" + t, "past its range")
    err("target 128\nmemory { program $8000..$D000 }\nvar a: u8[9] at $6000\n" + t, "paged")
    err("org $9000\nvar a: u8[9] at $6000\n" + t, "memory block")


@test
def diagnostics():
    err("fn main() { nope = 1 }", "unknown name")
    err("fn f() budget 100 { repeat 50 { border 1 } }\nfn main() { f() }", "over its budget")
    err("fn f() budget 100 { while key(Q) { border 1 } }\nfn main() { f() }", "no upper bound", "loop")
    err("target 128\nbank 3 { table t: u8[1] = [1] }\nvar x: u8 = 0\nfn main() { x = t[0] }", "lives in bank 3")
    err(
        "target 128\nbank 3 { table t: u8[1] = [1] }\nvar x: u8 = 0\ninterrupt fn i() { x = t[0] }\nfn main() { }",
        "not known",
    )
    err(
        "target 128\nbank 3 { fn f() { with bank 4 { border 1 } } }\nfn main() { with bank 3 { f() } }",
        "remove the code being executed",
    )
    err("var n: u8 = 0\ninterrupt fn i() { n += 1 }\nfn main() { n += 5 }", "also written by the interrupt")
    err("interrupt fn i() { wait frame }\nfn main() { }", "hang")
    err("fn f() { f() }\nfn main() { f() }", "recursion")
    err("fn main() { loop { critical { break } } }", "without undoing it")
    err("var x: u8 = 0\nfn main() { x = 300 }", "does not fit in 8 bits")
    err("var x: u8 = 0\nvar w: u16 = 0\nfn main() { x = w }", ".lo")
    err("var x: u8 = 0\nfn main() { x = x * x }", "mul(")
    err("fn main() { var a in b: u8 = 1 }", "needs a type")
    err("fn main() { var a: u8 in b = 1\n var c: u8 in b = 2\n border a + c }", "already holding a")


@test
def tap_loads_from_basic():
    import zx

    rom = open(os.path.dirname(zx.__file__) + "/roms/Spectrum48.rom", "rb").read()
    f = "examples/ship48.bri"
    c = Compiler(open(f).read(), f)
    c.compile()
    tap = c.tap()
    blocks = []
    while tap:
        n = tap[0] | tap[1] << 8
        blocks.append(tap[2 : 2 + n])
        tap = tap[2 + n :]
    e = Emu(c)
    m = e.m
    m.set_memory_block(0, rom)
    m.set_memory_block(0x4000, bytes(0xC000))
    m.pc = 0
    e.run(120)

    def press(*k):
        e.keys = set(k)
        e.run(6)
        e.keys = set()
        e.run(6)

    press((0xBF, 3))
    press((0x7F, 1), (0xDF, 0))
    press((0x7F, 1), (0xDF, 0))
    m.set_breakpoint(0x556)
    e.keys = {(0xBF, 0)}
    while blocks:
        assert e.run(200, 0x556) is not None, "ROM never asked for the next block"
        e.keys = set()
        b = blocks.pop(0)
        assert b[0] == m.a and len(b) - 2 == m.de, (b[0], m.a, len(b) - 2, m.de)
        m.set_memory_block(m.ix, b[1:-1])
        m.ix = (m.ix + m.de) & 65535
        m.de = 0
        m.f |= 1
        m.pc = m.memory[m.sp] | m.memory[m.sp + 1] << 8
        m.sp += 2
        m.iff1 = m.iff2 = 1
    t = e.var("ticks")
    e.run(60)
    assert e.var("ticks") - t & 255 > 40 and e.peek(0x5800) == 0x4E


@test
def snapshots_match_the_image():
    for f in ("examples/ship48.bri", "examples/double128.bri", "examples/fonts48.bri"):
        c = build(open(f).read(), f)
        s = c.sna()
        assert len(s) == (49179 if c.target == 48 else 131103)
        assert s[27 + 0x4000 : 27 + 0x4000 + len(c.bytes["fixed"])] == c.bytes["fixed"]
        if c.target == 48:
            sp = s[23] | s[24] << 8
            assert s[27 + sp - 0x4000] | s[28 + sp - 0x4000] << 8 == c.syms["start"]
        else:
            assert s[49179] | s[49180] << 8 == c.syms["start"] and s[49181] == 0x10
            for i, b in enumerate((1, 3, 4, 6, 7)):
                d = c.bytes.get(b, b"")
                o = 49183 + i * 16384
                assert s[o : o + len(d)] == d


def font_text(name, w, h, letters, rng, proportional=False):
    """A random font as source text, and its letters as lists of rows."""
    widths = {c: rng.randrange(1, w + 1) if proportional else w for c in letters}
    d = {c: ["".join(rng.choice("#.") for _ in range(widths[c])) for _ in range(h)] for c in letters}
    s = f'font {name} {w} by {h}{" proportional" if proportional else ""} {{\n'
    for k in range(0, len(letters), 5):
        part = letters[k : k + 5]
        s += f'"{part}"\n' + "".join('"' + " ".join(d[c][y] for c in part) + '"\n' for y in range(h))
    return s + "}\n", d


def picture(e, base=0x4000):
    """The screen as 192 strings of 256 pixels."""
    line = lambda y: base + ((y & 0xC0) << 5 | (y & 7) << 8 | (y & 0x38) << 2)
    return ["".join(f"{b:08b}" for b in e.peek(line(y), 32)) for y in range(192)]


def stamp(want, d, text, x, y):
    """Print text into a picture made of lists."""
    for c in text:
        for dy, row in enumerate(d[c]):
            for dx, p in enumerate(row):
                want[y + dy][x + dx] = "1" if p == "#" else "0"
        x += len(d[c][0])


@test
def fonts_of_all_sizes():
    rng = random.Random(3)
    for w, h, prop in [(w, rng.randrange(1, 14), p) for w in range(1, 9) for p in (False, True)] + [
        (8, 8, False), (8, 16, False), (16, 16, False), (16, 7, False), (24, 21, False), (32, 32, False), (6, 64, False)]:  # fmt: skip
        src, d = font_text("f", w, h, "0123456789AZ", rng, prop)
        body, want = "", [["10"[x & 1] for x in range(256)] for _ in range(192)]
        for i in range(4):
            text = "".join(rng.choice("0123456789AZ") for _ in range(rng.randrange(1, 6)))
            pixel = i & 1
            x, y = rng.randrange(256 - 5 * w), rng.randrange(193 - h)
            if pixel and (w > 8 or w == 8 and not prop):
                x &= 248
            if not pixel:
                x, y = x & 248, y & 248
            at = f"pixel {x}, {y}" if pixel else f"{x // 8}, {y // 8}"
            if i > 1:
                n = rng.randrange(65536)
                body, text = body + f"  n = {n}\n  print n at {at} font f\n", f"{n:05}"
            else:
                body += f'  print "{text}" at {at} font f\n'
            stamp(want, d, text, x, y)
        e = go(src + "var n: u16 = 0\nfn main() {\n  fill($4000, 6144, $AA)\n" + body + "}")
        assert picture(e) == ["".join(r) for r in want], (w, h, prop)


@test
def fonts_as_pointers_and_from_files():
    import os, tempfile

    rng = random.Random(4)
    with tempfile.TemporaryDirectory() as t:
        raw = bytes(rng.randrange(256) for _ in range(768))
        open(t + "/a.ch8", "wb").write(raw)
        src = """font f 8 by 8 incbin "a.ch8"
font g 16 by 2 {
 "BA"
 "#............... ..............##"
 ".#.............. .............#.."
}
table both: u8*[2] = [f, g]
var out: u8[4]
fn first(ch: u8, font: u8*) -> u8 { return font[u16(ch) * 8] }
fn local(f: u8) -> u8 { return f + 1 }
fn local2() -> u8 {
  var g: u8* = &out + 3
  *g++ = 1
  var n: u8 = 0
  for f in 0..4 { n += f }
  return n
}
fn main() {
  print "Hi~" at 4, 5 font f
  out[0] = first('Q', f)
  out[1] = local2() + local(0)
  out[2] = *(g + 'B' * 4)
  out[3] = *(both[1] + 'A' * 4 + 1)
}"""
        open(t + "/a.bri", "w").write(src)
        c = build(src, t + "/a.bri")
        e = Emu(c)
        assert e.run(60, c.syms["finished"]) is not None
    for i, ch in enumerate("Hi~"):
        assert [e.peek(cell_addr(4 + i, 5) + 256 * k) for k in range(8)] == list(raw[(ord(ch) - 32) * 8 :][:8])
    assert list(e.peek(c.syms["_out"], 4)) == [raw[(81 - 32) * 8], 7, 128, 3]


@test
def fonts_in_banks_and_on_the_hidden_screen():
    rng = random.Random(5)
    a, da = font_text("a", 5, 7, "XY", rng)
    b, db = font_text("b", 8, 8, "XY", rng)
    e = go(f"""target 128
bank 1 {{
{a}}}
{b}
fn main() {{
  with bank 1 {{ print "XYX" at pixel 13, 50 font a }}
  with bank 7 {{ fill($C000, 6144, 0)
    print "YX" at 3, 4 to back }}
}}""".replace("at 3, 4 to", "at 3, 4 font b to"))
    want = [["0"] * 256 for _ in range(192)]
    stamp(want, da, "XYX", 13, 50)
    assert picture(e) == ["".join(r) for r in want]
    hidden = bytes(e.banks[7][:6144]) if e.cur != 7 else bytes(e.peek(0xC000, 6144))
    for i, ch in enumerate("YX"):
        got = [hidden[cell_addr(3 + i, 4) - 0x4000 + 256 * k] for k in range(8)]
        assert got == [int(r.replace("#", "1").replace(".", "0"), 2) for r in db[ch]]
    err(f'target 128\nbank 1 {{\n{a}}}\nfn main() {{ print "X" at 0, 0 font a }}', "bank 1")


@test
def font_errors():
    f = 'font f 4 by 2 {\n "AB"\n "#... ...#"\n "#... ...#"\n}\n'
    m = "fn main() { "
    err(f + m + 'print "ABC" at 0, 0 font f }', "no 'C'")
    err(f + m + "print 7 at 0, 0 font f }", "no '0123456789'")
    err(m + 'print "A" at 0, 0 font g }', "not a font")
    err(m + 'print "A" at pixel 3, 0 }', "needs a font")
    err(f.replace('"AB"', '"ABC"') + m + "}", "2 drawings for the 3")
    err(f.replace('"AB"', '"AA"') + m + "}", "drawn twice")
    err(f.replace("...#", "..#", 1) + m + "}", "4 wide")
    err(f.replace("...#", "..x#", 1) + m + "}", "use #")
    err(f.replace("4 by 2", "12 by 2") + m + "}", "width is 1 to 8")
    err(f.replace("4 by 2", "4 by 3") + m + "}", "then 3 rows")


@test
def print_options():
    """colour, digits, font and to back, in any order, against a separate drawing."""
    rng = random.Random(6)
    rom = lambda c: [f"{b:08b}".replace("1", "#").replace("0", ".") for b in ROM[(ord(c) + 0x3C00 // 8) * 8 :][:8]]
    ROM = open(__import__("os").path.dirname(__import__("zx").__file__) + "/roms/Spectrum48.rom", "rb").read()
    fonts = [("", 8, 8, "", {c: rom(c) for c in "0123456789AZ"})]
    for i, (w, h, prop) in enumerate(((8, 8, 0), (8, 11, 0), (16, 16, 0), (4, 6, 0), (7, 13, 1), (24, 3, 0))):
        fonts.append((f"f{i}", w, h, *font_text(f"f{i}", w, h, "0123456789AZ", rng, prop)))
    for hidden in (False, True):
        for name, w, h, src, d in fonts:
            shifted = w < 8 or name == "f4"
            body, want = "", [["0"] * 256 for _ in range(192)]
            ink = [56] * 768
            for i in range(7):
                pixel = bool(name) and rng.random() < 0.5
                x, y = rng.randrange(256 - 5 * w), rng.randrange(193 - h)
                x = x if pixel and shifted else x & 248
                y = y if pixel else y & 248
                o = []
                if rng.random() < 0.6:
                    v = rng.choice((rng.randrange(65536), rng.randrange(256)))
                    text = f"{v:05}"
                    if rng.random() < 0.8:
                        n = rng.randrange(1, 6)
                        o.append(f"digits {n}")
                        text = text[-n:]
                    what = "b" if v < 256 and rng.random() < 0.7 else "n"
                    body += f"    {what} = {v}\n    print {what}"
                else:
                    text = "".join(rng.choice("0123456789AZ") for _ in range(rng.randrange(0, 6)))
                    body += f'    print "{text}"'
                if name:
                    o.append("font " + name)
                if hidden:
                    o.append("to back")
                if rng.random() < 0.7:
                    c = rng.randrange(128)
                    o.append(f"colour {c & 7} | {c & 0x78}")
                    width = sum(len(d[k][0]) for k in text)
                    for row in range(y >> 3, (y + h + 7) >> 3):
                        for col in range(x >> 3, (x + width + 7) >> 3) if width else ():
                            ink[row * 32 + col] = c
                rng.shuffle(o)
                body += f" at {f'pixel {x}, {y}' if pixel else f'{x >> 3}, {y >> 3}'} {' '.join(o)}\n"
                stamp(want, d, text, x, y)
            base = "$C000" if hidden else "$4000"
            body = f"    fill({base}, 6144, 0)\n    fill({base} + 6144, 768, 56)\n" + body
            if hidden:
                body = "  with bank 7 {\n" + body + "  }\n"
            c = build(f"target {128 if hidden else 48}\n{src}var n: u16 = 0\nvar b: u8 = 0\nfn main() {{\n{body}}}")
            e = Emu(c)
            e.m.set_memory_block(0, ROM)
            assert e.run(60, c.syms["finished"]) is not None and e.m.sp == c.stack
            at = 0xC000 if hidden else 0x4000
            mem = (
                (bytes(e.banks[7]) if e.cur != 7 else bytes(e.peek(0xC000, 16384)))
                if hidden
                else bytes(e.peek(at, 6912))
            )
            line = lambda y: (y & 0xC0) << 5 | (y & 7) << 8 | (y & 0x38) << 2
            got = ["".join(f"{q:08b}" for q in mem[line(y) : line(y) + 32]) for y in range(192)]
            assert got == ["".join(r) for r in want], (name, hidden, body)
            assert list(mem[6144:6912]) == ink, (name, hidden, body)
    err('fn main() { print "A" at 0, 0 digits 2 }', "digits is for numbers")
    err("fn main() { print 5 at 0, 0 digits 6 }", "1 to 5")
    err("fn main() { print 5 at 0, 0 digits 2 colour 1 digits 3 }", "there twice")
    err("fn main() { print 5 at 0, 0 color 3 }", "there are font, colour")


@test
def constant_addresses():
    e = go("""const TOP = scr(8, 8)
const MIDDLE = TOP + 2
table high_bytes: u8[3] = |y| scr(0, y) >> 8
var x: u8 = 3
var out: u8[8]
fn main() {
  *scr(3, 5) = 255
  *attr(3, 5) = x
  *cell(0, 23) = 9
  out[0] = *cell(0, 23) + 1
  scr(0, 0)[x] = 7
  scr(0, 1)[4] = 8
  *MIDDLE = 11
  const Q = attr(0, 1)
  *Q = 2
  Q[1] = 3
  *(Q + 2) = 4
  *scr(3, 5) &= 15
  *scr(3, 5) += 1
  out[1] = high_bytes[2]
  out[2] = scr(3, 5) >> 8
  *(&out + 3) = 21
  (&out)[4] = 22
}""")
    at = lambda a: e.peek(a)
    assert at(0x4500) == 16 and at(0x58A3) == 3 and at(0x4003) == 7 and at(0x4104) == 8 and at(0x4023) == 11
    assert e.peek(0x5820, 3) == bytes([2, 3, 4]) and e.peek(e.c.syms["_out"], 5) == bytes([10, 0x42, 0x45, 21, 22])
    err("fn main() { *$4500 = 1 }", "needs a pointer")
    err("const N = 5\nfn main() { *N = 1 }", "needs a pointer")


@test
def constants_are_joined():
    """a + 2 + 3 against the same steps through a variable, for all operators and types."""
    rng = random.Random(7)
    for ty in ("u8", "i8", "u16", "i16"):
        body, n = "", 60
        for i in range(n):
            wide = ty in ("u16", "i16")
            top = 40000 if ty == "u16" else 20000 if wide else 127 if ty == "i8" else 255
            k = lambda: rng.choice((0, 1, 2, 3, rng.randrange(top)))
            steps = []
            text = "v"
            group = rng.choice((("+", "-"), ("+", "-"), ("*",), ("&",), ("|",), ("^",)))
            for _ in range(rng.randrange(2, 5)):
                op = rng.choice(group)
                c = rng.randrange(1, 6) if op == "*" else k()
                if op != "-" and rng.random() < 0.3:
                    text = f"{c} {op} ({text})"
                else:
                    text = f"({text}) {op} {c}" if rng.random() < 0.3 else f"{text} {op} {c}"
                steps.append(f"    t = t {op} {c}\n")
            start = rng.randrange(-100, 100) if ty in ("i8", "i16") else rng.randrange(256)
            body += f"  v = {start}\n  t = v\n{''.join(steps)}  if t != {text} {{\n    bad = {i + 1}\n  }}\n"
        half = body.split("  v = ")[1:]
        fns = "".join(f"fn f{j}() {{\n  v = {h}}}\n" for j, h in enumerate(half))
        calls = "\n".join(f"  f{j}()" for j in range(n))
        e = go(f"var v: {ty} = 0\nvar t: {ty} = 0\nvar bad: u8 = 0\n{fns}fn main() {{\n{calls}\n}}")
        assert e.var("bad") == 0, (ty, half[e.var("bad") - 1])


def compiled(src, target=None, sets=None, path="<test>", ram=None):
    c = Compiler(src, path, target, sets, ram)
    c.compile()
    return c


def storm(e, until, rng, limit=400000):
    """Run with an interrupt every few hundred T-states, so that they hit every place in the code."""
    m = e.m
    m.set_breakpoint(until)
    n = 0
    while n < limit:
        m.ticks_to_stop = rng.randrange(150, 900)
        while 0 < m.ticks_to_stop <= 1000:
            m.run()
            while e.next and m.ticks_to_stop and e.z80n():
                pass
            if m.pc == until:
                return n
        n += 1
        m.on_handle_active_int()
    raise AssertionError("did not finish")


@test
def high_banks_under_interrupts():
    for target, banks in (
        ("scorpion256", (0, 1, 8, 9, 10, 13, 15)),
        ("pentagon512", (0, 1, 8, 16, 24, 21, 31)),
        ("pentagon1024", (0, 6, 8, 32, 16, 45, 63)),
        ("tsconf", (0, 6, 32, 64, 128, 173, 223)),
        ("next1024", (0, 6, 8, 16, 32, 45, 47)),
        ("next2048", (0, 6, 8, 16, 64, 77, 111)),
        ("evo", (0, 6, 8, 32, 16, 45, 63)),
        ("scorpion1024", (0, 6, 8, 32, 16, 45, 63)),
        ("kay256", (0, 1, 8, 9, 10, 13, 15)),
        ("kay1024", (0, 6, 8, 32, 16, 45, 63)),
        ("pentagon2048", (0, 6, 8, 32, 64, 77, 127)),
        ("pentagon4096", (0, 32, 64, 128, 192, 173, 255)),
        ("scorpion2048", (0, 8, 16, 24, 64, 77, 127)),
        ("kay2048", (0, 8, 16, 32, 64, 77, 127)),
        ("kay4096", (0, 32, 64, 128, 192, 173, 255)),
        ("profi", (0, 6, 8, 32, 16, 45, 63)),
    ):
        b = banks
        for flips in ("", "  flip\n"):
            src = f"target {target}\nvar bad: u16 = 0\nvar hits: u16 = 0\nvar log: u8[{len(b)}]\n"
            src += "".join(f"bank {n} {{ table t{n}: u8[1] = [{(100 + n) % 256}] }}\n" for n in b)
            same = lambda n: f"check(t{n}[0], {(100 + n) % 256})"
            src += f"""bank {b[2]} {{ fn far() -> u8 {{ return t{b[2]}[0] + 1 }} }}
fn other() -> u8 {{ var r: u8 = 0
  with bank {b[3]} {{ r = t{b[3]}[0] }}
  return r }}
interrupt fn isr() {{
  hits += 1
{flips}  if hits & 1 != 0 {{ with bank {b[5]} {{ if t{b[5]}[0] != {(100 + b[5]) % 256} {{ bad += 1 }} }} }} else {{ with bank {b[1]} {{ if t{b[1]}[0] != {(100 + b[1]) % 256} {{ bad += 1 }} }} }}
}}
fn check(a: u8, b: u8) {{ if a != b {{ critical {{ bad += 1 }} }} }}
fn main() {{
{"".join(f"  with bank {n} {{ log[{i}] = t{n}[0] }}" + chr(10) for i, n in enumerate(b))}
  repeat 400 {{
    {same(b[0])}
    with bank {b[2]} {{ {same(b[2])}
      check(far(), {101 + b[2]})
      check(other(), {(100 + b[3]) % 256})
      with bank {b[1]} {{ {same(b[1])}
        with bank {b[6]} {{ {same(b[6])} }}
        {same(b[1])} }}
      {same(b[2])} }}
    with bank {b[4]} {{ {same(b[4])} }}
  }}
}}"""
            c = compiled(src)
            e = Emu(c)
            storm(e, c.syms["finished"], random.Random(8))
            assert list(e.peek(c.syms["_log"], len(b))) == [(100 + n) % 256 for n in b], target
            assert e.var("bad", 2) == 0 and e.var("hits", 2) > 500 and e.m.sp == c.stack, (target, flips)
            assert e.port1 == (4 if "kay" in target else 0) and e.port2 == 0 and e.port7 & ~8 == 0x10


@test
def big_program_on_another_machine():
    rom = open(__import__("os").path.dirname(__import__("zx").__file__) + "/roms/Spectrum48.rom", "rb").read()
    for target, text, machines in (
        ("scorpion256", "NEEDS A SCORPION 256K", ("128", "pentagon512", "profi", "plus3")),
        ("pentagon512", "NEEDS A PENTAGON 512K", ("128", "scorpion256", "profi")),
        ("pentagon1024", "NEEDS A PENTAGON 1024K", ("128", "scorpion256", "pentagon512")),
        ("scorpion1024", "NEEDS A SCORPION 1024K", ("128", "scorpion256", "pentagon1024")),
        ("kay1024", "NEEDS A KAY 1024K", ("128", "kay256", "pentagon1024")),
        ("pentagon2048", "NEEDS A PENTAGON 2048K", ("128", "pentagon512", "pentagon1024")),
        ("pentagon4096", "NEEDS A PENTAGON 4096K", ("128", "pentagon1024", "pentagon2048")),
        ("scorpion2048", "NEEDS A SCORPION 2048K", ("128", "scorpion256", "scorpion1024")),
        ("kay2048", "NEEDS A KAY 2048K", ("128", "kay256", "kay1024")),
        ("kay4096", "NEEDS A KAY 4096K", ("128", "kay1024", "kay2048")),
        ("profi", "NEEDS A PROFI 1024K", ("128", "scorpion256", "pentagon1024")),
        ("evo", "NEEDS A ZX EVOLUTION", ("128", "pentagon512", "tsconf")),
        ("tsconf", "NEEDS A ZX EVOLUTION TS", ("128", "pentagon4096", "evo", "profi", "scorpion2048", "kay4096")),
    ):
        c = compiled(
            f"target {target}\nbank 12 {{ table t: u8[1] = [3] }}\nvar x: u8 = 0\nfn main() {{ with bank 12 {{ x = t[0] }} }}"
        )
        assert Emu(c).run(3, c.syms["finished"]) is not None
        for machine in machines:
            e = Emu(c, machine=machine)
            e.m.set_memory_block(0, rom)
            before = bytes(e.peek(0xC000, 16384))
            assert e.run(3, c.syms["finished"]) is None and e.m.pc == c.syms["memory_stop"], (target, machine)
            assert e.port7 & 0x17 == 0x10 and e.cur == 0
            for i, ch in enumerate(text):
                assert [e.peek(0x4000 + i + 256 * k) for k in range(8)] == list(rom[0x3C00 + ord(ch) * 8 :][:8]), ch
            assert bytes(e.peek(0xC000, 16384)) == before


@test
def z80_snapshot():
    import tempfile

    rng = random.Random(9)
    with tempfile.TemporaryDirectory() as d:  # every way to be packed
        runs = (bytes([rng.choice((0xED, 0xED, 0, 7))]) * rng.choice((1, 1, 2, 3, 5, 6, 300)) for _ in range(900))
        raw = b"".join(runs)[:24000]
        open(d + "/raw", "wb").write(raw)
        c = build('table t: u8[_] = incbin "raw"\nfn main() { border t[in(1)] }', d + "/x.bri")
        assert raw in unpack(c.z80()[30:-4]) and raw in c.sna()
    long = "memory { program $7000 }\ntable t: u8[22000] = |i| i * 7 & 255\nfn main() { border t[in(1)] }"  # beyond $C000
    for src in (open("examples/ship48.bri").read(), open("examples/fonts48.bri").read(), long):
        c = build(src, "examples/x.bri")
        f = c.z80()
        assert f[6] | f[7] << 8 == c.syms["start"] and f[12] & 0x20 and f[-4:] == b"\0\xed\xed\0"
        ram = unpack(f[30:-4])
        s = c.sna()  # the same memory, but for the start address that a .sna keeps on the stack
        sp = c.stack - 0x4000
        assert len(ram) == 0xC000 and ram[:sp] == s[27 : 27 + sp - 2] + b"\0\0" and ram[sp:] == s[27 + sp :]
        assert f[8] | f[9] << 8 == c.stack
    for target, number, banks, port in (  # port $1FFD, $DFFD or $EFF7
        ("128", 4, 8, 0),
        ("plus3", 7, 8, 4),
        ("pentagon128", 9, 8, 0),
        ("atm2", 65, 8, 0),
        ("scorpion256", 10, 16, 0),
        ("kay256", 66, 16, 4),
        ("pentagon512", 9, 32, 0),
        ("pentagon1024", 9, 64, 16),
        ("evo", 68, 64, 16),
        ("scorpion1024", 10, 64, 0),
        ("kay1024", 66, 64, 4),
        ("pentagon2048", 9, 128, 16),
        ("pentagon4096", 9, 256, 16),
        ("scorpion2048", 10, 128, 0),
        ("kay4096", 66, 256, 4),
        ("profi", 64, 64, 0),
        ("tsconf", 67, 224, 0),
        ("next1024", 69, 48, 0),
        ("next2048", 69, 112, 0),
    ):
        c = compiled(
            f"target {target}\nbank {banks - 1} {{ table t: u8[3] = [$ED, $ED, 9] }}\nvar x: u8[3]\n"
            f"fn main() {{ with bank {banks - 1} {{ for i in 0..3 {{ x[i] = t[i] }} }} }}"
        )
        f = c.z80()
        assert f[6:8] == b"\0\0" and f[30:32] == b"\x37\0" and f[34] == number and f[35] == 0x10 and f[86] == port
        pages, i = {}, 87
        while i < len(f):
            n = f[i] | f[i + 1] << 8
            pages[(f[i + 2] - 3) % 256] = unpack(f[i + 3 : i + 3 + n])
            i += 3 + n
        assert sorted(pages) == list(range(banks)) and all(len(p) == 16384 for p in pages.values())
        e = Emu(c)
        e.banks = [bytearray(pages.get(b, bytes(16384))) for b in range(256)]
        e.m.set_memory_block(0x4000, pages[5] + pages[2] + pages[0])
        e.m.pc, e.m.sp = f[32] | f[33] << 8, f[8] | f[9] << 8
        assert e.run(3, c.syms["finished"]) is not None and bytes(e.peek(c.syms["_x"], 3)) == b"\xed\xed\x09"


@test
def one_source_for_several_machines():
    src = """target 128, scorpion256, 48
const DEBUG = 0
const LEVELS = 3
when BANKS > 8 {
  const MORE = LEVELS * 2
  bank 9 { table levels: u8[_] = "far" }
  when DEBUG { var note: u8 = 7 }
} else when MACHINE == SPECTRUM128 {
  const MORE = LEVELS + 1
  bank 3 { table levels: u8[_] = "near" }
} else {
  const MORE = 1
  memory { program $6000..$DFFF }
  import "no such file.bri"
}
var out: u8[3]
fn main() {
  out[0] = MORE
  out[2] = BANKS
  if BANKS > 8 { with bank 9 { out[1] = levels[0] } } else { with bank 3 { out[1] = levels[0] } }
}"""
    for target, sets, want in (
        (None, None, [4, ord("n"), 8]),
        ("128", None, [4, ord("n"), 8]),
        ("scorpion256", None, [6, ord("f"), 16]),
        ("scorpion256", {"DEBUG": "1", "LEVELS": "2 + 5"}, [14, ord("f"), 16]),
    ):
        c = compiled(src, target, sets)
        e = Emu(c)
        assert e.run(5, c.syms["finished"]) is not None and list(e.peek(c.syms["_out"], 3)) == want, (target, want)

    def fails(want, *a):
        try:
            compiled(*a)
        except CompileError as x:
            assert want in x.msg, x.msg
            print("   ", x.line, x.msg)
            return
        raise AssertionError("expected an error: " + want)

    m = "fn main() { }"
    fails("cannot find", src, "48")
    fails("not for 'pentagon', only for 128, scorpion256, 48", src, "pentagon")
    fails("not for '128'", m, "128")
    fails("unknown target 'zx81'", "target 48, zx81\n" + m)
    fails("already a target", "target 48\ntarget 128\n" + m)
    fails("no const with this name", m, None, {"NOPE": "1"})
    fails("no bank 9 to use on the Spectrum 128K", "target 128\nbank 9 { var a: u8 = 0 }\n" + m)
    fails("no bank 5 to use", "target scorpion256\nbank 5 { var a: u8 = 0 }\n" + m)
    fails("bigger machine", "bank 1 { var a: u8 = 0 }\n" + m)
    fails("banks 0 to 7", "target 128\nfn main() { with bank 9 { } }")
    fails("when needs a condition", "var x: u8 = 0\nwhen x { var y: u8 = 0 }\n" + m)
    fails("inside when", "when 1 { target 128 }\n" + m)
    fails("defined twice", "var y: u8 = 0\nwhen 1 { var y: u8 = 0 }\n" + m)
    fails("desynchronise", "target scorpion256\nfn main() { out $1FFD, 0 }")


@test
def big_aligned_arrays():
    for where in ("", "target 128\n"):
        e = go(where + """table odd: u8[3] = [1, 2, 3]
table big: u8[1000] aligned = |i| i & 127
table fast: u8[300] aligned = |i| 255 - (i & 255)
table words: u16[300] aligned = |i| i
var r: u8[6]
fn main() {
    r[0] = low(big) + low(fast) + low(words)
    r[1] = odd[2]
    var i: u16 = 900
    r[2] = big[i]

    r[3] = fast[i - 602]
    r[4] = words[290].lo
}""")
        assert list(e.peek(e.c.syms["_r"], 5)) == [0, 3, 900 & 127, 255 - 42, 290 & 255]


@test
def a_byte_twice():
    for where in ("hl", "de", "bc"):
        e = go("var t: u8[3] = [5, 77, 9]\nvar r: u16 = 0\nfn main() { var p: u8* in %s = &t\n p += 1\n p = word(*p, *p)\n r = p }" % where)
        assert e.var("r", 2) == 77 * 257


@test
def both_register_sets():
    """The search finds on its own that two pairs belong together in the shadow set"""
    c = compiled("""table t: u8[256] aligned = |i| i
var a: u16 = 1
var b: u16 = 2
var c: u16 = 3
var d: u16 = 4
fn line(to: u8*) {
    stack to {
        var y: u16 = a
        var y_step: u16 = b
        var x: u16 = c
        var x_step: u16 = d
        repeat 128 {
            x += x_step
            y += y_step
            var dot: u8* = word(high(t) + (y.hi & 0), x.hi)
            dot = word(*dot, *dot)
            push dot
        }
    }
}
fn main() { line($7000) }""")
    assert c.main.w < 13500, c.main.w  # 19000 with one set


@test
def next_instructions():
    """What the compiler does with the new instructions of the ZX Spectrum Next, and all of them in asm"""
    src = """
var a: u8 = 37
var b: u8 = 211
var w: u16 = 0
var out: u16[24]
var i: u8 = 0
var big: u8[300]
struct Thing { x: u8, y: u16, z: u8[4] }
var things: Thing[9]
fn put(v: u16) { out[i] = v
    i += 1 }
fn all(x: u8, y: u8) {
    put(mul(x, y))
    put(mul(x, 3) + mul(y, x))
    put(u16(x) * 20)
    put(x * 13)
    put(u16(x) * 200)
    w = mul(x, y)
    put(w >> 5)
    put(w << 6)
    put(w + 1000)
    put(x << 4)
    put(y >> 4)
    put(w - 777)
    put(w * 10)
    var p: u8* = scr(x, 7 + x)
    put(p)
    repeat 70 { down p }
    put(p)
    p = scr(y, x)
    var q: u8* = p
    down q
    put(q - p)
    things[y & 7].y = 513
    put(things[y & 7].y)
    var t: u16 = 5
    t += mul(i, i)
    put(t)
    var s: i16 = i16(w) - 9000
    put(u16(s >> 3))
    big[u16(x) + 200] = 9
    put(big[u16(x) + 200])
    put(&things[3] - &things)
    q = &big
    q += y
    put(q - &big)
    put(*(&big + 1 + y - y / 128 + 25))
}
fn main() { all(a, b) }
"""
    results = []
    for target in ("48", "128", "next"):
        c = build("target " + target + src)
        e = Emu(c)
        assert e.run(3, c.syms["finished"]) is not None
        results.append([e.var("out", 48), e.peek(c.syms["_big"], 300)])
        if target == "next":
            for w in ("mul d,e", "pixelad", "pixeldn", "swapnib", "bsla de,b", "bsrl de,b", "bsra de,b"):
                assert w in c.asm(), w
            assert any(f"add {r},a\n" in c.asm() for r in ("hl", "de", "bc"))
    assert results[0] == results[1] == results[2]
    c = build("""target next
var r: u16[16]
var data: u8[8] = [1, 2, 3, 2, 5, 6, 7, 8]
var copy1: u8[8]
var copy2: u8[8]
fn main() {
    asm {
        ld a,$1E | swapnib | ld h,a
        ld a,$13 | mirror a | ld l,a | ld ({r}),hl
        ld de,$8421 | ld b,3 | bsla de,b | ld ({r}+2),de
        ld de,$8421 | bsra de,b | ld ({r}+4),de
        ld de,$8421 | bsrl de,b | ld ({r}+6),de
        ld de,$8421 | bsrf de,b | ld ({r}+8),de
        ld de,$8421 | brlc de,b | ld ({r}+10),de
        ld bc,100 | ld a,200 | add bc,a | add bc,$1000 | ld ({r}+12),bc
        ld de,100 | add de,a | add de,$2000 | ld ({r}+14),de
        ld hl,100 | add hl,a | add hl,$3000 | ld ({r}+16),hl
        push $1234 | pop hl | ld ({r}+18),hl
        ld e,13 | setae | ld h,a | ld l,0 | ld a,$81 | test $7E | jr nz,bad | ld l,1
    bad: ld ({r}+20),hl
        ld hl,{data} | ld de,{copy1} | ld bc,8 | ld a,2 | ldirx
        ld hl,{data}+7 | ld de,{copy2} | ld bc,8 | lddrx
        ld hl,{data} | ld de,{copy1} | ldws | ld ({r}+22),hl | ld ({r}+24),de
        nextreg $43,5 | ld a,9 | nextreg $14,a
    }
    nextreg $40, 7
    nextreg $41, r[9].lo
}""")
    e = Emu(c)
    assert e.run(3, c.syms["finished"]) is not None
    r = [e.peek(c.syms["_r"] + 2 * i) | e.peek(c.syms["_r"] + 2 * i + 1) << 8 for i in range(13)]
    d = 0x8421
    assert r[:6] == [0xE1C8, d << 3 & 65535, 0xF084, d >> 3, 0xF084, (d << 3 | d >> 13) & 65535], [hex(x) for x in r]
    assert r[6:11] == [0x112C, 0x212C, 0x312C, 0x1234, 0x0401], [hex(x) for x in r]
    assert list(e.peek(c.syms["_copy1"], 8)) == [1, 0, 3, 0, 5, 6, 7, 8] and list(e.peek(c.syms["_copy2"], 8)) == [8, 7, 6, 5, 0, 3, 0, 1]
    assert r[11] == (c.syms["_data"] + 1) and r[12] == c.syms["_copy1"] + 0x100
    assert {k: e.regs[k] for k in (7, 0x43, 0x14, 0x40, 0x41)} == {7: 0, 0x43: 5, 0x14: 9, 0x40: 7, 0x41: 0x34}
    err("target 128\nfn main() { asm { mul d,e } }", "only the ZX Spectrum Next has 'mul d,e'")
    err("fn main() { nextreg 7, 3 }", "target next")
    err("target next\nfn main() { nextreg $56, 3 }", "with bank")
    err("target next\nfn main() { nextreg 300, 3 }", "0 to 255")
    err("target next\nfn main() { asm { add ix,a } }", "cannot encode")


@test
def nex_files():
    """The format of the ZX Spectrum Next"""
    import compiler

    for ram, banks in ((1024, 48), (2048, 112)):
        c = Compiler(f"""target next
ram {ram}
assert BANKS == {banks} && MACHINE == NEXT
bank 9 {{ table t: u8[3] = [7, 8, 9] }}
bank {banks - 1} {{ table z: u8[2] = [4, 5] }}
var x: u8 = 0
fn main() {{
    with bank 9 {{ x = t[2] }}
    with bank {banks - 1} {{ x += z[1] }}
    with bank 7 {{ flip }}
}}""")
        c.compile()
        assert ".nex" not in c.files
        c.nex = True
        c.compile()
        f = c.files[".nex"]
        assert f[:8] == b"NextV1.2" and f[8] == (ram == 2048) and f[10] == 0 and not any(f[130:135] + f[138:512]) and f[135:138] == b"\2\0\x1c"
        listed = [b for b in range(112) if f[18 + b]]
        assert f[9] == len(listed) and len(f) == 512 + 16384 * len(listed) and listed == [2, 5, 9, banks - 1]
        assert f[12] | f[13] << 8 == c.stack and f[14] | f[15] << 8 == c.syms["start"]
        memory = compiler.pages(c.z80())
        for i, b in enumerate((5, 2, 9, banks - 1)):
            assert memory[b] == f[512 + 16384 * i :][:16384], b
        e = Emu(c)
        assert e.run(3, c.syms["finished"]) is not None and e.var("x") == 14 and e.shown == 7 and e.cur == 0
    c = compiled("target next\nram 2048\nfn main() { }")
    e = Emu(c, machine="next1024")
    assert e.run(3, c.syms["finished"]) is None  # NEEDS A ZX SPECTRUM NEXT 2048K
    err("target next\nbank 48 { var a: u8 }\nfn main() { }", "no bank 48 to use on the ZX Spectrum Next")
    c = Compiler("target 128\nfn main() { }")
    c.nex = True
    c.compile()
    assert "only for next" in c.said and ".nex" not in c.files


@test
def spg_files():
    """The format of the ZX Evolution with the TS configuration"""
    import random
    import compiler
    from compiler import spg_blocks

    r = random.Random(5)
    noise = bytes(r.randrange(256) for _ in range(5000))
    texts = [bytes(16384), noise + noise[:4400] + bytes(3000) + noise[:700] * 5, bytes(i * i >> 7 & 255 for i in range(16384)), b"\1", b"\1\1", b"ab" * 300 + noise[:512]]
    import os, tempfile

    with tempfile.TemporaryDirectory() as d:
        src = "target tsconf\nassert BANKS == 224 && MACHINE == TSCONF\n"
        for i, t in enumerate(texts):
            open(f"{d}/{i}.bin", "wb").write(t[:16384])
            src += f'bank {200 + i} {{ table t{i}: u8[_] = incbin "{i}.bin" }}\n'
        src += "var x: u8[6]\nfn main() {\n" + "".join(f"with bank {200 + i} {{ x[{i}] = t{i}[{max(0, len(t[:16384]) - 1)}] }}\n" for i, t in enumerate(texts)) + "}"
        open(d + "/a.bri", "w").write(src)
        c = Compiler(src, d + "/a.bri")
        c.compile()
        assert ".spg" not in c.files and c.machine == "tsconf"
        c.spg = True
        c.compile()
        f = c.files[".spg"]
        memory = {b: bytearray(16384) for b in range(224)}
        for b, at, x in spg_blocks(f):
            memory[b][at : at + len(x)] = x
        for b, x in compiler.pages(c.z80()).items():
            assert memory[b] == x, b
        found = {(b, at): x for b, at, x in spg_blocks(f)}
        for i, t in enumerate(texts):
            assert found[200 + i, 0] == (t[:16384] if (200 + i, 0) in found and len(found[200 + i, 0]) == len(t[:16384]) else t + bytes(-len(t) % 512)), i
        assert found[5, 0] == bytes(6144) + b"\x38" * 768
        assert f[0x30] | f[0x31] << 8 == c.syms["start"] and f[0x32] | f[0x33] << 8 == c.stack and f[0x34:0x38] == bytes(4)
        e = Emu(c)
        e.m.iy = 0
        assert e.run(3, c.syms["finished"]) is not None and e.m.iy == 0x5C3A
        assert list(e.peek(c.syms["_x"], 6)) == [t[:16384][-1] for t in texts]
    c = Compiler("target 128\nfn main() { }")
    c.spg = True
    c.compile()
    assert "only for tsconf" in c.said and ".spg" not in c.files
    err("target tsconf\nbank 224 { var a: u8 }\nfn main() { }", "no bank 224 to use on the ZX Evolution TS")
    err("target tsconf\nfn main() { out $13AF, 3 }", "desynchronise")
    c = compiled("target tsconf\nvar n: u8 = 0\nfn main() { with bank 7 { n = 1\n flip\n n = 2\n flip\n flip } }")
    e = Emu(c)
    assert e.run(3, c.syms["finished"]) is not None and e.shown == 7 and e.cur == 0
    go("assert round(atan2(1, 1) * 400) == 314 && round(atan2(0 - 1, 0) * 2000) == 0 - 3142\nfn main() { }")


@test
def banks_by_number():
    """with bank VARIABLE, and files and arrays that go over several banks"""
    import os, tempfile

    data = bytes((i >> 8 ^ i * 7) & 255 for i in range(40000))
    with tempfile.TemporaryDirectory() as d:
        open(d + "/music.bin", "wb").write(data)
        data += bytes(3 * 16384 - len(data))
        for target, flips in (("pentagon512", 0), ("scorpion1024", 1), ("kay1024", 0), ("evo", 1), ("profi", 0), ("tsconf", 1), ("next1024", 1), ("pentagon1024", 1)):
            src = f"""target {target}
bank 16..19 {{ table music: u8[_] = incbin "music.bin" }}
bank 24..30 {{
    var frames: u8[4096]
    var more: u8[100]
}}
bank 25 {{ table one: u8[3] = [1, 2, 3] }}
var total: u16 = 0
var hits: u16 = 0
var n: u8 = 0
var got: u8[3]
interrupt fn tick() {{
    with bank 24 + (hits.lo & 3) {{ more[99] = 9 }}
    hits += 1
    {"flip" if flips else ""}
}}
fn other(i: u8) -> u8 {{
    var r: u8 = 0
    with bank 25 {{ r = one[i] }}
    return r
}}
fn inner(k: u8) {{ with bank k {{ frames[7] = k }} }}
fn main() {{
    for part in 0..3 {{
        with bank music.bank + part {{
            for i in 0..16384 {{ total += music[i] }}
            got[part] = other(part)
            inner(24 + part)
            total += music[5]
        }}
    }}
    n = 29
    with bank n {{
        frames[0] = 77
        with bank 26 {{
            frames[1] = 5
            with bank n + 0 {{ frames[2] = 6 }}
            frames[3] = 8
        }}
        frames[4] = 9
    }}
    n = total.lo + total.hi + hits.lo
}}"""
            open(d + "/a.bri", "w").write(src)
            c = compiled(src, path=d + "/a.bri")
            e = Emu(c)
            assert e.run(2000, c.syms["finished"]) is not None, target
            assert e.var("total", 2) == (sum(data) + data[5] + data[16389] + data[32773]) & 65535, target
            assert list(e.peek(c.syms["_got"], 3)) == [1, 2, 3] and e.var("hits", 2) > 50 and e.cur == 0
            e.map_bank(1)  # writes bank 0 back
            at = lambda b, name, i=0: e.banks[b][c.syms[name] - 0xC000 + i]
            assert [at(24 + k, "_frames", 7) for k in range(3)] == [24, 25, 26]
            assert (at(29, "_frames"), at(26, "_frames", 1), at(29, "_frames", 2), at(26, "_frames", 3), at(29, "_frames", 4)) == (77, 5, 6, 8, 9)
            assert [at(24 + k, "_more", 99) for k in range(5)] == [9, 9, 9, 9, 0]
        open(d + "/a.bri", "w").write("target pentagon1024\nbank 8..10 { table m: u8[_] = incbin \"music.bin\" }\nvar x: u8 = 0\nfn main() { with bank 8 { x = m[0] } }")
        try:
            compiled("", path=d + "/a.bri")
            raise AssertionError("no error")
        except CompileError as x:
            assert "40000 bytes: that takes 3 banks with 16384 in each, and here are 2" in x.msg, x.msg
    for target, count in (("128", 8), ("pentagon4096", 256), ("scorpion2048", 128), ("kay4096", 256), ("kay2048", 128), ("pentagon2048", 128)):
        first = 6 if count == 8 else 8
        e = go(f"""target {target}
bank {first}..{count} {{ var a: u8[3] }}
var bad: u8 = 0
fn main() {{
    for b in {first}..{count - 1} {{ with bank b {{ a[2] = b }} }}
    for b in {first}..{count - 1} {{ with bank b {{ if a[2] != b {{ bad += 1 }} }} }}
    with bank {count - 1} {{ if a[2] != 0 {{ bad += 1 }} }}
}}""")
        assert e.var("bad") == 0, target
    b = "target pentagon\nram 512\nvar n: u8 = 8\nvar w: u16 = 0\nvar x: u8 = 0\n"
    err(b + "bank 9 { table t: u8[1] = [1] }\nfn main() { with bank n { x = t[0] } }", "is not a constant; wrap this in \"with bank 9")
    err(b + "fn main() { with bank w { } }", "use .lo")
    err(b + "bank 9 { fn f() { with bank n { } } }\nfn main() { with bank 9 { f() } }", "another bank would remove the code")
    err(b + "bank 9 { fn f() { border 1 } }\nfn main() { with bank n { f() } }", "an unknown bank is mapped here")
    err(b + "bank 9..9 { var a: u8 }\nfn main() { }", "is empty")
    err(b + "bank 8..10 { table a: u8[1] = [1] }\nfn main() { }", "can only have")
    err(b + "bank 8..10 { fn f() { } }\nfn main() { }", "can only have")
    err(b + "bank 1..4 { var a: u8 }\nfn main() { }", "no bank 2 to use")
    err(b + "bank 30..33 { var a: u8 }\nfn main() { }", "no bank 32 to use")
    err(b + "bank 8..12 { var a: u8 }\nbank 10..14 { var c: u8 }\nfn main() { }", "overlap with 8..12 of 'a'")
    err("var n: u8 = 1\nfn main() { with bank n { } }", "bigger machine")


@test
def memory_sizes():
    """ram N: at least that much on every machine"""
    built = lambda head, target=None, ram=None: compiled(head + "\nfn main() { }", target, ram=ram).machine

    def fails(want, *a):
        try:
            built(*a)
        except CompileError as x:
            assert want in x.msg, x.msg
            print("   ", x.line, x.msg)
            return
        raise AssertionError("expected an error: " + want)

    for head, options, want in (
        ("target pentagon", (), "pentagon128"),
        ("target scorpion", (), "scorpion256"),
        ("target kay\nram 128", (), "kay256"),
        ("ram 512\ntarget pentagon, scorpion, kay, evo, tsconf", (), "pentagon512"),
        ("target pentagon, scorpion, kay, evo, tsconf\nram 512", ("scorpion",), "scorpion1024"),
        ("target pentagon, scorpion, kay, evo, tsconf\nram 512", ("evo",), "evo"),
        ("target pentagon, scorpion, kay, evo, tsconf\nram 512", ("tsconf",), "tsconf"),
        ("target pentagon\nram 128, 512, 1024", (), "pentagon128"),
        ("target pentagon\nram 128, 512, 1024", (None, 1024), "pentagon1024"),
        ("target pentagon\nram 128, 512, 1024", ("pentagon512",), "pentagon512"),
        ("target pentagon, scorpion\nram 128, 512", ("scorpion", 512), "scorpion1024"),
        ("target pentagon, scorpion\nram 128, 512", ("scorpion", 1024), "scorpion1024"),
        ("target scorpion\nram 128, 256", (None, 256), "scorpion256"),
        ("target 48, 128\nram 48, 128", (None, 128), "128"),
        ("target 128, pentagon\nram 128, 512", (None, 512), "pentagon512"),
        ("target pentagon512, scorpion\nram 1024", (), "pentagon512"),
        ("ram 48", (), "48"),
    ):
        assert built(head, *options) == want, (head, options, want)
    fails("needs 2048K, and the target profi has at most 1024K", "target pentagon, profi\nram 2048")
    fails("needs 128K, and the target 48 has at most 48K", "target 48, 128\nram 128")
    fails("not for 1024K, only for pentagon128, pentagon512", "target pentagon\nram 128, 512", None, 1024)
    fails("not for 'scorpion' with 512K, only for pentagon128, pentagon512", "target pentagon\nram 128, 512", "scorpion", 512)
    fails("unknown target 'pentagon300'", "target pentagon300")
    fails("already a ram line", "target pentagon\nram 128\nram 512")
    fails("inside when", "target pentagon\nwhen 1 { ram 512 }")
    fails("sizes in K", "target pentagon\nram big")
    fails("no bank 9 to use on the Pentagon 128K: 0, 1, 3, 4, 6, 7 (", "target pentagon\nram 128, 512\nbank 9 { var a: u8 = 0 }")
    src = """target pentagon, scorpion
ram 128, 512
when BANKS > 8 { bank 9 { table t: u8[1] = [9] } } else { table t: u8[1] = [1] }
when MACHINE == SCORPION { const M = 2 } else when MACHINE == PENTAGON { const M = 1 }
var x: u8[3]
fn main() {
    x[0] = M
    if BANKS > 8 { with bank 9 { x[1] = t[0] } } else { x[1] = t[0] }
    x[2] = BANKS
}"""
    for target, ram, want in (("pentagon", 128, [1, 1, 8]), ("pentagon", 512, [1, 9, 32]), ("scorpion", 128, [2, 9, 16]), ("scorpion", 512, [2, 9, 64])):
        c = compiled(src, target, ram=ram)
        e = Emu(c)
        assert e.run(3, c.syms["finished"]) is not None and list(e.peek(c.syms["_x"], 3)) == want, (target, ram)


@test
def command_line():
    import subprocess, tempfile, os

    with tempfile.TemporaryDirectory() as d:
        run = lambda *a: subprocess.run([os.path.abspath(BRIGHT), *a], cwd=d, capture_output=True, text=True)
        open(d + "/g.bri", "w").write("target 48, 128, scorpion256\nconst N = 1\nvar x: u8 = N\nfn main() { x = N }\n")
        new = lambda: {f for f in os.listdir(d) if f != "g.bri" and (os.remove(f"{d}/{f}") or True)}
        assert run("g.bri").returncode == 0 and new() == {"g.asm", "g.z80", "g.tap", "g.map"}
        assert run("g.bri", "--sna").returncode == 0 and new() == {"g.asm", "g.z80", "g.sna", "g.tap", "g.map"}
        assert run("g.bri", "--target", "scorpion256").returncode == 0
        assert new() == {"g-scorpion256.asm", "g-scorpion256.z80", "g-scorpion256.map"}
        assert run("g.bri", "--target", "all", "--set", "N=5", "-o", "z").returncode == 0
        assert "ld a,5" in open(d + "/z-128.asm").read()
        assert new() == {"z" + x for x in (".asm", ".z80", ".tap", ".map", "-128.asm", "-128.z80", "-128.map",
                                          "-scorpion256.asm", "-scorpion256.z80", "-scorpion256.map")}  # fmt: skip
        assert run("g.bri", "--asm-only").returncode == 0 and new() == {"g.asm"}
        for head, want in (("target scorpion, pentagon\nram 128, 512", ("", "-scorpion1024", "-pentagon128", "-pentagon512")), ("target pentagon, scorpion", ("", "-scorpion"))):
            open(d + "/g.bri", "w").write(head + "\nfn main() { }\n")
            assert run("g.bri", "--target", "all").returncode == 0
            assert new() == {"g" + w + x for w in want for x in (".asm", ".z80", ".map")}
        open(d + "/g.bri", "w").write("target pentagon, scorpion\nram 128, 512\nfn main() { }\n")
        assert run("g.bri", "--target", "all", "--ram", "512").returncode == 0
        assert new() == {"g" + w + x for w in ("-pentagon512", "-scorpion1024") for x in (".asm", ".z80", ".map")}
        for bad in (["g.bri", "--ram", "big"], ["g.bri", "--ram", "2048"], ["g.bri", "--target", "tr-dos"], ["g.bri", "--set", "Q=1"], ["g.bri", "--wrong"], ["g.bri", "-o"]):
            r = run(*bad)
            assert r.returncode and r.stderr and not new(), bad


def all_errors(src):
    try:
        compiled(src)
    except CompileError as x:
        return [(line, msg) for _, line, msg in x.all]
    return []


@test
def enums():
    e = go("""enum Kind { NONE, HERO, MOTH = 5, CRAB
  TOAD, LAST = TOAD }
enum Big { SMALL = 3, HUGE = 300 }
struct Actor { kind: Kind, size: Big }
const AFTER = CRAB + 1
var a: Actor
var names: u8[len(Kind)]
var out: u8[8]
fn set(k: Kind) { a.kind = k }
fn main() {
  set(TOAD)
  a.size = HUGE
  out[0] = a.kind
  out[1] = len(Kind)
  out[2] = sizeof(names)
  out[3] = sizeof(Actor)
  out[4] = AFTER
  out[5] = a.size.hi
  match a.kind { NONE { out[6] = 1 }  TOAD { out[6] = 2 } else { out[6] = 3 } }
  var k: Kind = HERO
  out[7] = sizeof(k) + sizeof(u16) + sizeof(Big) + k
}""")
    assert list(e.peek(e.c.syms["_out"], 8)) == [7, 8, 8, 3, 7, 1, 2, 6]
    m = "\nfn main() { }"
    err("enum A { X, Y }\nenum B { Y }" + m, "'Y' is defined twice")
    err("enum A { X = -1 }\nvar v: A = 0" + m, "whole numbers from 0")
    err("enum A { }" + m, "no names")


@test
def signed_print():
    rom = open(__import__("os").path.dirname(__import__("zx").__file__) + "/roms/Spectrum48.rom", "rb").read()
    rng = random.Random(12)
    src, d = font_text("f", 5, 7, "0123456789 -", rng)
    cases = [("i8", v) for v in (-128, -3, 0, 7, 127)] + [("i16", v) for v in (-32768, -1234, -1, 32767)]
    body, want = "", [["0"] * 256 for _ in range(192)]
    row = 0
    for ty, v in cases:
        n = rng.randrange(1, 6)
        body += f"  {ty[1:] == '8' and 'b' or 'w'} = {v}\n  print {ty[1:] == '8' and 'b' or 'w'} at 1, {row} digits {n} font f\n"
        stamp(want, d, "- "[v >= 0] + f"{abs(v):05}"[-n:], 8, row * 8)
        row += 1
    body += f"  print -42 at 1, {row} font f\n"
    stamp(want, d, "-00042", 8, row * 8)
    e = go(src + "var b: i8 = 0\nvar w: i16 = 0\nfn main() {\n  fill($4000, 6144, 0)\n" + body + "}")
    assert picture(e) == ["".join(r) for r in want]
    c = compiled("var b: i8 = -7\nfn main() { print b at 0, 0 }")
    e = Emu(c)
    e.m.set_memory_block(0, rom)
    assert e.run(9, c.syms["finished"]) is not None
    for i, ch in enumerate("-00007"):
        assert [e.peek(0x4000 + i + 256 * k) for k in range(8)] == list(rom[0x3C00 + ord(ch) * 8 :][:8])
    no_minus, _ = font_text("g", 8, 8, "0123456789", rng)
    err(no_minus + "var b: i8 = 0\nfn main() { print b at 0, 0 font g }", "no '-'")


@test
def asserts():
    go(
        'struct S { a: u8, b: u16 }\nassert sizeof(S) == 3\nconst N = 4\nfn main() { assert N * 2 == 8, "N"\n unroll 3 as i { assert i < 3 } }'
    )
    err('struct S { a: u8 }\nassert sizeof(S) == 3, "S grew"\nfn main() { }', "S grew (1 == 3)")
    err("fn main() { unroll 3 as i { assert i < 2 } }", "assert failed (2 < 2)")
    err("var x: u8 = 0\nfn main() { assert x == 0 }", "known at compile time")


@test
def every_error_at_once():
    # each line marked with ! has one mistake; nothing else may be reported
    for src in (
        """const A = 3 +   // !
var x: u8 = 0
fn one() {
  x = = 3           // !
  if x > 3 {
    border )        // !
    x = 1 ` 2       // !
  }
  x = 2
}
table t: u8[2] = [1, 2   // !
var z: u8 = 0
fn main() { one() }
""",
        """fn f() {
  border 1
fn main() {       // !
  f()
  loop { wait }   // !
}
""",
        """const A = B         // !
const C = 5 / 0     // !
var x: u9 = 0       // !
var y: u8 = 1
var y: u8 = 3       // !
struct S { a: Q }   // !
fn f(a: u7) { }     // !
fn main() { }
""",
        """var y: u8 = 300              // !
table t: u8[3] = [1, 2]      // !
assert 1 == 2                // !
fn main() { y = t[0] }
""",
        """var x: u8 = 0
var w: u16 = 0
fn helper(a: u8) -> u8 {
  var z = nothing + 1        // !
  x = z
  var more = z + 1
  x = more
  return w                   // !
}
inline fn paste(a: u8) -> u8 {
  x = missing                // !
  return a + 1
}
fn main() {
  var q = helper(1, 2)       // !
  x = q
  x = helper(1) + paste(3) + paste(4)
  if nothing > 3 {
    x = w                    // !
  } else {
    border w                 // !
  }
  while x > lost { x = 300 } // !
  print x at 1, 2 digits 9   // !
  loop { break }
  return
  x = 1                      // !
  x = 2
}
""",
    ):
        want = [i + 1 for i, l in enumerate(src.split("\n")) if "!" in l]
        got = all_errors(src)
        if src.startswith("var x: u8 = 0\nvar w"):
            want.insert(want.index(15) + 1, 18)  # "nothing" again: only reported the first time
            want.remove(18)
        assert [l for l, _ in got] == want, (want, got)
    err("fn main() { border key() }", "key() takes 1 argument, got 0")
    err("sprite s 8 by x { }\nfn main() { }", "the height must be a whole number")
    go("fn main() {\nvar x: u8 = 1\nconst Y = 2\nassert Y == 2\nborder x + Y\n}")  # not indented
    many = "fn main() {\n" + "".join(f"  border q{i}\n" for i in range(50)) + "}"
    assert len(all_errors(many)) == 20
    two = "fn a() budget 5 { border 1 }\nfn b() budget 5 { border 2 }\nfn main() { a()\n b() }"
    assert [l for l, _ in all_errors(two)] == [1, 2]


@test
def warnings():
    src = """enum K { P, Q, R }                         //
const UNUSED = 1
var never: u8 = 0                          // never is never used
var written: u8 = 0                        // written gets a value but is never read
var hardware: u8 at $5B00
var _quiet: u8 = 0
var counted: u8 = 0
var in_asm: u8 = 0
table data: u8[2] = [1, 2]                 // table data is never used
sprite dot 8 by 1 { "########" }           // sprite dot is never used
sprite used 8 by 1 frames 2 { "########" "........" }
fn lonely() { border 1 }                   // lonely() is never called
fn shared(a: u8, b: u8) { border a }       // parameter b is never used
fn _spare() { }
when BANKS > 8 { fn big() { special() } }
fn special() { border 3 }
fn main() {
  var idle: u8 = 1                         // idle is never used
  var set: u8 = 1                          // set gets a value but is never read
  set = 2
  var _ = in(31)
  written = 3
  hardware = 3
  counted += 1
  border counted
  asm { ld a,({in_asm}) }
  shared(1, 2)
  draw used[0] at 0, 0 set
  match counted {                          // match does not handle Q, R of enum K
    P { border 1 }
  }
  match counted { P { border 1 } else { } }
  match counted { 0 { border 1 } }
}
"""
    c = compiled(src)
    want = [
        (i + 1, l.split("// ")[1]) for i, l in enumerate(src.split("\n")) if "// " in l and l.split("// ")[1].strip()
    ]
    got = [(line, msg) for _, line, msg in c.warnings]
    assert len(got) == len(want) and all(g[0] == w[0] and g[1].startswith(w[1].strip()) for g, w in zip(got, want)), got


@test
def match_ranges():
    src = """
var a: u8[256]
var b: u8[256]
var c: i8[256]
fn f(v: u8) -> u8 {
    match v {
        16..21 { return 1 }
        3 { return 2 }
        22, 24..30, 200..255 { return 3 }
        0..2 { return 4 }
        else { return 5 }
    }
}
fn g(v: u8) -> u8 {
    match v {
        10 { return 1 }
        11..14 { return 2 }
        15 { return 3 }
        16..17 { return 4 }
        18, 21 { return 5 }
        19..20 { return 6 }
        else { return 7 }
    }
}
fn h(v: i8) -> i8 {
    match v {
        -3..2 { return -1 }
        else { return 1 }
    }
}
fn main() {
    for i in 0..256 {
        a[i] = f(i)
        b[i] = g(i)
        c[i] = h(i8(i))
    }
}"""
    e = go(src)
    f = lambda v: (
        1 if 16 <= v <= 21 else 2 if v == 3 else 3 if v == 22 or 24 <= v <= 30 or v >= 200 else 4 if v < 3 else 5
    )
    g = lambda v: {10: 1, 11: 2, 12: 2, 13: 2, 14: 2, 15: 3, 16: 4, 17: 4, 18: 5, 21: 5, 19: 6, 20: 6}.get(v, 7)
    assert list(e.peek(e.c.syms["_a"], 256)) == [f(v) for v in range(256)]
    assert list(e.peek(e.c.syms["_b"], 256)) == [g(v) for v in range(256)]
    assert list(e.peek(e.c.syms["_c"], 256)) == [255 if v >= 253 or v <= 2 else 1 for v in range(256)]
    err("fn main() { match in(1) { 5..2 { } } }", "not in order")
    err("fn main() { match in(1) { 1..4 { } 3 { } } }", "case 3 appears twice")


@test
def loops_with_labels():
    src = """
var out: u8[40]
fn main() {
    var n = 0
    outer: for i in 0..10 {
        repeat 5 as j {
            if j == 2 && i != 4 { continue outer }
            if i == 7 { break outer }
            out[n] = i * 16 + j
            n += 1
        }
    }
    again:
    loop {
        var k = 0
        while k < 9 {
            k += 1
            if k == 3 { break again }
            inner: loop { break }
        }
    }
    out[39] = n
}"""
    e = go(src)
    want = []
    for i in range(10):
        for j in (5, 4, 3, 2, 1):
            if j == 2 and i != 4:
                break
            if i == 7:
                break
            want.append(i * 16 + j)
        if i == 7:
            break
    got = list(e.peek(e.c.syms["_out"], 40))
    assert got[: len(want)] == want and got[39] == len(want), got
    err("fn main() { loop { break there } }", "no loop with the label 'there'")
    err("fn main() { x: border 1 }", "must stand before loop")
    err("fn main() { x: loop { critical { break x } } }", "critical")


@test
def lists_behind_pointers():
    src = """
struct Box { w: u8, h: u8 }
struct Room { id: u8, boxes: Box*, exits: u8*, name: u8* }
table bytes: u8*[3] = [[1, 2, 3], [4, 5], "six"]
table rooms: Room[2] = [[7, [[1, 2], [3, 4]], [9, 0], "hall"], [8, [[5, 6]], [0], "attic"]]
table one: Box*[2] = [[11, 12], [13, 14]]
var out: u8[16]
fn main() {
    for i in 0..3 { out[i] = bytes[i][1] }
    var r: Room* = &rooms[0]
    out[3] = r.boxes[1].h
    out[4] = r.exits[0]
    r += sizeof(Room)
    out[5] = r.boxes[0].w
    out[6] = r.name[4]
    out[7] = one[1].h
    out[8] = r.id
}"""
    e = go(src)
    assert list(e.peek(e.c.syms["_out"], 9)) == [2, 5, ord("i"), 4, 9, 5, ord("c"), 14, 8]
    err("var v: u8*[1] = [[1, 2]]\nfn main() { border v[0][0] }", "can only be in a table")


@test
def named_bits():
    src = """
bits Flags { near, ignored, moves = 4, solid, deadly = 7 }
struct Obj { pad: u8, flags: Flags, other: u8 }
table start: Obj[2] = [[0, Flags.near | Flags.deadly, 0], [0, 0, 0]]
var a: Obj
var g: Flags = Flags.moves
var out: u8[20]
fn work(o: Obj*, v: u8) {
    out[0] = o.flags
    o.flags.solid = 1
    o.flags.near = 0
    out[1] = o.flags
    if o.flags.solid { out[2] = 1 }
    if !o.flags.near && o.flags.deadly { out[3] = 1 }
    o.flags.moves = v > 5
    out[4] = o.flags
    o.flags.moves = v > 50
    out[5] = o.flags
    o.flags.ignored ^= 1
    out[6] = o.flags
    out[7] = o.flags.solid
    out[8] = o.flags.moves
}
fn main() {
    copy(&a, &start[0], sizeof(Obj))
    work(&a, in(1) & 0 + 9)
    g.near = 1
    var l: Flags = g
    l.deadly = 1
    g.moves = 0
    out[9] = g
    out[10] = l
    if l.deadly && l.near { out[11] = 1 }
    out[12] = Flags.solid
    unroll 2 as i { l.solid = i }
    out[13] = l
}"""
    src = src.replace("in(1) & 0 + 9", "9")
    e = go(src)
    got = list(e.peek(e.c.syms["_out"], 14))
    assert got == [0x81, 0xA0, 1, 1, 0xB0, 0xA0, 0xA2, 1, 0, 1, 0x91, 1, 32, 0xB1], [hex(x) for x in got]
    assert "set 5," in e.c.asm()
    err("bits F { a }\nvar v: F\nfn main() { v.b = 1 }", "bits F has no 'b'")
    err("bits F { a }\nvar v: F\nfn main() { v.a = 2 }", "a bit is 0 or 1")
    err("bits F { a = 8 }\nvar v: F\nfn main() { v.a = 1 }", "bits 0 to 7")


@test
def function_pointers():
    src = """
struct Obj { x: u8, act: fn(Obj*), count: u16 }
var objs: Obj[3]
var out: u8[8]
var words: u16[2]
var seed: u16 = 5
fn left(o: Obj*) {
    o.x -= 1
    if o.x == 0 { o.act = right }
}
fn right(o: Obj*) {
    o.x += 1
    o.count += seed
    if o.x == 4 { o.act = left }
}
fn stay(o: Obj*) { o.count = words_of(o.x, 700) }
fn words_of(a: u8, b: u16) -> u16 { return b + a }
table ops: fn(u8, u8) -> u8[3] = [plus, minus, plus]
fn plus(a: u8, b: u8) -> u8 { return a + b }
fn minus(a: u8, b: u8) -> u8 { return a - b }
fn wide(a: u16, b: u8*) -> u16 { return a + b[1] }
var f: fn(u16, u8*) -> u16
fn main() {
    for o in objs { o.x = 2
        o.act = left }
    objs[2].act = stay
    repeat 9 {
        for o in objs {
            o.act(o)
        }
    }
    for i in 0..3 { out[i] = ops[i](i * 10, 3) }
    f = wide
    out[7] = 9
    words[0] = f(1000, &out[6])
    var h = f
    if h == wide { words[1] = h(words[0] + 1, &out[6]) + 1 }
}"""
    e = go(src)
    o = list(e.peek(e.c.syms["_objs"], 15))
    x, d = 2, -1
    n = 0
    for _ in range(9):
        x += d
        if d > 0:
            n += 5
        d = 1 if x == 0 else -1 if x == 4 else d
    assert o[0] == o[5] == x and o[3] | o[4] << 8 == n, (o, x, n)
    assert o[13] | o[14] << 8 == 702
    assert list(e.peek(e.c.syms["_out"], 3)) == [3, 7, 23]
    w = e.peek(e.c.syms["_words"], 4)
    assert w[0] | w[1] << 8 == 1009 and w[2] | w[3] << 8 == 1020
    err("var f: fn(u8)\nfn a() { }\nfn main() { f = a }", "the left side is fn(u8), this is fn()")
    err("var f: fn(u8)\nfn main() { f(1) }", "never" if False else "is ever used as a value")
    err("fn a() { g() }\nvar g: fn() = a\nfn main() { g() }", "recursion")
    err("var x: u8\nfn main() { x(1) }", "not a function")
    err("inline fn a() { }\nvar g: fn() = a\nfn main() { g() }", "inline function has no address")
    err(
        "fn a() { critical { border 1 } }\nvar g: fn() = a\nfn main() { critical { g() } }", "turns interrupts on again"
    )


@test
def small_things():
    src = """
var out: u8[8]
var words: u16[4]
var where: u8* = &data
table data: u8[6] = [10, 20, 30, 40, 50, 60]
var pp: u8*[2]
inline fn pick(p: u8*, n: u8) -> u8 {
    var q = p
    q += n
    return *q
}
inline fn wide(a: u8) -> u16 {
    var t: u16 = a
    t = t * 3
    return t + 1
}
fn main() {
    var n: u8 = 2
    var p: u8* = &data
    p += n
    out[0] = *p
    where += n
    where += n
    where -= n
    out[1] = *where
    out[2] = pick(&data, n + 3)
    pp[1] = &data[4]
    var i = 1
    pp[i] -= n
    out[3] = *pp[i]
    var s: i8 = -1
    p += s
    out[4] = *p
    words[0] = wide(200) + wide(n)
    repeat 20 { out[5] |= refresh()
        out[6] ^= refresh() }
}"""
    e = go(src)
    assert list(e.peek(e.c.syms["_out"], 5)) == [30, 30, 60, 30, 20]
    w = e.peek(e.c.syms["_words"], 2)
    assert w[0] | w[1] << 8 == 601 + 7
    assert e.peek(e.c.syms["_out"], 6)[5]
    err(
        "inline fn a(x: u8) -> u8 { if x == 1 { return 2 }\n return 3 }\nfn main() { border a(in(1)) }",
        "only be its last",
    )


def loose_model(buf, lines, rows, x, y, flip):
    """What drawing a loose sprite should do to a buffer of 32 bytes per line."""
    if flip & 128:
        rows = rows[::-1]
    if flip & 64:
        rows = [r[::-1] for r in rows]
    top = y if y < lines else y - 256
    for i, r in enumerate(rows):
        if 0 <= top + i < lines:
            for j, ch in enumerate(r):
                if ch != ".":
                    a, bit = (top + i) * 32 + (x + j) // 8, 128 >> (x + j) % 8
                    buf[a] = buf[a] & ~bit | (bit if ch == "#" else 0)


@test
def loose_sprites():
    rnd = random.Random(5)
    sizes = [(8, 5), (24, 24), (40, 1), (16, 31), (32, 28)]
    art = [["".join(rnd.choice("#.o") for _ in range(w)) for _ in range(h)] for w, h in sizes]
    sprites = "\n".join(
        f"sprite s{i} {w} by {h} loose {{\n" + "\n".join(f'"{r}"' for r in art[i]) + "\n}"
        for i, (w, h) in enumerate(sizes)
    )
    for lines, place, flips in ((192, "", True), (256, "memory { shifts $E000 }", True), (100, "", False)):
        src = f"""{place}
var which: u8
var x: u8
var y: u8
var f: u8
var buf: u8[{lines * 32}] at $6000
table pics: u8*[5] = [s0, s1, s2, s3, s4]
{sprites}
fn main() {{
    var i in d = which
    draw *pics[i] at x, y mask to buf {"flip f" if flips else ""}
    border i
}}"""
        c = compiled(src)
        e = Emu(c, irq=False)
        clean = bytes(rnd.randrange(256) for _ in range(lines * 32))
        want = bytearray(clean)
        e.m.memory[0x6000 : 0x6000 + len(want)] = clean
        store = bytearray(e.m.memory)
        for n in range(150):
            k = rnd.randrange(5)
            w, h = sizes[k]
            right = 256 - w  # the last place where it fits
            v = [
                k,
                rnd.choice((right, right - rnd.randrange(9), rnd.randrange(right))),
                rnd.randrange(256),
                rnd.choice((0, 64, 128, 192)) if flips else 0,
            ]
            e = Emu(c, irq=False)
            e.m.memory[:] = store
            for name, val in zip(("which", "x", "y", "f")[: 3 + flips], v):
                e.m.memory[c.syms["_" + name]] = val
            assert e.run(20, c.syms["finished"]) is not None
            loose_model(want, lines, art[k], v[1], v[2], v[3])
            got = bytes(e.m.memory[0x6000 : 0x6000 + len(want)])
            assert got == bytes(want), (
                lines,
                n,
                v,
                [(i // 32, i % 32, got[i], want[i]) for i in range(len(want)) if got[i] != want[i]][:12],
            )
            store = bytearray(e.m.memory)  # the sprites stay turned
    err('sprite s 12 by 1 loose {\n"............"\n}\nfn main() { }', "multiple of 8")
    err(
        'var b: u8[6144] at $6000\nsprite s 8 by 1 loose {\n"........"\n}\nfn main() { draw s at 1, 1 or to b }',
        "mask to BUFFER",
    )


@test
def interrupts_off():
    src = """
memory { interrupts off }
var out: u8[4]
struct T { a: u8, b: u8 }
var ts: T[3]
var us: T[3]
fn both(t: T*, u: T*) -> u8 { return t.a + u.b }
fn blank() { stack $5000 { push $1234 } }
var f: fn() = blank
fn main() {
    for t in ts { for u in us { u.b += 1
        t.a += both(t, u) } }
    f()
    critical { f() }
    out[0] = ts[2].a
}"""
    e = go(src)
    text = e.c.asm()
    assert not re.search(r"^ +ei$", text, re.M)
    assert e.peek(0x4FFE, 2) == b"\x34\x12"
    err("memory { interrupts off }\ninterrupt fn i() { }\nfn main() { }", "interrupts are off")


@test
def distances():
    src = """
var a: u8[256]
var b: u8[256]
var c: u8[256]
var k: u8 = 77
fn main() {
    for i in 0..256 {
        a[i] = distance(i, k)
        b[i] = abs(i8(i))
        c[i] = distance(100, i)
        if abs(i8(i - 5)) < 3 { c[i] = 0 }
    }
}"""
    e = go(src)
    assert list(e.peek(e.c.syms["_a"], 256)) == [abs(i - 77) for i in range(256)]
    assert list(e.peek(e.c.syms["_b"], 256)) == [min(i, 256 - i) for i in range(256)]
    small = {i for i in range(256) if abs((i - 5 + 128) % 256 - 128) < 3}
    assert list(e.peek(e.c.syms["_c"], 256)) == [0 if i in small else abs(100 - i) for i in range(256)]
    err("var x: u16\nvar y: u8\nfn main() { y = distance(x, 1) }", "two u8")


@test
def pointers_that_never_change():
    src = """
struct T { a: u8, b: u16 }
var ts: T[4]
var out: u8[4]
inline fn less_than(a: u8, b: u8) -> u8 {
    var limit = b
    return a < limit
}
fn main() {
    var t: T* = &ts[2]
    var s: T* = &ts[1]
    t.a = 7
    t.b = 1000
    s.a = t.a + 1
    s += sizeof(T)
    s.a += 1
    var n: u8 = 0
    for i in 0..10 {
        if i == 2 { continue }
        if less_than(7, i) { break }
        n += i
    }
    out[0] = n
}"""
    e = go(src)
    assert list(e.peek(e.c.syms["_ts"], 9)) == [0, 0, 0, 8, 0, 0, 8, 232, 3], list(e.peek(e.c.syms["_ts"], 9))
    assert e.peek(e.c.syms["_out"]) == 1 + 3 + 4 + 5 + 6 + 7
    assert re.search(r"ld \(_ts\+6\),a", e.c.asm())


@test
def equal_endings_are_shared():
    lines = "\n".join(f"    v{i} = {i}" for i in range(5))
    src = (
        "\n".join(f"var v{i}: u8" for i in range(5))
        + "\nvar x: u8 = 3\nvar out: u8[3]\n"
        + "".join(f"fn f{k}() {{\n    out[{k}] = x\n{lines}\n}}\n" for k in range(3))
        + "fn main() {\n    f0()\n    x = 4\n    f1()\n    x = 5\n    f2()\n    border 0\n}"
    )
    size = {}
    for small in (False, True):
        c = Compiler(src)
        c.small = small
        c.compile()
        e = Emu(c, irq=False)
        assert e.run(3, c.syms["finished"]) and list(e.peek(c.syms["_out"], 3)) == [3, 4, 5]
        assert [e.var(f"v{i}") for i in range(5)] == [0, 1, 2, 3, 4]
        size[small] = len(c.bytes["fixed"])
    assert size[True] < size[False] - 20, size


@test
def source_level_debugging():
    src = """target 128
var n: u8 = 0
inline fn twice(x: u8) -> u8 { return x + x }
bank 3 {
    fn far(x: u8) {
        n = twice(x) + 1  // LOGPOINT n=${b@(n)}
    }
}
fn main() {
    var i: u8 = 5
    with bank 3 { far(i) }
    n += 1
    draw_nothing()
}
fn draw_nothing() { border 2 }"""
    c = build(src)
    rows = [l.split("|") for l in c.sld().splitlines()]
    assert rows[0] == ["", "SLD.data.version", "1"]
    trace = {(int(r[4]), int(r[5])): int(r[1]) for r in rows if len(r) > 6 and r[6] == "T"}
    names = {r[7].split(",")[1]: (int(r[4]), int(r[5])) for r in rows if len(r) > 6 and r[6] == "L"}
    addr = c.syms
    page = lambda a, b=None: ((b if b is not None else {1: 5, 2: 2, 3: 0}[a >> 14]) * 2 + (a >> 13 & 1), a)
    assert names["n"] == page(addr["_n"]) and names["main"] == page(addr["_main"])
    assert names["far"] == page(addr["_far"], 3), names
    # every line with code is there, and instructions begin where the trace says
    assert {6, 11, 12} <= set(trace.values()), trace
    for (b, a), line in trace.items():
        code = c.bytes[3] if a >= 0xC000 else c.bytes["fixed"]
        assert 0 <= a - (0xC000 if a >= 0xC000 else c.org) < len(code)
    logs = [r for r in rows if len(r) > 6 and r[6] == "K"]
    assert len(logs) == 1 and logs[0][7] == "; LOGPOINT n=${b@(n)}" and int(logs[0][1]) == 6
    assert (int(logs[0][4]), int(logs[0][5])) in trace


@test
def debugger_knows_locals():
    src = """target 128
enum Kind { NONE, MOTH, CRAB = 7 }
struct Enemy { x: u8, kind: Kind, next: Enemy* }
var foes: Enemy[3]
var sum: u16 = 0
table rows: u16[5] split = |i| i * 1000
fn add(e: Enemy*, k: Kind) -> u8 {
    var old: Kind = e.kind
    e.kind = k
    return old
}
fn main() {
    const HALF = 4
    var fixed: u8 = 9
    var n: u8 in shadow b = add(&foes[1], CRAB)
    var m: u8 in mem = n + fixed
    sum += m
    sum = rows[n]
}"""
    c = build(src)
    d = json.loads(c.dbg())
    assert d["enums"] == {"Kind": {"NONE": 0, "MOTH": 1, "CRAB": 7}}
    assert d["structs"]["Enemy"] == {
        "size": 4,
        "fields": [["x", "u8", 0], ["kind", ["enum", "Kind"], 1], ["next", ["ptr", ["struct", "Enemy"]], 2]],
    }
    at = {v[0]: v[1:] for v in d["variables"]}
    assert at["foes"][0] == ["arr", 3, ["struct", "Enemy"]] and at["foes"][2] == c.syms["_foes"], at
    assert at["rows"][-1] == "split"
    lines = {}  # what is known at the beginning of each line
    trace = {}
    for l in c.sld().splitlines():
        r = l.split("|")
        if len(r) > 6 and r[6] == "T":
            trace.setdefault((int(r[4]), int(r[5])), int(r[1]))
    for page, a, scope, exact in d["ranges"]:
        if exact and (page, a) in trace:
            lines[trace[page, a]] = d["scopes"][scope]["fn"], {n: (t, p) for n, t, p in d["scopes"][scope]["locals"]}
    fn, names = lines[9]
    assert fn == "add" and names["k"][0] == names["old"][0] == ["enum", "Kind"] and names["k"][1], names
    fn, names = lines[17]
    assert fn == "main" and names["fixed"] == ("u8", 9) and names["n"] == ("u8", "b'"), names
    assert names["m"] == ("u8", {"at": c.syms["_main__m"]}), names
    fn, names = lines[10]
    assert names["k"][1] is None and names["old"][1], "k is not needed any more"


@test
def a_local_named_like_a_banked_global():
    src = """target 128
var out1: u16 = 0
var out2: u8 = 0
var ticks: u8 = 0
interrupt fn tick() { ticks += 1 }
bank 1 { table there: u8[_] = [11, 12] }
bank 3 { table other: u8[_] = [33, 34] }
fn sum(there: u8*) -> u8 { return there[0] + there[1] }
fn plain(a: u8) -> u8 {
    if a > 3 {
        var other = a + 1
        return other
    }
    for ticks in 0..3 { a += ticks }
    return a
}
fn both(a: u8) -> u8 {
    if a > 3 {
        var there: u8 = a
        return there
    }
    return there[1]
}
fn main() {
    with bank 1 {
        out1 += sum(&there) + plain(1)
        out2 += both(1) + both(9)
    }
    with bank 3 { out1 += sum(&other) + plain(8) }
    critical { out1 += plain(1) }
}"""
    c = build(src)
    made = sorted(i.label for i in c.order)
    assert made == ["_both_b1", "_main", "_plain", "_sum", "_tick"], made
    e = Emu(c)
    e.run(20, c.syms["finished"])
    assert e.var("out1", 2) == 23 + 4 + 67 + 9 + 4 and e.var("out2") == 21, (e.var("out1", 2), e.var("out2"))


@test
def a_local_named_like_a_function_or_font():
    src = """font tiny 8 by 1 { "A"
 "#..#.#.#" }
var r: u8 = 0
var got: u8 = 0
fn far() { r += 40 }
fn call(f: fn()) { f() }
fn main() {
    if r == 0 {
        var far: u8 = 1
        var tiny: u8 = 2
        r = far + tiny
    }
    call(far)
    var p: u8* = tiny
    got = p[65]
}"""
    e = go(src)
    assert e.var("r") == 43 and e.var("got") == 0b10010101, (e.var("r"), e.var("got"))


@test
def fonts_without_a_space():
    letters = "\n".join(['"AB"'] + ['"######## #..#..#."'] * 8)
    src = f'font f 8 by 8 {{\n{letters}\n}}\nfn main() {{ print "A B" at 0, 0 font f }}'
    e = go(src)
    assert [e.peek(0x4000 + i) for i in range(3)] == [255, 0, 0b10010010]


def lines(src):
    """Two spaces stand for a new line"""
    return src.replace("  ", "\n")


def between(e, frames=3):
    """The T-states between writes to the border, and the time in its frame of each"""
    m, times = e.m, []
    m.set_output_callback(lambda port, v: times.append((e.frames, 69888 - m.ticks_to_stop)) if port & 255 == 254 else None)
    e.run(frames)
    return [(b[0] - a[0]) * 69888 + b[1] - a[1] for a, b in zip(times, times[1:])], times


@test
def exact_times():
    """The time between "border 1" and "border 2" is 18T for the second one, and what is between them."""
    body = """
        var y: u8 = x
        repeat 3 {
            if y > 200 { v[1] = y } else if y & 1 == 0 { y += 5 }
            for i in 0..20 step 4 { if v[i] != y { v[i] = y } }
        }
        if y > 2 && y < 90 || x == 255 { v[7] = 1 }
        if (y == 7 || z > 300 || z == 5) && x != 60 { v[8] = u8(y > 5) }
        match y { 5, 50, 100..110 { v[4] = 1 }  9 { v[4] = 3 } }
        z += 1000
        z += 100
        match y { 1, 3 { v[0] = 9 }  4..90 { v[2] = y  v[3] = y }  else { } }
        for e in v { *e += y }
        copy(&v, &w, 7)
        repeat 300 { y += 1 }
        small()
    """
    for size in (1, 40):  # the second one needs long jumps
        src = f"""var x: u8 = 0
            var z: u16 = 0
            var v: u8[24]
            var w: u8[24]
            var sum: u8 = 0
            inline fn small() {{ if x == 7 {{ sum = 1 }} }}
            fn main() {{ border 1
                exact 60000 {{ {body.replace("y += 5", "y += 5" + "  sum = y  v[5] = sum" * size)} }}
                border 2 }}"""
        c = build(lines(src))
        for x in (0, 1, 2, 3, 7, 60, 201, 255):
            e = Emu(c)
            e.m.memory[c.syms["_x"]] = x
            assert between(e)[0] == [60000 + 18], (size, x, between(e)[0])
    for n in (4, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17, 18, 33, 34, 35, 36, 37, 38, 39, 40, 41, 45, 50, 100, 4097, 4099, 5000):
        assert between(Emu(build(f"fn main() {{ border 1\n exact {n} {{ }}\n border 2 }}")))[0] == [n + 18], n
    f = "fn f(n: u8) { exact 700 { if n > 3 { v = n } } }"  # a function with a known time can be called
    e = Emu(build(f"var v: u8 = 9\n{f}\nfn main() {{ border 1\n exact 2000 {{ f(v)\n f(1) }}\n border 2 }}"))
    assert between(e)[0] == [2018] and e.var("v") == 9
    err("fn main() { exact 20 { repeat 5 { border 1 } } }", "more than 20")
    err("fn main() { exact 20 { border 1 } }", "2T are too few to wait")
    err("var v: u8 = 9\nfn main() { exact 900 { repeat v { border 1 } } }", "number of turns")
    err("var v: u8 = 9\nfn main() { exact 900 { while v != 0 { v -= 1 } } }", "number of turns")
    err("var v: u8 = 9\nfn main() { exact 900 { repeat 5 { if v == 0 { break } } } }", "end early")
    err("var v: u8 = 9\nfn main() { loop { exact 900 { if v == 0 { break } } } }", "without undoing it")
    err("var v: i8 = 9\nfn main() { exact 900 { v = i8(abs(v)) } }", "no place inside the expression")
    err("var v: u8 = 9\nfn f() { v = 1\n if v > 2 { v = 7 } }\nfn main() { exact 900 { f() } }", "does not always take the same time")


@test
def even_times():
    """On the Scorpion every instruction begins at an even T-state, which the emulator does not know"""

    def time(c, **values):
        e = Emu(c, irq=False)
        for n, v in values.items():
            e.m.memory[c.syms["_" + n]] = v
        for a in range(c.org, c.org + len(c.bytes["fixed"])):
            e.m.set_breakpoint(a)
        t, seen = 0, []
        while len(seen) < 2:
            n = len(e.ports)
            pc, e.m.ticks_to_stop = e.m.pc, 1000
            e.m.clear_breakpoint(pc)
            e.m.run()  # one instruction
            e.m.set_breakpoint(pc)
            took = 1000 - e.m.ticks_to_stop
            t += (took + 1) & ~1
            if e.peek(pc, 2) == b"\xed\xb0":  # ldir ran to its end here: 21T for each byte but the last
                t += took // 21
            seen += [t] * len([p for p, v in e.ports[n:] if p & 255 == 254])
        return seen[1] - seen[0]

    for n in (4, 8, 10, 12, 14, 16, 18, 20, 30, 34, 36, 38, 40, 42, 44, 100, 102, 4100, 5000, 30002):
        assert time(build(f"target scorpion256\nfn main() {{ border 1\n exact {n} {{ }}\n border 2 }}")) == n + 20, n
    c = build(lines("""target scorpion256, 48
        var x: u8 = 0  var v: u8[9]  var w: u8[9]
        fn f(a: u8) { exact 900 { if a > 3 && a != 9 { v[3] = a } } }
        fn main() { border 1  exact 9000 {
            repeat 5 { if x & 1 != 0 { v[1] += x } else if x > 8 { x = 3 } }
            match x { 0, 7 { v[2] = 1 }  1..6 { v[2] = 3  v[4] = 9 } }
            copy(&w, &v, 9)  f(x)
        }  border 2 }"""))
    assert {time(c, x=x) for x in (0, 1, 2, 7, 9, 10, 200)} == {9020}
    for n, m in ((6, "2T are too few"), (9, "1T are too few")):
        err(f"target scorpion256\nvar a: u8 = 1\nfn main() {{ exact {n} {{ }} }}", "too few")


@test
def waiting_for_the_beam():
    body = "loop { wait frame  if n > 3 { n = 0 }  wait until 9000  border 2 }"
    src = lines(f"var n: u8 = 0\ninterrupt fn i() {{ n += 1 }}\nfn main() {{ {body} }}")
    err(src, "no place inside")
    e = Emu(build(src.replace("if n > 3 { n = 0 }", "exact 500 { if n > 3 { n = 0 } }")))
    gaps, times = between(e, 9)
    # the emulator takes up to 3T to notice the interrupt, and 19T for it before the clock of the frame starts
    assert len(times) >= 7 and all(abs(g - 69888) <= 3 for g in gaps[1:]), gaps
    assert all(9000 + 18 - 22 <= t <= 9000 + 18 + 3 for _, t in times), times
    err("fn main() { wait frame\n wait until 9000 }", "needs an interrupt fn")
    err("var n: u8 = 0\ninterrupt fn i() { n += 1 }\nfn main() { wait until 9000 }", "wait frame")
    err("var n: u8 = 0\ninterrupt fn i() { n += 1 }\nfn main() { wait frame\n loop { wait until 9000 } }", "several ways")
    err("var n: u8 = 0\ninterrupt fn i() { n += 1 }\nfn main() { wait frame\n wait until 40 }", "already")
    err("var n: u8 = 0\ninterrupt fn i() { if n > 1 { n = 0 } else { n += 1 } }\nfn main() { wait frame\n wait until 9000 }", "always takes the same time")
    err("fn main() { wait frame\n wait until 90000 }", "T-states")
    for target, line in (("48", 224), ("128", 228), ("plus3", 228), ("pentagon128", 224), ("scorpion256", 224), ("kay256", 224), ("profi", 224), ("atm2", 224), ("evo", 224)):
        Compiler(f"target {target}\nconst A = LINE_T\nvar a: u8 = 0\nassert A == {line} && SCREEN_T > 12000 && FRAME_T > 69000\nfn main() {{ a = A\n print LINE_T at 1, 1 digits 3 }}", "t.bri").compile()


@test
def moving_the_stack():
    """sp = address, all pairs with pop and push, and one line of the multicolour example in 224T."""
    pairs = ["hl", "de", "bc", "shadow hl", "shadow de", "shadow bc", "ix", "iy"]
    pop = "\n".join(f"var v{i}: u16 in {p} = pop()" for i, p in enumerate(pairs))
    push = "\n".join(f"push v{i}" for i in reversed(range(8)))
    src = f"""table a: u8[32] = |i| i * 7
        table at: u8*[2] = [&a, &a + 16]
        var to: u8[64]
        interrupt fn frame() {{ }}
        fn main() {{ stack &a {{ unroll 2 as y {{ exact 224 {{ sp = at[y]
            {pop}
            sp = &to + 16 + y * 32
            {push} }} }} }} }}"""
    c = build(src)
    e = Emu(c)
    e.run(1)
    got = e.peek(c.syms["_to"], 64)
    want = bytes(i * 7 & 255 for i in range(32))
    assert got[:16] == want[:16] and got[32:48] == want[16:] and not any(got[16:32]), got.hex()
    # adding pairs in the shadow set
    e = go("var r: u16 = 0\nfn main() { var a: u16 in shadow hl = 5\n var b: u16 in shadow de = 1000\n repeat 7 { a += b }\n r = a }")
    assert e.var("r", 2) == 7005


if __name__ == "__main__":
    import traceback

    bad = 0
    for t in T:
        try:
            t()
            print("ok  ", t.__name__)
        except Exception as x:
            bad += 1
            print("FAIL", t.__name__, type(x).__name__, x)
        if "-v" in sys.argv and bad:
            traceback.print_exc()
            break
    sys.exit(bad)
