// The files that come out: listing, snapshots, tape, debugging data, report.
#include "codegen.h"
#include <algorithm>
#include <filesystem>

using Bytes = vector<uint8_t>;
static string file_name(const string& path) { return path.substr(path.find_last_of('/') + 1); }
static string absolute(const string& path) { return std::filesystem::absolute(path).lexically_normal().string(); }

/** The listing */
string Compiler::asm_text() const {
    string o = cat("; Bright output for ", file_name(path), ", sjasmplus syntax\n", machine->z80n ? "    OPT --zxnext\n" : "", "    DEVICE ZXSPECTRUM", machine->ram, " ; ", machine->key(), "\n\n");
    for (auto& s : result.final) {
        o += "    ORG $" + hex(s.org) + (s.bank != FIXED ? cat(",", s.bank) : "") + "\n";
        for (auto& l : s.lines) {
            const string& t = l.text();
            if (l.k == 'c' && l.src && t.empty()) continue;
            if (l.k == 'l') o += t + ":";
            else if (l.k == 'q') o += t.substr(0, t.find(' ')) + ": EQU $" + hex(atoll(t.substr(t.find(' ')).c_str()));
            else if (l.k == 'c') o += t.empty() ? "" : "    ; " + t;
            else o += "    " + (starts(t, "align") ? upper(t) : t);
            o += "\n";
        }
    }
    return o;
}

string Compiler::map_text() const {
    auto v = result.order;
    std::stable_sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second < b.second; });
    string o;
    for (auto& [n, a] : v) o += hex(a, 4) + " " + n + "\n";
    return o;
}

// ---- for the debugger
/** Where a source file is. Generated code has none. */
string Compiler::source_path(const SrcFile* f) const {
    if (!f) return "";
    if (f->path == "prelude.bri") return prelude_path();
    return starts(f->path, "<") && f->path != path ? "" : absolute(f->path);
}

/** The 8K bank of an address, as the ZX Next numbers them; -1 if there is none */
static int debug_page(int bank, int64_t addr) {
    if (bank == FIXED) bank = addr >> 14 == 1 ? 5 : addr >> 14 == 2 ? 2 : addr >> 14 == 3 ? 0 : -1;
    return bank < 0 ? -1 : bank * 2 + int(addr >> 13 & 1);
}

/** Source level debugging data of sjasmplus: the source line of each instruction and the addresses of names.
 *  The memory is described as the ZX Next does it, in banks of 8K, because only there is room for more than 128K. */
string Compiler::sld() const {
    string o = "|SLD.data.version|1\n||K|KEYWORDS|WPMEM,LOGPOINT,ASSERTION\n" + absolute(path) +
               "|1||0|-1|-1|Z|pages.size:8192,pages.count:224,slots.count:8,slots.adr:0,8192,16384,24576,32768,40960,49152,57344\n";
    auto add = [&](const SrcFile* f, int line, int bank, int64_t addr, const char* kind, const string& data) {
        string p = source_path(f);
        int page = debug_page(bank, addr);
        if (page >= 0 && !p.empty()) o += cat(p, "|", line, "||0|", page, "|", addr, "|", kind, "|", data, "\n");
    };
    /* What the debugger finds in a comment: // LOGPOINT, // ASSERTION, // WPMEM */
    auto marks = [&](const SrcFile* f, int line, int bank, int64_t addr) {
        if (line < 1 || line > int(f->lines.size())) return;
        const string& l = f->lines[line - 1];
        for (size_t i = 0; (i = l.find("//", i)) != l.npos; i++) {
            size_t j = l.find_first_not_of(" \t/", i + 2);
            if (j == l.npos) return;
            for (string w : {"LOGPOINT", "ASSERTION", "WPMEM"})
                if (l.compare(j, w.size(), w) == 0 && !(j + w.size() < l.size() && is_word(l[j + w.size()])))
                    return add(f, line, bank, addr, "K", "; " + replace(l.substr(j), "|", " "));
        }
    };
    struct Name {
        const SrcFile* file;
        int line;
        string name;
        bool fn;
    };
    std::unordered_map<string, Name> names; // by label
    names["start"] = {main->f->file, main->f->line, "start", false};
    for (Decl* g : globals.all())
        if (g->k == Decl::GLOBAL && !g->label.empty()) names[g->label] = {g->file, g->line, *g->n, false};
    for (auto& i : order) {
        names[i->label] = {i->f->file, i->f->line, i->label.substr(1), true};
        for (auto& [l, n] : i->mem) names[*l] = {i->f->file, i->f->line, replace(l->substr(1), "__", ",", 1), false};
    }
    std::unordered_set<string> marked;
    for (auto& s : result.final) {
        const SrcFile* f = nullptr;
        int line = 0;
        int64_t pc = s.org;
        for (auto& l : s.lines) {
            if (l.k == 'l') {
                pc = result.syms.at(*l.t);
                auto i = names.find(*l.t);
                if (i == names.end()) continue;
                Name& n = i->second;
                add(n.file, n.line, s.bank, pc, "L", "," + n.name + (n.name.find(',') == string::npos ? "," : "") + ",+used");
                if (n.fn) f = n.file, line = n.line;
                else marks(n.file, n.line, s.bank, pc);
            } else if (l.k == 'c' && l.src) f = l.src->file, line = l.src->line;
            else if (l.k == 'i') {
                if (f) {
                    add(f, line, s.bank, pc, "T", "");
                    if (marked.insert(cat(f->path, ":", line)).second) marks(f, line, s.bank, pc);
                }
                pc += l.in->size;
            } else if (l.k == 'd') f = nullptr;
        }
    }
    return o;
}

static string js(const string& s) {
    string o = "\"";
    for (uint32_t c : letters(s)) {
        char t[16];
        if (c == '"' || c == '\\') o += '\\', o += char(c);
        else if (c >= 32 && c < 127) o += char(c);
        else {
            if (c > 0xffff) {
                snprintf(t, sizeof t, "\\u%04x", 0xd800 + ((c - 0x10000) >> 10));
                o += t;
                c = 0xdc00 + ((c - 0x10000) & 0x3ff);
            }
            snprintf(t, sizeof t, "\\u%04x", c);
            o += t;
        }
    }
    return o + "\"";
}
static string js(const vector<string>& v) { return "[" + join(v, ",") + "]"; }

/** A type: a name, or a list that begins with ptr, arr, struct, enum, bits or fn */
string Compiler::debug_type(const Type* t) {
    switch (t->k) {
        case Type::BITS: return js({js("bits"), js(*t->name)});
        case Type::NUM: return js("u16");
        case Type::PTR: return is_fn(t) ? debug_type(t->el) : js({js("ptr"), debug_type(t->el)});
        case Type::ARR: return js({js("arr"), std::to_string(ty(t)->n), debug_type(t->el)});
        case Type::FN: return js({js("fn"), js(tname(ty(t)))});
        case Type::STRUCT: return js({js(enums.get(t->name) ? "enum" : bitsets.get(t->name) ? "bits" : "struct"), js(*t->name)});
        default: return js(tname(t));
    }
}

/** What the .sld file has no place for: types, and where the locals are at each statement. See LANGUAGE.md. */
string Compiler::dbg() {
    vector<string> found, scopes, functions, ranges, swapped, variables;
    std::unordered_map<string, int> known;
    auto at = [&](const SrcFile* f, int line) -> string {
        string p = source_path(f);
        if (p.empty()) return "null";
        auto i = std::find(found.begin(), found.end(), js(p));
        if (i == found.end()) i = found.insert(i, js(p));
        return cat("[", i - found.begin(), ",", line, "]");
    };
    auto address = [&](const string& l) -> string {
        auto i = result.syms.find(l);
        return i == result.syms.end() ? "null" : std::to_string(i->second);
    };
    /* The number of this set of locals. Equal ones are stored once. */
    auto numbered = [&](Sym fn, const vector<Local>& locals) {
        vector<string> rows;
        for (auto& l : locals) {
            if ((*l.name)[0] == '(') continue; // a counter without a name
            string p = "null";
            if (l.where == Local::REGISTER) p = js(nm(l.loc));
            else if (l.where == Local::NUMBER) p = std::to_string(l.v);
            else if (l.where == Local::MEMORY) { // unless nothing ever reads it
                p = address(*l.text);
                if (p != "null") p = "{\"at\":" + p + "}";
            } else if (l.where == Local::ADDRESS) {
                try {
                    p = std::to_string(evaluate(*l.text, result.syms) & 0xFFFF);
                } catch (AsmError&) {
                }
            }
            rows.push_back(js({js(*l.name), debug_type(l.ty), p}));
        }
        string s = "{\"fn\":" + js(*fn) + ",\"locals\":" + js(rows) + "}";
        auto [i, fresh] = known.try_emplace(s, int(scopes.size()));
        if (fresh) scopes.push_back(s);
        return i->second;
    };
    auto page = [](int bank, int64_t a) {
        int p = debug_page(bank, a);
        return p < 0 ? string("null") : std::to_string(p);
    };
    std::unordered_map<string, InstP> by;
    for (auto& i : order) by[i->label] = i;
    for (auto& s : result.final) {
        int64_t pc = s.org, shadow = -1;
        int now = -1;
        bool isr = false;
        bool open = false; // a statement has begun, but there is no instruction yet
        auto add = [&](bool exact) { ranges.push_back(cat("[", page(s.bank, pc), ",", pc, ",", now < 0 ? "null" : std::to_string(now), ",", int(exact), "]")); };
        for (auto& l : s.lines) {
            if (l.k == 'l') {
                // whoever jumps here does not come from the statement before, which has no code
                if (open) ranges.back()[ranges.back().size() - 2] = '0';
                open = false;
                pc = result.syms.at(*l.t);
                auto f = by.find(*l.t);
                if (f == by.end()) continue;
                Inst& i = *f->second;
                string where = at(i.f->file, i.f->line);
                functions.push_back(js({js(i.label.substr(1)), page(s.bank, pc), std::to_string(pc), where}));
                vector<Local> ps;
                for (size_t p = 0; p < i.params.size(); p++) {
                    Slot& x = i.params[p];
                    ps.push_back({x.name, i.f->ps[p].ty, x.loc == MEM ? Local::MEMORY : Local::REGISTER, x.loc, x.label});
                }
                now = where == "null" ? -1 : numbered(i.f->n, ps);
                isr = i.mode == Mode::ISR;
                add(!isr);
            } else if (l.k == 'c' && l.src) {
                if (!l.src->locals || at(l.src->file, l.src->line) == "null") continue;
                now = numbered(l.src->fn, *l.src->locals);
                bool begins = !l.t->empty(); // and not the rest of one, after an inline call in it
                if (open && !begins) ranges.back()[ranges.back().size() - 2] = '0';
                add(begins);
                open = begins;
            } else if (l.k == 'i') {
                open = false;
                if (l.in == I_exx && !isr) { // an interrupt changes sets only to save registers
                    if (shadow < 0) shadow = pc + 1;
                    else {
                        swapped.push_back(cat("[", page(s.bank, pc), ",", shadow, ",", pc, "]"));
                        shadow = -1;
                    }
                }
                pc += l.in->size;
            } else if (l.k == 'd' && now >= 0) {
                now = -1;
                add(false);
            }
        }
    }
    for (Decl* g : globals.all()) {
        if (g->k != Decl::GLOBAL || g->label.empty() || !result.syms.count(g->label)) continue;
        string where = at(g->file, g->line);
        if (where == "null") continue;
        int64_t a = result.syms.at(g->label);
        vector<string> v = {js(*g->n), debug_type(g->ty), page(g->bank == Decl::NONE ? FIXED : g->bank, a), std::to_string(a), where};
        if (g->layout == Layout::SPLIT) v.push_back(js("split"));
        variables.push_back(js(v));
    }
    vector<string> ss, es, bs;
    for (Decl* d : structs.all()) {
        int64_t o = 0;
        vector<string> fs;
        for (auto& [f, t] : d->fs) {
            fs.push_back(js({js(*f), debug_type(t), std::to_string(o)}));
            o += sizeof_(ty(t));
        }
        ss.push_back(cat(js(*d->n), ":{\"size\":", o, ",\"fields\":", js(fs), "}"));
    }
    for (Decl* d : enums.all()) {
        vector<string> v;
        for (auto& i : d->items) v.push_back(cat(js(*i.n), ":", fold(name(d->line, i.n), nullptr).trunc()));
        es.push_back(js(*d->n) + ":{" + join(v, ",") + "}");
    }
    for (Decl* d : bitsets.all()) {
        vector<string> v;
        for (auto& [n, b] : d->bit_at) v.push_back(cat(js(*n), ":", b));
        bs.push_back(js(*d->n) + ":{" + join(v, ",") + "}");
    }
    return "{\"version\":1,\"files\":" + js(found) + ",\"structs\":{" + join(ss, ",") + "},\"enums\":{" + join(es, ",") + "},\"bits\":{" + join(bs, ",") +
           "},\"variables\":" + js(variables) + ",\"functions\":" + js(functions) + ",\"scopes\":" + js(scopes) + ",\"ranges\":" + js(ranges) + ",\"exx\":" + js(swapped) + "}";
}

// ---- snapshots and tapes
/** The packing of .z80 files: ED ED n b stands for n times b, for 5 or more equal bytes or 2 or more EDs */
static Bytes squeeze(const Bytes& d) {
    Bytes out;
    bool single = false;
    for (size_t i = 0; i < d.size();) {
        size_t n = 1;
        while (n < 255 && i + n < d.size() && d[i + n] == d[i]) n++;
        // the byte after a single ED is never packed
        if ((n >= 5 || (n >= 2 && d[i] == 0xED)) && !single) {
            out.insert(out.end(), {0xED, 0xED, uint8_t(n), d[i]});
            i += n;
        } else {
            out.push_back(d[i]);
            single = d[i] == 0xED;
            i++;
        }
    }
    return out;
}
static void word(Bytes& b, size_t at, int64_t v) { b[at] = v & 255, b[at + 1] = v >> 8 & 255; }

/** The memory from $4000 up: white screen attributes and the program */
static Bytes memory_of(const Bytes& program, int org) {
    Bytes m(0xC000);
    std::copy(program.begin(), program.end(), m.begin() + (org - 0x4000));
    std::fill(m.begin() + 0x1800, m.begin() + 0x1B00, 0x38);
    return m;
}

/** A .sna snapshot: a short header and the memory as it is */
Bytes Compiler::sna() const {
    Bytes ram = memory_of(*bytes_of(FIXED), org), h(27);
    int64_t pc = result.syms.at("start");
    auto page = [&](int n) {
        Bytes b = bytes_of(n) ? *bytes_of(n) : Bytes();
        b.resize(16384);
        return b;
    };
    h[0] = 0x3F;
    word(h, 15, 0x5C3A);
    h[25] = 1;
    h[26] = 7;
    if (machine->id == 48) {
        word(ram, stack - 2 - 0x4000, pc);
        word(h, 23, stack - 2);
        h.insert(h.end(), ram.begin(), ram.end());
        return h;
    }
    word(h, 23, stack);
    Bytes top = page(0);
    std::copy(top.begin(), top.end(), ram.begin() + 0x8000);
    h.insert(h.end(), ram.begin(), ram.end());
    h.insert(h.end(), {uint8_t(pc & 255), uint8_t(pc >> 8), 0x10, 0});
    for (int n : {1, 3, 4, 6, 7}) {
        Bytes b = page(n);
        h.insert(h.end(), b.begin(), b.end());
    }
    return h;
}

/** A .z80 snapshot: version 1, which is always a 48K machine, or version 3, which names the machine */
Bytes Compiler::z80() const {
    Bytes fixed = memory_of(*bytes_of(FIXED), org), h(87);
    int64_t pc = result.syms.at("start");
    word(h, 8, stack);
    h[10] = 0x3F;
    h[12] = 7 << 1; // border
    word(h, 23, 0x5C3A); // iy
    h[29] = 1; // im 1
    if (!machine->banks()) {
        word(h, 6, pc); // not 0: version 1
        h[12] |= 0x20;  // packed
        h.resize(30);
        Bytes d = squeeze(fixed);
        h.insert(h.end(), d.begin(), d.end());
        h.insert(h.end(), {0, 0xED, 0xED, 0});
        return h;
    }
    h[30] = 55; // size of the second part
    word(h, 32, pc);
    h[34] = uint8_t(machine->z80); // the machine
    h[35] = 0x10;                  // port $7FFD
    h[86] = uint8_t(machine->unlocks ? 0x10 : machine->ports.empty() ? 0 : machine->ports[0].base); // port $EFF7, or $1FFD or $DFFD
    for (int b = 0; b < machine->banks(); b++) {
        Bytes page;
        if (b == 5) page.assign(fixed.begin(), fixed.begin() + 0x4000);
        else if (b == 2) page.assign(fixed.begin() + 0x4000, fixed.begin() + 0x8000);
        else if (bytes_of(b)) page = *bytes_of(b);
        page.resize(16384);
        Bytes d = squeeze(page);
        h.insert(h.end(), {uint8_t(d.size() & 255), uint8_t(d.size() >> 8), uint8_t(b + 3)});
        h.insert(h.end(), d.begin(), d.end());
    }
    return h;
}

/** The MegaLZ packing: the first byte as it is, then bits that say what follows, with bytes in between.
 *  1 byte; 000 ddd one byte from 1 to 8 back; 001 byte: two from up to 256 back; 010 three, 011 more.
 *  Their distance is 0 byte (up to 256) or 1 dddd byte (257 to 4352). */
static Bytes megalz(const Bytes& d) {
    constexpr int LONGEST = 257, NEAR = 256, FAR = 0x1100, TRIES = 200;
    int n = int(d.size());
    auto wide = [](int length) { // bits of the length, if it is 4 or more
        int w = 1;
        while (length - 2 >= 2 << w) w++;
        return w;
    };
    auto cost = [&](int length, int back) { return 3 + (length == 3 ? 0 : 2 * wide(length)) + (back <= NEAR ? 9 : 13); };
    struct Step {
        int length = 1, back = 0;
    };
    vector<Step> best(n);
    vector<int> bits(n + 1), last(1 << 16, -1), before(n, -1);
    auto pair = [&](int i) { return d[i] | d[i + 1] << 8; };
    for (int i = 0; i + 1 < n; i++) before[i] = last[pair(i)], last[pair(i)] = i;
    for (int i = n - 1; i > 0; i--) { // the cheapest way from here to the end
        bits[i] = bits[i + 1] + 9;
        auto take = [&](int length, int back, int price) {
            if (price + bits[i + length] < bits[i]) bits[i] = price + bits[i + length], best[i] = {length, back};
        };
        for (int back = 1; back <= 8 && back <= i; back++)
            if (d[i - back] == d[i]) take(1, back, 6);
        int have = 1, tries = TRIES;
        for (int j = before[i]; j >= 0 && i - j <= FAR && tries-- && have < LONGEST; j = before[j]) {
            int length = 2;
            while (length < LONGEST && i + length < n && d[j + length] == d[i + length]) length++;
            if (i - j <= NEAR) take(2, i - j, 11);
            for (int l = length == LONGEST ? length : std::max(have + 1, 3); l <= length; l++) take(l, i - j, cost(l, i - j));
            have = std::max(have, length);
        }
    }
    Bytes out = {d[0]};
    size_t at = 0;
    int left = 0; // free bits in out[at]
    auto put = [&](int v, int count) {
        while (count--) {
            if (!left) at = out.size(), out.push_back(0), left = 8;
            out[at] |= (v >> count & 1) << --left;
        }
    };
    auto distance = [&](int back) {
        put(back > NEAR, 1);
        if (back > NEAR) put((FAR - back) >> 8, 4);
        out.push_back(uint8_t((back > NEAR ? FAR : NEAR) - back));
    };
    for (int i = 1; i < n; i += best[i].length) {
        auto [length, back] = best[i];
        if (!back) put(1, 1), out.push_back(d[i]);
        else if (length == 1) put(0, 3), put(8 - back, 3);
        else if (length == 2) put(1, 3), out.push_back(uint8_t(NEAR - back));
        else if (length == 3) put(2, 3), distance(back);
        else {
            int w = wide(length);
            put(3, 3), put(1, w), put(length - 2 - (1 << w), w), distance(back);
        }
    }
    put(3, 3), put(1, 9); // the end
    return out;
}

/** An .spg: a program for the TS configuration of the ZX Evolution */
Bytes Compiler::spg() const {
    constexpr int SECTOR = 512, RESIDENT = 0x5B00; // the loader puts a few bytes there, below any program
    Bytes h(1024), data;
    string n = file_name(path);
    if (size_t dot = n.rfind('.'); dot != n.npos && dot > 0) n.resize(dot);
    auto text = [&](size_t at, const string& s) { std::copy_n(s.begin(), std::min<size_t>(s.size(), 32), h.begin() + at); };
    text(0x00, n);
    text(0x20, "SpectrumProg");
    text(0x50, "Bright");
    h[0x2C] = 0x10; // version 1.0
    word(h, 0x30, result.syms.at("start"));
    word(h, 0x32, stack);
    word(h, 0x38, RESIDENT);
    int blocks = 0;
    auto add = [&](int page, int from, Bytes d) { // from is a multiple of 512
        if (d.empty()) return;
        Bytes small = megalz(d);
        auto sectors = [](const Bytes& b) { return (b.size() + SECTOR - 1) / SECTOR; };
        bool packed = sectors(small) < sectors(d);
        if (packed) d = small;
        size_t size = sectors(d);
        d.resize(size * SECTOR);
        size_t at = 0x100 + 3 * blocks++;
        h[at] = uint8_t(from / SECTOR);
        h[at + 1] = uint8_t((size - 1) | (packed ? 0x40 : 0));
        h[at + 2] = uint8_t(page);
        data.insert(data.end(), d.begin(), d.end());
    };
    Bytes ram = memory_of(*bytes_of(FIXED), org);
    int from = org & -SECTOR, end = org + int(bytes_of(FIXED)->size());
    auto part = [&](int a, int b) { return a < b ? Bytes(ram.begin() + (a - 0x4000), ram.begin() + (b - 0x4000)) : Bytes(); };
    add(5, 0, part(0x4000, 0x5B00)); // the screen
    add(5, from & 0x3FFF, part(from, std::min(end, 0x8000)));
    add(2, std::max(from, 0x8000) & 0x3FFF, part(std::max(from, 0x8000), end));
    for (int b = 0; b < machine->banks(); b++)
        if (b != 2 && b != 5 && bytes_of(b)) add(b, 0, *bytes_of(b));
    h[0x100 + 3 * (blocks - 1)] |= 0x80; // the last
    word(h, 0x3A, blocks);
    h.insert(h.end(), data.begin(), data.end());
    return h;
}

/** A .nex: a program for the ZX Spectrum Next */
Bytes Compiler::nex() const {
    Bytes h(512);
    std::copy_n("NextV1.2", 8, h.begin());
    h[8] = machine->ram > 1024;
    h[11] = 7; // the border
    word(h, 12, stack);
    word(h, 14, result.syms.at("start"));
    h[135] = 2, h[137] = 28; // needs version 2.0.28 of the hardware: older ones do not have all instructions
    Bytes ram = memory_of(*bytes_of(FIXED), org);
    auto add = [&](int bank, Bytes d) {
        h[9]++;
        h[18 + bank] = 1;
        d.resize(0x4000);
        h.insert(h.end(), d.begin(), d.end());
    };
    add(5, Bytes(ram.begin(), ram.begin() + 0x4000)); // the format wants these two first
    add(2, Bytes(ram.begin() + 0x4000, ram.begin() + 0x8000));
    for (int b = 0; b < machine->banks(); b++)
        if (b != 2 && b != 5 && bytes_of(b)) add(b, *bytes_of(b));
    return h;
}

/** A tape image with a BASIC loader */
Bytes Compiler::tap() const {
    Bytes out;
    auto block = [&](uint8_t flag, const Bytes& d) {
        out.push_back((d.size() + 2) & 255);
        out.push_back((d.size() + 2) >> 8 & 255);
        out.push_back(flag);
        uint8_t x = flag;
        for (uint8_t b : d) out.push_back(b), x ^= b;
        out.push_back(x);
    };
    string n = file_name(path);
    if (size_t dot = n.rfind('.'); dot != n.npos && dot > 0) n.resize(dot);
    n.resize(10, ' ');
    auto header = [&](uint8_t type, int64_t size, int64_t a, int64_t b) {
        Bytes h = {type};
        h.insert(h.end(), n.begin(), n.end());
        for (int64_t v : {size, a, b}) h.push_back(v & 255), h.push_back(v >> 8 & 255);
        block(0, h);
    };
    auto number = [](int64_t v) { return std::to_string(v) + string({14, 0, 0, char(v & 255), char(v >> 8), 0}); };
    string line = "\xfd" + number(org - 1) + ":\xef\"\"\xaf:\xf9\xc0" + number(result.syms.at("start")) + "\r";
    string bas = string({0, 10, char(line.size() & 255), char(line.size() >> 8)}) + line;
    header(0, int64_t(bas.size()), 10, int64_t(bas.size()));
    block(255, Bytes(bas.begin(), bas.end()));
    const Bytes& c = *bytes_of(FIXED);
    header(3, int64_t(c.size()), org, 32768);
    block(255, c);
    return out;
}

/** Size and cost of every function */
string Compiler::report() const {
    char t[160];
    snprintf(t, sizeof t, "%-26s%6s%10s%9s  arguments / changes\n", "function", "bytes", "worst T", "% frame");
    string o = t;
    for (auto& i : order) {
        int size = 0;
        for (auto& l : i->final)
            if (l.k == 'i') size += l.in->size;
        string ps, worst = "-", part = "-", uses = join(reg_names(i->clob), " ");
        for (auto& s : i->params) ps += (ps.empty() ? "" : " ") + *s.name + ":" + nm(s.loc);
        if (i->w != INF) {
            worst = std::to_string(int64_t(i->w));
            snprintf(t, sizeof t, "%.1f", 100 * i->w / machine->frame);
            part = t;
        }
        snprintf(t, sizeof t, "%-26s%6d%10s%9s  ", i->label.substr(1).c_str(), size, worst.c_str(), part.c_str());
        o += t + (ps.empty() ? "-" : ps) + " / " + (uses.empty() ? "-" : uses) + "\n";
    }
    return o + "\n" + const_cast<Compiler*>(this)->memory_map();
}
