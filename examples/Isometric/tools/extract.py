#!/usr/bin/env python3
"""Read graphics, rooms and tunes out of a listing of Knight Lore, for the speed and size comparison.

usage: extract.py knightlore_v100rc7.lst.txt        writes data.bri, which must not be passed on

The listing is the one at github.com/mrcook/zx-spectrum-games. The data belongs to its owners; keep it to yourself.
"""

import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))


def memory(path):
    """The memory image and the labels of the listing."""
    rows, labels = [], {}
    for line in open(path, encoding="latin1").read().split("\n"):
        m = re.match(r"\w+:([0-9A-F]{4})(?: (.*))?$", line)
        if not m or (m[2] or "").strip().startswith(";"):
            continue
        a, x = int(m[1], 16), m[2] or ""
        shown = re.match(r"((?:[0-9A-F?]{2} ){0,3}[0-9A-F?]{2})\+?(?=\s|$)", x)
        code = re.sub(r"'.'", "''", x).split(";")[0]
        name = re.search(r"(?:^|\s|\+)([A-Za-z_]\w*):", code)
        if name:
            labels[name[1]] = a
            code = code[name.end() :]
        else:
            code = code[17:]
        rows.append((a, shown and shown[1], code.strip()))
    mem, at = bytearray(65536), {}
    value = lambda s: eval(re.sub(r"\b(?!0x)([A-Za-z_]\w*)", lambda m: str(labels[m[1]]), s.replace("#", "")))
    for a, shown, t in rows:
        if t[:3] in (".db", ".dw"):  # the rows of one statement all show its first address
            p = at.get(a, a)
            for v in t[3:].split(","):
                if v.strip():
                    for k in range(1 if t[2] == "b" else 2):
                        mem[p] = value(v) >> 8 * k & 255
                        p += 1
            at[a] = p
        elif shown and t and t[0] != ".":
            for i, b in enumerate(shown.split()):
                mem[a + i] = int(b.replace("??", "0"), 16)
    return mem, labels


def main(path):
    mem, lab = memory(path)
    word = lambda a: mem[a] | mem[a + 1] << 8
    out = ["// Made by extract.py. Not to be passed on."]

    def table(name, data, kind="table"):
        out.append(f"{kind} {name}: u8[{len(data)}] = [{', '.join(map(str, data))}]")

    # ---- sprites, turned the right way up: the original has the bottom row first
    names, pics = {}, []
    for i in range(188):
        a = word(lab["sprite_tbl"] + 2 * i)
        w, h, stored = mem[a] & 15, mem[a + 1], mem[a] & 0xC0
        if w and a not in names:
            names[a] = f"g{len(names):03}"
            rows = []
            for y in range(h):
                r = ""
                for x in range(w):
                    mask, ink = mem[a + 2 + (y * w + x) * 2], mem[a + 3 + (y * w + x) * 2]
                    r += "".join("#" if ink >> b & 1 else "o" if mask >> b & 1 else "." for b in range(7, -1, -1))
                rows.append(r)
            if not stored & 0x80:
                rows.reverse()
            if stored & 0x40:
                rows = [r[::-1] for r in rows]
            out.append(f"sprite {names[a]} {w * 8} by {h} loose {{")
            out += [f'"{r}"' for r in rows] + ["}"]
        pics.append(names[a] if w else "0")
    out.append(f"table pics: u8*[{len(pics)}] = [{', '.join(pics)}]")

    # ---- rooms
    table("room_sizes", mem[lab["room_size_tbl"] : lab["room_size_tbl"] + 9])
    table("rooms", mem[lab["location_tbl"] : lab["block_type_tbl"]])

    def parts(name, base, end, step):
        """Lists that end with 0, one for each kind."""
        lists, first = [], word(base)
        for p in range(base, first, 2):
            a, xs = word(p), []
            while mem[a]:
                xs += mem[a : a + step]
                a += step
            lists.append(str([*xs, 0]))
        out.append(f"table {name}: u8*[{len(lists)}] = [{', '.join(lists)}]")

    parts("blocks", lab["block_type_tbl"], 0, 6)
    parts("backgrounds", lab["background_type_tbl"], 0, 8)
    t = lab["special_objs_tbl"]
    rows = [[*mem[t + i : t + i + 9]] for i in range(0, 288, 9)]
    out.append(f"var treasures: Treasure[32] = {rows}")
    table("wanted", mem[lab["objects_required"] : lab["objects_required"] + 14], "var")
    table("start_rooms", mem[lab["start_locations"] : lab["start_locations"] + 4])
    # pictures in rows: pic, flags, x, y, how many, and how far apart
    apart = [(5, 16, -8), (1, 0, 0), (1, 0, 0), (5, 16, 8), (1, 0, 0), (1, 0, 0)]
    apart += [(1, 0, 0)] * 4 + [(24, 8, 0)] * 2 + [(128, 0, 1)] * 2
    both = [
        mem[lab[n] + i : lab[n] + i + 4] for n, e in (("panel_data", 24), ("border_data", 32)) for i in range(0, e, 4)
    ]
    rows = [[*r, n, dx, dy] for r, (n, dx, dy) in zip(both, apart)]
    out.append(f"table panel: Row[7] = {rows[:6] + [[0x8C, 0, 16, 32, 1, 0, 0]]}")  # and the picture for lives
    out.append(f"table frame: Row[8] = {rows[6:]}")

    # ---- fonts and tunes
    def font(base, chars, letters):
        for c, letter in zip(chars, letters):
            out.append(f'"{letter}"')
            for y in range(8):
                out.append('"' + f"{mem[base + c * 8 + y]:08b}".replace("0", ".").replace("1", "#") + '"')

    out.append("font small 8 by 8 {")
    font(lab["font"], [*range(10), 39, *range(10, 36)], "0123456789:ABCDEFGHIJKLMNOPQRSTUVWXYZ")
    font(lab["day_font"], range(4), "[\\]^")  # the word DAY, four letters wide
    out.append("}")
    for tune in ("start_game", "game_over", "game_complete", "menu"):
        a = b = lab[tune + "_tune"]
        while mem[b] != 255:
            b += 1
        table(tune + "_tune", mem[a : b + 1])
    a = lab["freq_tbl"]
    out.append(f"table notes: Note[61] = {[[*mem[a + i : a + i + 3]] for i in range(0, 183, 3)]}")
    open(os.path.join(HERE, "..", "data.bri"), "w").write("\n".join(out) + "\n")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
