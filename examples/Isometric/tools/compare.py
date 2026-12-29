#!/usr/bin/env python3
"""Run Knight Lore and the Bright version side by side, with the same random numbers and the same keys.

usage: compare.py LISTING [--runs N] [--frames N] [--speed]

After every frame all 40 things are compared, and the screen too. With --speed both are timed instead: as they are
played, and without the waits and sounds. Needs "pip install z80", and iso.tap and iso.map from build.sh.
Nothing slows memory down here: no contention, no interrupts.
"""

import argparse, os, random, statistics, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import z80
from extract import memory

FIELDS = "pic x y z w d h flags".split()
MORE = "dx dy dz hits info ax ay px py".split()
SIZE = 30  # of a Thing in iso.bri; the original has 32 bytes
KEYS = {
    0: dict(left=(0xFE, 1), right=(0xFE, 2), fwd=(0xFD, 0), jump=(0xFB, 0), grab=(0xF7, 0), drop=(0x7F, 2)),
    4: dict(left=(0xF7, 4), right=(0xEF, 2), fwd=(0xEF, 3), jump=(0xEF, 0), grab=(0xEF, 4), drop=(0x7F, 2)),
    6: dict(left=(0xEF, 4), right=(0xEF, 3), fwd=(0xEF, 1), jump=(0xEF, 0), grab=(0xEF, 2), drop=(0x7F, 2)),
}


class Box:
    """A 48K machine with a clock and a keyboard."""

    def __init__(self, image, pc, sp):
        self.m = z80.Z80Machine()
        self.m.set_memory_block(0, bytes(image))
        self.m.pc, self.m.sp = pc, sp
        self.keys, self.clock = set(), 0
        self.m.set_input_callback(self.read)
        self.m.set_output_callback(lambda port, value: None)

    def read(self, port):
        if port & 1:
            return 0 if port & 255 == 31 else 255
        v = 31
        for row, bit in self.keys:
            if not (port >> 8) & (~row & 255):
                v &= ~(1 << bit)
        return v | 0xE0

    def go(self, stops, limit=60_000_000):
        """Run to one of the addresses, counting T-states."""
        m = self.m

        def some(n):
            m.ticks_to_stop = n
            m.run()
            left = m.ticks_to_stop
            self.clock += n - (left - (1 << 32) if left > n else left)

        some(1)
        for a in stops:
            m.set_breakpoint(a)
        end = self.clock + limit
        while m.pc not in stops:
            some(60000)
            if self.clock > end:
                sys.exit(f"stuck at ${m.pc:04X}")
        for a in stops:
            m.clear_breakpoint(a)
        return m.pc


class Pair:
    """Both programs, brought to the first frame in the same state."""

    def __init__(self, images, seed, room, night, clock, chance):
        self.o = Box(images.old, lab["START"], 0x5BA0)
        self.n = Box(images.new, sym["start"], 0xFF00)
        self.o.m.memory[0x5C78] = seed
        for b, menu, after in (
            (self.o, lab["menu_loop"], lab["player_dies"]),
            (self.n, sym["_menu"], sym["_play_game"]),
        ):
            b.go([menu])
            b.keys = {(0xEF, 0)}  # start
            b.go([after])
            b.keys = set()
        o, n = self.o.m.memory, self.n.m.memory
        o[lab["start_loc_1"]] = o[lab["start_loc_2"]] = n[sym["_start"] + 8] = n[sym["_start"] + SIZE + 8] = room
        for i in range(288):
            n[sym["_treasures"] + i] = o[lab["special_objs_tbl"] + i]
        for i in range(14):
            n[sym["_wanted"] + i] = o[lab["objects_required"] + i]
        for i, v in enumerate((clock & 255, clock >> 8)):
            o[lab["seed_2"] + i] = n[sym["_clock"] + i] = v
        self.poke("seed_3", "_chance", chance)
        self.poke("sun_moon_scratchpad", "_sky", 0x58 + night)
        self.frame()

    def poke(self, old, new, value, plus=0):
        self.o.m.memory[lab[old] + plus] = self.n.m.memory[sym[new]] = value

    def frame(self):
        a, b = self.o.clock, self.n.clock
        self.over = (
            self.o.go([lab["onscreen_loop"], lab["game_over"]]) == lab["game_over"],
            self.n.go([sym["_one_frame"], sym["_game_over"]]) == sym["_game_over"],
        )
        self.took = self.o.clock - a, self.n.clock - b

    def differences(self):
        if self.over[0] != self.over[1]:
            return "only one of them is over"
        if self.over[0]:
            return ""
        for i in range(40):
            a, b = lab["graphic_objs_tbl"] + 32 * i, sym["_things"] + SIZE * i
            a, b = bytes(self.o.m.memory[a : a + 32]), bytes(self.n.m.memory[b : b + SIZE])
            if a[0] == b[0] == 0:
                continue
            x = dict(zip(FIELDS + MORE, a[:8] + a[9:16] + a[18:20]))
            y = dict(zip(FIELDS + MORE, b[:8] + b[9:18]))
            if x["pic"] in (2, 3, 4, 5):  # arches: the original keeps something else in there
                for k in ("dx", "dy", "dz"):
                    x[k] = y[k]
            if x != y:
                return f"thing {i}: " + ", ".join(f"{k} {x[k]} / {y[k]}" for k in x if x[k] != y[k])
        a, b = bytes(self.o.m.memory[0x4000:0x5B00]), bytes(self.n.m.memory[0x4000:0x5B00])
        for i in range(6144):
            ink = a[6144 + (i >> 3 & 0x300 | i & 255)]
            if a[i] != b[i] and ink & 7 != ink >> 3 & 7:  # not where ink and paper are the same
                return f"screen at ${0x4000 + i:04X}: {a[i]} / {b[i]}"
        return "colours" if a[6144:] != b[6144:] else ""


class Images:
    def __init__(self, bare):
        self.old = bytearray(mem)
        tape, i = open(os.path.join(HERE, "..", "iso.tap"), "rb").read(), 0
        while i < len(tape):  # the last block is the program, the one before says where it goes
            n = tape[i] | tape[i + 1] << 8
            before, block = (block if i else b""), tape[i + 3 : i + 1 + n]
            i += n + 2
        self.new = bytearray(before[13] | before[14] << 8) + bytearray(block)
        self.new += bytes(65536 - len(self.new))
        for image, lo, hi in ((self.old, 0xAF6C, 0xD8F3), (self.new, 0x6100, 0xD900)):
            for i in range(16384):
                image[i] = i * 37 + (i >> 8) & 255  # stands in for the ROM: both make noises out of it
            at = image.find(b"\xed\x5f", lo, hi)
            while at >= 0:  # "ld a,r" would give each its own random numbers
                image[at : at + 2] = b"\x3e\x2b"
                at = image.find(b"\xed\x5f", at, hi)
        for i in range(188):  # a few sprites have ink outside their mask, which is inverted or not by the shift
            a = lab["sprite_tbl"] + 2 * i
            a = mem[a] | mem[a + 1] << 8
            for j in range(a + 2, a + 2 + 2 * (mem[a] & 15) * mem[a + 1], 2):
                self.old[j] |= self.old[j + 1]
        if bare:
            self.old[lab["toggle_audio_hw"]] = self.new[sym["_click"]] = 0xC9
            self.old[self.old.find(b"\xfa", lab["game_delay"] - 12)] = 0xC3
            at = self.new.find(b"\x21\x00\x05", sym["_one_frame"])
            self.new[at + 1 : at + 3] = b"\x01\x00"


def play(images, k, frames, check):
    """One random game. Returns the times of its frames."""
    r = random.Random(k)
    p = Pair(images, r.randrange(256), r.choice(rooms), r.randrange(2), r.randrange(15000), r.randrange(256))
    method = r.choice((0, 0, 4, 6, 12, 14))
    p.poke("user_input_method", "_method", method)
    p.poke("sun_moon_scratchpad", "_sky_x", r.randrange(176, 225), 26)
    keys, times, hold = KEYS[method & 6], [], 0
    often = dict(fwd=0.7, jump=0.4, grab=0.2, left=0.15, right=0.15, drop=0.15)
    for f in range(frames):
        if hold == 0:
            hold = r.randrange(2, 22)
            now = {keys[n] for n in keys if r.random() < often[n]}
        hold -= 1
        p.o.keys = p.n.keys = now
        p.frame()
        times.append(p.took)
        d = p.differences() if check else ""
        if d:
            print(f"game {k}, frame {f}: {d}   (original / Bright)")
            return times, 1
        if any(p.over):
            break
    return times, 0


if __name__ == "__main__":
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("listing")
    a.add_argument("--runs", type=int, default=40)
    a.add_argument("--frames", type=int, default=250)
    a.add_argument("--first", type=int, default=0)
    a.add_argument("--speed", action="store_true")
    o = a.parse_args()
    mem, lab = memory(o.listing)
    sym = {n: int(v, 16) for v, n in (l.split() for l in open(os.path.join(HERE, "..", "iso.map")))}
    rooms, q = [], lab["location_tbl"]
    while q < lab["block_type_tbl"]:
        rooms.append(mem[q])
        q += 1 + mem[q + 1]
    if not o.speed:
        images = Images(False)
        done = [play(images, k, o.frames, True) for k in range(o.first, o.first + o.runs)]
        bad = sum(b for _, b in done)
        print(f"{o.runs} games, {sum(len(t) for t, _ in done)} frames, {bad} games with a difference")
        sys.exit(bad > 0)
    for title, bare in (("as played", False), ("without waits and sounds", True)):
        images = Images(bare)
        every = [t for k in range(o.first, o.first + o.runs) for t in play(images, k, o.frames, False)[0]]
        print(title)
        for name, ts in (
            ("a frame", [t for t in every if t[0] < 1_000_000]),
            ("entering a room", [t for t in every if t[0] >= 1_000_000]),
        ):
            if ts:
                x, y = (statistics.mean(t[i] for t in ts) for i in (0, 1))
                print(
                    f"  {name:16} original {x:>9,.0f}T   Bright {y:>9,.0f}T   {(y / x - 1) * 100:+.1f}%   ({len(ts)})"
                )
