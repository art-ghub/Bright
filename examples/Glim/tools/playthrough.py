"""Plays the solver's routes from the title screen to the ending, then checks the star and the bonus room,
dying, game over and "continue"."""

import os, sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../../tests"))
from shots import *

K = {"l": (0xDF, 1), "r": (0xDF, 0), "j": (0xFB, 0), "d": (0xFD, 0), "w": (0x7F, 2), "f": (0xFE, 4)}
ACT = {
    "r4": ["r"] * 4,
    "l4": ["l"] * 4,
    "r1": ["r"],
    "l1": ["l"],
    "j": ["j"] + [""] * 14,
    "jr": ["jr"] * 15,
    "jl": ["jl"] * 15,
    "j7r": ["j"] * 6 + ["r"] * 9,
    "j7l": ["j"] * 6 + ["l"] * 9,
    "w": ["w"] + [""] * 5,
    "dw": ["dw"] + ["d"] * 5,
    "f": ["f"],
    "wait": [""] * 6,
    "r8": ["r"] * 8,
    "l8": ["l"] * 8,
    "d": ["d"] * 8,
}
c, e = start(os.path.join(os.path.dirname(os.path.abspath(__file__)), "../glim.bri"))
m = e.m
S = c.syms


class Clock:
    """run to an address, keeping frame timing"""

    left = 69888


def until(names, frames=600):
    ad = [S["_" + n] for n in names]
    for a in ad:
        m.set_breakpoint(a)
    m.step_over_breakpoint() if hasattr(m, "x") else None
    n = 0
    m.ticks_to_stop = Clock.left
    while n < frames:
        m.run()
        if m.pc in ad and 0 < m.ticks_to_stop <= 69888:
            Clock.left = m.ticks_to_stop
            [m.clear_breakpoint(a) for a in ad]
            return m.pc
        if m.ticks_to_stop == 0 or m.ticks_to_stop > 69888:
            e.frames += 1
            m.on_handle_active_int()
            m.ticks_to_stop = 69888
            n += 1
    raise SystemExit(f"timeout at {m.pc:04x} waiting for {names}")


def leave():  # move off the current instruction so the breakpoint does not fire again
    m.ticks_to_stop, k = 1, m.ticks_to_stop
    m.run()
    m.ticks_to_stop = Clock.left


ROUTES = {}
for line in open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "routes.txt")):
    w = line.split()
    ROUTES[int(w[2])] = [k for a in w[w.index("keys") + 1 :] for k in ACT[a]]
BONUS = len(ROUTES) - 1
FACTS = []


def check(what, good):
    FACTS.append(good)
    print("ok  " if good else "FAIL", what)


def poke(name, value):
    m.memory[S["_" + name]] = value


def press(row, bit):
    """Hold a key on the title screen until a room begins."""
    e.keys = {(row, bit)}
    until(["play_room"])
    e.keys = set()


def play():
    """Plays the room that is about to begin with its route. Returns True if Glim got out."""
    room = e.var("room")
    steps = 0
    for ks in ROUTES[room] + [""] * 3:
        pc = until(["read_keys", "lose_life", "leave_room"])
        if pc != S["_read_keys"]:
            break
        # rooms were solved with one flame in hand
        if steps == 0:
            poke("oil", max(1, e.var("oil")))
        e.keys = {K[x] for x in ks}
        leave()
        steps += 1
    e.keys = set()
    out = pc == S["_leave_room"]
    leave()
    check(f"room {room + 1} finished in {steps} steps, score {e.var('score', 2) * 10}, lives {e.var('lives')}", out)
    return out


def die():
    """Gives up the room with the T key."""
    until(["read_keys"])
    e.keys = {(0xFB, 4)}
    until(["lose_life"], 900)
    e.keys = set()
    leave()


until(["title"])
e.run(60)
Clock.left = 69888
press(0xEF, 0)
visited = []
while True:
    visited.append(e.var("room"))
    if not play():
        sys.exit(1)
    if until(["play_room", "ending"], 900) == S["_ending"]:
        break
check(
    f"all rooms in order, then the ending: {[r + 1 for r in visited]}",
    [r for r in visited if r != BONUS] == list(range(BONUS)),
)
e.run(90)
Clock.left = 69888
e.keys = {(0xEF, 0)}
until(["play_room"], 900)
e.keys = set()
check("the tower begins again", e.var("room") == 0)

# a star in room 1 leads to the bonus room, and then on to room 2
for how in ("finished", "died in"):
    until(["read_keys"])
    leave()
    poke("room", 0)
    poke("next_room", 1)
    poke("starry", 1)
    poke("ended", 2)
    until(["leave_room"])
    leave()
    until(["play_room"], 900)
    check("a star leads to the bonus room", e.var("room") == BONUS)
    lives = e.var("lives")
    if how == "finished":
        play()
    else:
        die()
    until(["play_room"], 900)
    check(f"bonus room {how}: on to room 2, no life lost", e.var("room") == 1 and e.var("lives") == lives)

for i in range(e.var("lives")):
    die()
until(["title"], 900)
check("game over goes to the title screen", True)
e.run(60)
Clock.left = 69888
press(0xFE, 3)
check(
    "C continues from the furthest room", e.var("room") == BONUS - 1 and e.var("lives") == 5 and e.var("score", 2) == 0
)
sys.exit(not all(FACTS))
