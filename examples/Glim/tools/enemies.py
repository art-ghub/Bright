"""Checks every move of every enemy against the reference model of the original game.

python3 enemies.py path/to/model.py [steps per room]
model.py is the reference model, which is not in this repo. In each room random keys move Glim about, making and breaking
bricks and throwing flames; he can't die. Before the enemies move they are copied into the model, and afterwards
both must agree on positions, directions, timers and bricks. Nothing may leave the room, and the pixie, which
the model doesn't have, must fly from every gate. Sparks are put under the ceiling now and then.
"""

import collections, importlib.util, os, random, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "../../../tests"))
from shots import *

spec = importlib.util.spec_from_file_location("model", sys.argv[1])
model = importlib.util.module_from_spec(spec)
spec.loader.exec_module(model)
# the top row of a room is at y = 16 here, not 0
crawl_up = model.World.crawl_up
model.World.crawl_up = lambda w, x, y: y <= 16 or crawl_up(w, x, y)
STEPS = int(sys.argv[2]) if len(sys.argv) > 2 else 2000
KEYS = {"l": (0xDF, 1), "r": (0xDF, 0), "j": (0xFB, 0), "d": (0xFD, 0), "w": (0x7F, 2), "f": (0xFE, 4)}
KINDS = "none hero moth crab toad spark imp hunter shot flame pixie puff".split()
NACT, SIZE = 16, 13
c, e = start(os.path.join(HERE, "../glim.bri"))
m, S = e.m, c.syms


def until(names, frames=600):
    """Run to the start of a function. Returns its name."""
    addresses = {S["_" + n]: n for n in names}
    for a in addresses:
        m.set_breakpoint(a)
    found = None
    # leave the current instruction first, so that its own breakpoint does not count
    rest, m.ticks_to_stop = m.ticks_to_stop, 1
    m.run()
    m.ticks_to_stop = rest
    for _ in range(frames):
        while m.ticks_to_stop and m.ticks_to_stop <= 69888:
            m.run()
            if m.pc in addresses:
                found = addresses[m.pc]
                break
        if found:
            break
        e.frames += 1
        m.on_handle_active_int()
        m.ticks_to_stop = 69888
    for a in addresses:
        m.clear_breakpoint(a)
    if not found:
        raise SystemExit(f"timeout at {m.pc:04x} waiting for {names}")
    return found


def poke(name, value):
    m.memory[S["_" + name]] = value


def grid():
    """The room as the 32 x 24 cells of the model."""
    blocks = bytes(m.memory[S["_map"] : S["_map"] + 256])
    return [blocks[(row // 2) * 16 + (((column * 8 + 8) & 255) >> 4)] for row in range(24) for column in range(32)]


def actors():
    a = S["_actors"]
    return [bytes(m.memory[a + i * SIZE : a + (i + 1) * SIZE]) for i in range(NACT)]


def expected(w, kind, x, y, dx, dir, hand, t, n, life):
    """Moves one enemy with the model. Returns what the game should have, or None if it should be dead."""
    if kind == "moth":
        a = [x, y, dx, t]
        w.flyer(a)
        return a[0], a[1], a[2], a[3]
    if kind in ("crab", "toad"):
        # the model counts all steps in the air of its life, the game only those of one fall
        a = [x, y, 1 if dx < 128 else 255, n, t]
        if kind == "toad" and w.on_floor(x, y) and w.sees_player(a):
            return x, y, dx, t
        w.walker(a)
        return (a[0], a[1], a[2], a[4]) if a[2] else None
    if kind == "imp":
        a = [x, y, dx, t, life]
        w.spawned_a(a)
        return (a[0], a[1], a[2], a[3]) if a[2] else None
    if kind == "hunter":
        a = [x, y, dx, t, life, n]
        w.spawned_b(a)
        return (a[0], a[1], a[2], a[3]) if a[2] else None
    if kind in ("spark", "flame"):
        a = [x, y, dir, 2 if kind == "spark" else 4, n]
        w.crawler(a, 1 if hand == 1 else -1)
        return None if kind == "flame" and life == 1 else (a[0], a[1], a[2], a[4])
    if kind == "shot":
        a = [x, y, 3 if dx < 128 else 1]
        w.shot(a)
        return (a[0], a[1], dx) if a[2] else None


rng = random.Random(1)
rooms = 0
for line in open(os.path.join(HERE, "../rooms.bri")):
    if line.startswith("const ROOMS"):
        rooms = int(line.split("=")[1].split()[0]) + 1
total, bad, born, died = collections.Counter(), 0, collections.Counter(), collections.Counter()

# walkers drawn in the air would fall and die at once
drawn = bytes(m.memory[S["_rooms"] : S["_rooms"] + rooms * 165]).decode("latin1")
for i, letter in enumerate(drawn):
    room, row, column = i // 165, i % 165 // 15, i % 15
    if letter in "rx" and row < 10 and drawn[i + 15] not in "#oABCDFNST<>":
        bad += 1
        print(f"room {room + 1}: the {'crab' if letter == 'r' else 'toad'} at row {row}, column {column} has no floor")
most = 0
flight = set()
for room in range(rooms):
    c, e = start(os.path.join(HERE, "../glim.bri")) if room == 0 else (c, Emu(c))
    e.m.set_memory_block(0, ROM48)
    m = e.m
    m.ticks_to_stop = 69888
    until(["title"])
    for _ in range(3):
        until(["render"])
    e.keys = {(0xEF, 0)}
    until(["play_room"])
    e.keys = set()
    poke("room", room)
    keys, hold = set(), 0
    for step in range(STEPS):
        if not hold:
            keys = {KEYS[k] for k in rng.choice(["l", "r", "l", "r", "jl", "jr", "j", "w", "dw", "f", ""])}
            hold = rng.randrange(1, 16)
        hold -= 1
        e.keys = keys if step % 20 else set()
        until(["move_actors"])
        if step % 300 == 150:
            for i, a in enumerate(actors()):
                if a[0] == 5:
                    at = S["_actors"] + i * SIZE
                    m.memory[at + 1], m.memory[at + 2] = 120, 16
                    m.memory[at + 4], m.memory[at + 7] = (3 if a[5] == 1 else 1), 0
        if step % 300 == 20:
            m.memory[S["_things"] + ((e.var("hy") + 8) & 240 | (e.var("hx") + 16 & 255) >> 4)] = 13  # a bell
            flight = set()
        poke("time", 200)
        poke("oil", 1)
        w = model.World(grid())
        w.counter = e.var("count")
        w.player = (e.var("hx"), e.var("hy"))
        before = actors()
        want = []
        for a in before:
            kind = KINDS[a[0]]
            fields = (a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8])
            want.append(expected(w, kind, *fields) if kind in KINDS[2:10] else ())
        shots = sum(a[0] == 8 for a in before)
        until(["burn"])
        most = max(most, sum(a[0] != 0 for a in actors()))
        after = actors()
        for a in after:
            if a[0] and not (16 <= a[2] <= 176 and a[1] <= 240):
                bad += 1
                if bad < 12:
                    print("room", room + 1, "step", step, KINDS[a[0]], "is outside the room at", a[1], a[2])
        if after[2][0] == 10:
            flight.add((after[2][1], after[2][2]))
        if step % 300 == 60 and after[2][0] == 10 and len(flight) < 30:
            bad += 1
            print("room", room + 1, "step", step, "the pixie is stuck near", max(flight))
        for i, (a, b, x) in enumerate(zip(before, after, want)):
            kind = KINDS[a[0]]
            if x == ():
                continue
            total[kind] += 1
            if x is None:
                good = b[0] in (0, 11)
                died[kind] += 1
            elif kind in ("spark", "flame"):
                good = b[0] == a[0] and (b[1], b[2], b[4], b[7]) == x
            elif kind == "shot":
                good = b[0] == a[0] and (b[1], b[2], b[3]) == x
            else:
                good = b[0] == a[0] and (b[1], b[2], b[3], b[6]) == x
            if not good:
                bad += 1
                if bad < 12:
                    print("room", room + 1, "step", step, kind, "was", list(a), "is", list(b), "model", x)
        if [bool(v) for v in grid()] != [bool(v) for v in w.grid]:
            bad += 1
            if bad < 12:
                print("room", room + 1, "step", step, "bricks differ")
        until(["sync"])
        poke("ended", 0)
print("moves compared:", dict(total))
print("deaths compared:", dict(died), " most actors at once:", most, "of", NACT)
print("differences:", bad)
sys.exit(bad > 0)
