from emu import *
from PIL import Image
import zx, glob

RD = os.path.dirname(zx.__file__) + "/roms/"
ROM48 = open(RD + "Spectrum48.rom", "rb").read()
ROM128 = open(RD + "Spectrum128.rom", "rb").read()[16384:]


def screen(e, name, border=0):
    scr = (
        bytes(e.m.memory[0x4000:0x5B00])
        if not e.port7 & 8
        else (bytes(e.m.memory[0xC000:0xDB00]) if e.cur == 7 else bytes(e.banks[7][:6912]))
    )
    im = Image.new("RGB", (256, 192))
    px = im.load()
    for y in range(192):
        for c in range(32):
            b = scr[(y & 0xC0) << 5 | (y & 7) << 8 | (y & 0x38) << 2 | c]
            a = scr[6144 + (y >> 3) * 32 + c]
            v = 255 if a & 64 else 205
            col = lambda n: (v * (n >> 1 & 1), v * (n >> 2 & 1), v * (n & 1))
            for i in range(8):
                px[c * 8 + i, y] = col(a & 7) if b >> (7 - i) & 1 else col(a >> 3 & 7)
    im.resize((768, 576), 0).save(name)


def start(f):
    c = build(open(f).read(), f)
    e = Emu(c)
    e.m.set_memory_block(0, ROM128 if c.target == 128 else ROM48)
    return c, e


if __name__ == "__main__":
    c, e = start("examples/ship48.bri")
    e.run(40)
    e.keys = {(0xDF, 0), (0xFD, 0)}
    e.run(25)
    screen(e, "/tmp/s48.png")
    print("48k", e.m.sp <= c.stack)
    c, e = start("examples/double128.bri")
    e.run(10)
    f0 = e.var("note")
    e.run(90)
    screen(e, "/tmp/s128.png")
    print("128k notes", f0, e.var("note"), "port", hex(e.port7), "sp", hex(e.m.sp))
    # fps: how often does flip happen
    n = len([1 for p, v in e.ports if p == 0x7FFD])
    e.ports = []
    p = []
    for _ in range(20):
        e.run(1)
        p.append(e.port7 >> 3 & 1)
    print("visible screen per frame", p)
