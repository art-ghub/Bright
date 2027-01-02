"""Test helpers: compile source, run it in the kosarev/z80 emulator, compare the image with sjasmplus."""

import sys, os, re, shutil, subprocess, tempfile

import z80
from compiler import Compiler, CompileError, unpack, pages

SJ = os.environ.get("SJASMPLUS") or shutil.which("sjasmplus") or ""  # optional cross-check


# What the processor of the ZX Spectrum Next has in addition; a breakpoint stops at each
Z80N = re.compile(rb"\xed[\x23\x24\x27-\x2c\x30-\x36\x8a\x91-\x95\xa4\xa5\xac\xb4\xb7\xbc]")


class Emu:
    def __init__(s, c, irq=True, machine=None):
        """machine: the name of a target, to run the program on another computer than it was built for"""
        s.c = c
        s.m = m = z80.Z80Machine()
        s.port7 = 0x10
        s.machine = machine or c.machine
        s.port1 = 4 if s.machine.startswith("kay") else 0  # as in the .z80 file
        s.t128 = s.machine != "48"
        s.banks = [bytearray(16384) for _ in range(256)]
        s.shown, s.page3 = 5, 0  # of the TS configuration
        s.port2 = 0  # $DFFD of those that have another one too
        s.eff7 = 0xFB  # bit 2 is 0 after a reset
        f = c.bytes["fixed"]
        img = bytearray(65536)
        img[c.org : c.org + len(f)] = f
        s.banks[2][:] = img[0x8000:0xC000]
        s.banks[5][:] = img[0x4000:0x8000]
        for b, d in c.bytes.items():
            if b != "fixed":
                s.banks[b][: len(d)] = d
        img[0x38:0x3A] = b"\xfb\xc9"  # im1 stub: ei; ret
        for i in range(8 * 96):
            img[0x3D00 + i] = (i * 37 + 11) & 255  # stand-in font
        if not s.t128:
            s.banks[0][:] = img[0xC000:]
        img[0xC000:] = s.banks[0]
        m.set_memory_block(0, bytes(img))
        s.next = s.machine.startswith("next")
        s.regs, s.pages, s.marks = {}, [0, 1], {0: [], 1: []}
        if s.next:
            s.find_next(0x4000, 0xC000)
        s.keys = {}
        s.ports = []
        s.cur = 0
        s.rom = bytes(img[:16384])
        m.pc = c.syms["start"]
        m.sp = 0xFF00
        m.iy = 0x5C3A
        m.set_output_callback(s.out)
        m.set_input_callback(s.inp)
        s.frames = 0
        s.clock = 0
        s.irq = irq
        s.left = 71680 if False else 69888
        s.maxirq = 0

    def out(s, port, v):
        """The paging ports, as each machine decodes them"""
        s.ports.append((port, v))
        m, high = s.machine, None
        if m == "48":
            return
        if s.next:
            if port == 0x7FFD and not s.port7 & 0x20:
                s.port7 = v
                s.map_bank(v & 7)
            return
        if m == "tsconf" and port & 0xFF == 0xAF:  # registers
            if port == 0x13AF:
                s.page3 = v
                s.map_bank(v)
            elif port == 0x01AF:
                s.shown = v
            else:
                assert port == 0x20AF  # the speed: not here
            return
        if m.startswith("scorpion"):
            if port & 0xC027 == 0x0025:
                s.port1 = v
            elif port & 0xC027 == 0x4025 and not s.port7 & 0x20:
                s.port7 = v
            elif port == 0xDFFD and m == "scorpion2048":
                s.port2 = v
            else:
                return
            high = (s.port1 & 0x10) >> 1 | (s.port1 & 0xC0 if m != "scorpion256" else 0) >> 2 | (s.port2 & 7) << 4
        elif m.startswith("kay"):
            if port & 0x8003 != 1:
                return
            if not port & 0x4000:
                s.port1 = v
            elif not s.port7 & 0x20 or m == "kay4096":
                s.port7 = v
            assert s.port1 & 4, "turbo"
            high = (s.port1 & 0x10) >> 1
            if m != "kay256":
                high |= (s.port1 & 0x80) >> 3 | (s.port7 & 0x80) >> 2
            if m in ("kay2048", "kay4096"):
                high |= s.port7 & 0x40
            if m == "kay4096":
                high |= (s.port7 & 0x20) << 2
        elif m == "profi":
            if port & 0xA002 == 0x8000:
                s.port1 = v
            elif not port & 0x8002 and not s.port7 & 0x20:
                s.port7 = v
            else:
                return
            high = (s.port1 & 7) << 3
        elif m == "plus3":
            if port & 0xC002 != 0x4000 or s.port7 & 0x20:
                return
            s.port7, high = v, 0
        else:
            unlocks = m in ("pentagon1024", "pentagon2048", "pentagon4096", "evo")
            more = {"pentagon2048": 1, "pentagon4096": 3}.get(m, 0)
            if port == 0xEFF7 and unlocks:
                s.eff7 = v
                assert v & 0x10, "turbo"
            big = unlocks and not s.eff7 & 4
            if port == 0xDFFD and more and big:
                s.port2 = v
            elif port & 0x8002 or port == 0xEFF7 or s.port7 & 0x20 and not big:
                return  # not for this port, or locked
            else:
                s.port7 = v
            v, high = s.port7, 0
            if m == "evo":
                high = (v & (0xE0 if big else 0)) >> 2
            elif m == "tsconf":
                s.shown = 7 if v & 8 else 5
                high = (v & 0xC0) >> 3
            elif m.startswith("pentagon") and m != "pentagon128":
                high = (v & 0xC0) >> 3 | (v & 0x20 if big else 0) | (s.port2 & more) << 6
        s.map_bank(s.port7 & 7 | high)

    def find_next(s, a, b):
        found = [a + x.start() for x in Z80N.finditer(bytes(s.m.memory[a:b]))]
        for x in found:
            s.m.set_breakpoint(x)
        return found

    def map_page(s, slot, page):
        """8K at $C000 (slot 0) or $E000"""
        old, at = s.pages[slot], 0xC000 + 0x2000 * slot
        there = lambda p: p < (96 if s.machine == "next1024" else 224)
        half = lambda p: slice(0x2000 * (p & 1), 0x2000 * (p & 1) + 0x2000)
        if there(old):
            s.banks[old >> 1][half(old)] = bytes(s.m.memory[at : at + 0x2000])
        for x in s.marks[slot]:
            s.m.clear_breakpoint(x)
        s.m.set_memory_block(at, bytes(s.banks[page >> 1][half(page)]) if there(page) else b"\xff" * 0x2000)
        s.pages[slot] = page
        s.marks[slot] = s.find_next(at, at + 0x2000)
        s.cur = s.pages[1] >> 1

    def nextreg(s, r, v):
        s.regs[r] = v
        if r in (0x56, 0x57):
            s.map_page(r - 0x56, v)
        elif r == 0x69:
            s.shown = 7 if v & 0x40 else 5
        else:
            assert r not in range(0x50, 0x56)

    def z80n(s):
        """One instruction that only the Next has, at pc. Returns False if it is another one."""
        m = s.m
        rd = lambda a: m.memory[a & 0xFFFF]

        def wr(a, v):
            m.memory[a & 0xFFFF] = v & 255

        if rd(m.pc) != 0xED or not Z80N.match(bytes([0xED, rd(m.pc + 1)])):
            return False
        op, n, t = rd(m.pc + 1), rd(m.pc + 2), 8
        nn, size, b = n | rd(m.pc + 3) << 8, 2, m.b & 31
        if op == 0x23:
            m.a = (m.a << 4 | m.a >> 4) & 255
        elif op == 0x24:
            m.a = int(f"{m.a:08b}"[::-1], 2)
        elif op == 0x27:
            v, size, t = m.a & n, 3, 11
            m.f = v & 0xA8 | (v == 0) << 6 | 0x10 | (bin(v).count("1") % 2 == 0) << 2
        elif op == 0x28:
            m.de = m.de << b & 0xFFFF
        elif op == 0x29:
            m.de = ((m.de ^ 0x8000) - 0x8000 >> b) & 0xFFFF
        elif op == 0x2A:
            m.de = m.de >> b
        elif op == 0x2B:
            m.de = ~((~m.de & 0xFFFF) >> b) & 0xFFFF
        elif op == 0x2C:
            m.de = (m.de << (b & 15) | m.de >> (16 - (b & 15))) & 0xFFFF
        elif op == 0x30:
            m.de = m.d * m.e
        elif op in (0x31, 0x32, 0x33):
            r = ("hl", "de", "bc")[op - 0x31]
            setattr(m, r, getattr(m, r) + m.a & 0xFFFF)
            m.f ^= 1  # nobody may rely on it
        elif op in (0x34, 0x35, 0x36):
            r, size, t = ("hl", "de", "bc")[op - 0x34], 4, 16
            setattr(m, r, getattr(m, r) + nn & 0xFFFF)
        elif op == 0x8A:
            size, t = 4, 23
            m.sp = m.sp - 2 & 0xFFFF
            wr(m.sp, nn >> 8), wr(m.sp + 1, nn)
        elif op in (0x91, 0x92):
            size, t = (4, 20) if op == 0x91 else (3, 17)
            s.nextreg(n, nn >> 8 if op == 0x91 else m.a)
        elif op == 0x93:
            if m.h & 7 != 7:
                m.h += 1
            elif m.l < 0xE0:
                m.hl += 0x20 - 0x700
            else:
                m.hl = (m.h & 0xE0 | m.h + 1 & 0x18) << 8 | m.l & 0x1F
        elif op == 0x94:
            m.hl = 0x4000 | (m.d & 0xC0) << 5 | (m.d & 7) << 8 | (m.d & 0x38) << 2 | m.e >> 3
        elif op == 0x95:
            m.a = 0x80 >> (m.e & 7)
        elif op == 0xA5:
            wr(m.de, rd(m.hl))
            m.l, m.d, t = m.l + 1 & 255, m.d + 1 & 255, 14
        else:  # copies without the bytes that are equal to A
            v, t = rd(m.hl & 0xFFF8 | m.e & 7 if op == 0xB7 else m.hl), 16
            if v != m.a:
                wr(m.de, v)
            if op != 0xB7:
                m.hl = m.hl + (-1 if op & 8 else 1) & 0xFFFF
            m.de, m.bc = m.de + 1 & 0xFFFF, m.bc - 1 & 0xFFFF
            if op & 0x10 and m.bc:
                size, t = 0, 21
        m.pc = m.pc + size & 0xFFFF
        m.ticks_to_stop = max(0, m.ticks_to_stop - t)
        return True

    def map_bank(s, n):
        if s.next:
            s.map_page(0, 2 * n), s.map_page(1, 2 * n + 1)
            return
        if n != s.cur:
            s.banks[s.cur][:] = bytes(s.m.memory[0xC000:])
            s.cur = n
            if n == 5:
                s.banks[5][:] = bytes(s.m.memory[0x4000:0x8000])
            s.m.set_memory_block(0xC000, bytes(s.banks[n]))

    def inp(s, port):
        if port & 1:
            return 255
        v = 31
        for row, bit in s.keys:
            if not (port >> 8) & (~row & 255):
                v &= ~(1 << bit)
        return v | 0xE0

    def run(s, maxframes, until=None):
        """Run whole frames; stops early at a pc given by until. Returns T-states used."""
        m = s.m
        tot = 0
        if until is not None:
            m.set_breakpoint(until)
        for _ in range(maxframes):
            m.ticks_to_stop = 69888
            while m.ticks_to_stop > 0 and m.ticks_to_stop <= 69888:
                m.run()
                while s.next and m.ticks_to_stop and s.z80n():
                    pass
                if until is not None and m.pc == until:
                    tot += 69888 - m.ticks_to_stop
                    return tot
                if m.ticks_to_stop == 0:
                    break
            tot += 69888
            s.frames += 1
            if s.irq:
                m.on_handle_active_int()
        return None if until is not None else tot

    def peek(s, a, n=1):
        d = bytes(s.m.memory[a : a + n])
        return d[0] if n == 1 else d

    def var(s, n, size=1):
        a = s.c.syms["_" + n]
        return int.from_bytes(s.m.memory[a : a + size], "little")


def build(src, path="test.bri", check=True):
    c = Compiler(src, path)
    c.compile()
    if check and SJ:
        compare(c)
    return c


def compare(c):
    with tempfile.TemporaryDirectory() as d:
        a = c.asm()
        a += "".join(
            f'    SAVEBIN "{d}/{k}.bin",${c.org if k == "fixed" else 0xC000:X},{len(v)}\n' if k == "fixed" or 1 else ""
            for k, v in c.bytes.items()
            if k == "fixed"
        )
        for k, v in c.bytes.items():
            if k != "fixed":
                a += f'    PAGE {k}\n    SAVEBIN "{d}/{k}.bin",$C000,{len(v)}\n'
        a = a.replace('SAVEBIN "', 'SAVEBIN "')
        open(d + "/t.asm", "w").write(a)
        r = subprocess.run([SJ, "--nologo", d + "/t.asm"], capture_output=True, text=True, cwd=d)
        assert r.returncode == 0, r.stderr[:2000]
        for k, v in c.bytes.items():
            got = open(f"{d}/{k}.bin", "rb").read()
            if got != v:
                i = next(i for i in range(len(v)) if got[i] != v[i])
                raise AssertionError(
                    f"sjasmplus differs in {k} at +{i:#x}: ours {v[i:i+6].hex()} theirs {got[i:i+6].hex()}"
                )
