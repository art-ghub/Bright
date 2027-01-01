"""Test helpers: compile source, run it in the kosarev/z80 emulator, compare the image with sjasmplus."""

import sys, os, shutil, subprocess, tempfile

import z80
from compiler import Compiler, CompileError, unpack, pages

SJ = os.environ.get("SJASMPLUS") or shutil.which("sjasmplus") or ""  # optional cross-check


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

    def map_bank(s, n):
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
