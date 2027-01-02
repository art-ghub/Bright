"""Runs the compiler and reads back what it wrote, so that tests can use it like a library."""

import os, re, subprocess, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
BRIGHT = os.environ.get("BRIGHT") or next(
    (p for p in (f"{HERE}/../build/bright", f"{HERE}/../build/Release/bright.exe") if os.path.exists(p)), "bright"
)
EXTRA = []  # more options for every program


class CompileError(Exception):
    def __init__(self, found):
        self.all = found  # [(file, line, message)]
        _, self.line, self.msg = found[0]
        super().__init__(self.msg)


def unpack(d):
    """The packing of .z80 files: ED ED n b stands for n times b."""
    out, i = bytearray(), 0
    while i < len(d):
        if d[i : i + 2] == b"\xed\xed" and i + 3 < len(d):
            out += bytes([d[i + 3]]) * d[i + 2]
            i += 4
        else:
            out.append(d[i])
            i += 1
    return bytes(out)


def pages(z):
    """The 16K banks in a .z80 file."""
    if z[6] | z[7]:
        m = unpack(z[30:-4])
        return {5: m[:0x4000], 2: m[0x4000:0x8000], 0: m[0x8000:]}
    r, i = {}, 32 + (z[30] | z[31] << 8)
    while i < len(z):
        n = z[i] | z[i + 1] << 8
        r[(z[i + 2] - 3) % 256] = unpack(z[i + 3 : i + 3 + n])
        i += 3 + n
    return r


def megalz(d, pos=0, limit=16384):
    """Unpacks MegaLZ. Gives the bytes, and where the packed ones end."""
    out, bits, left = bytearray([d[pos]]), 0, 0
    pos += 1

    def byte():
        nonlocal pos
        pos += 1
        return d[pos - 1]

    def get(n):
        nonlocal bits, left
        v = 0
        for _ in range(n):
            if not left:
                bits, left = byte(), 8
            left -= 1
            v = v << 1 | bits >> left & 1
        return v

    def far():
        if get(1):
            high = get(4)
            return 0x1100 - (high << 8) - byte()
        return 256 - byte()

    while True:
        if get(1):
            out.append(byte())
            continue
        kind = get(2)
        if kind == 0:
            n, back = 1, 8 - get(3)
        elif kind == 1:
            n, back = 2, 256 - byte()
        elif kind == 2:
            n, back = 3, far()
        else:
            w = 1
            while not get(1):
                w += 1
            if w == 9:
                return bytes(out), pos
            assert w < 8
            n = 2 + (1 << w) + get(w)
            back = far()
        assert 0 < back <= len(out)
        for _ in range(n):
            out.append(out[-back])
        assert len(out) <= limit


def spg_blocks(d):
    """[(page, offset, bytes)] of an .spg"""
    assert d[0x20:0x2C] == b"SpectrumProg" and d[0x2C] == 0x10
    count, pos, r = d[0x3A] | d[0x3B] << 8, 1024, []
    for i in range(count):
        a, size, page = d[0x100 + 3 * i : 0x103 + 3 * i]
        assert bool(a & 0x80) == (i == count - 1) and page < 0xE0
        n = ((size & 31) + 1) * 512
        b = d[pos : pos + n]
        assert len(b) == n and size >> 6 < 2
        r.append((page, (a & 31) * 512, megalz(b)[0] if size >> 6 else b))
        pos += n
    assert pos == len(d)
    return r


class Function:
    """What the listing says about one."""

    def __init__(self, label, worst):
        self.label, self.w = label, float("inf") if worst == "unbounded" else int(worst)


class Compiler:
    def __init__(self, src, path="test.bri", target=None, sets=None, ram=None):
        self.ram, self.spg, self.nex = ram, False, False
        self.src, self.path, self.wanted, self.sets, self.small = src, path, target, dict(sets or {}), False

    def compile(self):
        with tempfile.TemporaryDirectory() as d:
            file, made = self.path, False
            if not os.path.isdir(os.path.dirname(file) or "?"):
                file = f"{d}/{re.sub('[<>]', '', file)}"
            if not os.path.exists(file):  # next to the files that it imports
                made = True
                with open(file, "w") as f:
                    f.write(self.src)
            args = [BRIGHT, file, "-o", d + "/out", "--report", "--sna", "--sld", *EXTRA]
            args += ["--target", self.wanted] if self.wanted else []
            args += ["--ram", str(self.ram)] if self.ram else []
            args += ["--spg"] if self.spg else []
            args += ["--nex"] if self.nex else []
            args += ["--small"] if self.small else []
            for n, v in self.sets.items():
                args += ["--set", f"{n}={v}"]
            try:
                r = subprocess.run(args, capture_output=True, text=True)
            finally:
                if made:
                    os.unlink(file)
            self.said = r.stderr
            said = lambda kind: [
                (m[1], int(m[2]), m[3]) for m in re.finditer(rf"^(.*?):(\d+): {kind}: (.*)$", r.stderr, re.M)
            ]
            if r.returncode:
                if not said("error"):
                    raise Exception(f"the compiler failed: {r.returncode} {r.stderr}")
                raise CompileError(said("error"))
            self.warnings = said("warning")
            self.files = {f[f.index(".") :]: open(f"{d}/{f}", "rb").read() for f in os.listdir(d) if f.startswith("out")}
        text = lambda x: self.files[x].decode()
        self.asm, self.sld, self.dbg = lambda: text(".asm"), lambda: text(".sld"), lambda: text(".dbg")
        self.z80, self.sna, self.tap = (lambda x=x: self.files[x] for x in (".z80", ".sna", ".tap"))
        self.syms = {l[5:]: int(l[:4], 16) for l in text(".map").splitlines()}
        device = re.search(r"DEVICE ZXSPECTRUM(\d+) ; (\w+)", self.asm())
        self.target, self.machine = int(device[1]), device[2]  # the machine: always with its memory
        place = lambda what: [int(x, 16) for x in re.search(rf"\$(\w+)-\$(\w+) +\d+  {what}$", r.stdout, re.M).groups()]
        (self.org, last), self.stack = place("the program"), place("the stack")[1] + 1
        banks = pages(self.z80())
        memory = bytes(0x4000) + banks[5] + banks[2] + banks[0]
        self.bytes = {"fixed": memory[self.org : last + 1]}
        for m in re.finditer(r"^  bank (\d+) +(\d+)  of 16384$", r.stdout, re.M):
            self.bytes[int(m[1])] = banks[int(m[1])][: int(m[2])]
        rows = re.findall(r"^    ; ---- .*  worst (\d+|unbounded)T?  uses .*\n(\w+):$", self.asm(), re.M)
        self.order = [Function(label, w) for w, label in rows]
        self.main = next(f for f in self.order if f.label == "_main")
        self.irq = next((f for f in self.order if re.search(rf"^interrupt fn {f.label[1:]}\b", self.src, re.M)), None)
        return self.bytes


def scr_addr(x, y):
    return 0x4000 | (y & 0xC0) << 5 | (y & 7) << 8 | (y & 0x38) << 2 | (x >> 3) & 31


def cell_addr(c, r):
    return 0x4000 | (r & 24) << 8 | (r & 7) << 5 | c & 31


def attr_addr(c, r):
    return 0x5800 + r * 32 + c
