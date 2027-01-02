// Declarations, constants, types, the memory block, and the search for good registers.
#include "codegen.h"
#include <set>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

const vector<Machine> MACHINES = {
    {"48", "Spectrum 48K", 48, 48, 69888, 224, 14335, 0},
    {"128", "Spectrum 128K", 128, 128, 70908, 228, 14361, 4},
    // the ROM of BASIC 48 needs bit 2 of port $1FFD. Banks that a program for the 128K can use are the same
    {"plus3", "Spectrum +3", 3, 128, 70908, 228, 14364, 7, {}, {{0x1FFD, 4}}},
    // bit 5 locks paging on the small ones, and on the others while bit 2 of port $EFF7 is set
    {"pentagon", "Pentagon 128K", 1, 128, 71680, 224, 17988, 9},
    {"pentagon", "Pentagon 512K", 1, 512, 71680, 224, 17988, 9, {6, 7}},
    {"pentagon", "Pentagon 1024K", 1, 1024, 71680, 224, 17988, 9, {6, 7, 5}, {}, false, true},
    {"pentagon", "Pentagon 2048K", 1, 2048, 71680, 224, 17988, 9, {6, 7, 5, 8 + 0}, {{0xDFFD, 0}}, false, true},
    {"pentagon", "Pentagon 4096K", 1, 4096, 71680, 224, 17988, 9, {6, 7, 5, 8 + 0, 8 + 1}, {{0xDFFD, 0}}, false, true},
    {"scorpion", "Scorpion 256K", 4, 256, 69888, 224, 14344, 10, {8 + 4}, {{0x1FFD, 0}}, true},
    {"scorpion", "Scorpion 1024K", 4, 1024, 69888, 224, 14344, 10, {8 + 4, 8 + 6, 8 + 7}, {{0x1FFD, 0}}, true},
    {"scorpion", "Scorpion 2048K", 4, 2048, 69888, 224, 14344, 10, {8 + 4, 16 + 0, 16 + 1, 16 + 2}, {{0x1FFD, 0}, {0xDFFD, 0}}, true},
    // bit 2 of port $1FFD: normal speed
    {"kay", "KAY 256K", 5, 256, 69888, 224, 16128, 66, {8 + 4}, {{0x1FFD, 4}}},
    {"kay", "KAY 1024K", 5, 1024, 69888, 224, 16128, 66, {8 + 4, 8 + 7, 7}, {{0x1FFD, 4}}},
    {"kay", "KAY 2048K", 5, 2048, 69888, 224, 16128, 66, {8 + 4, 8 + 7, 7, 6}, {{0x1FFD, 4}}},
    {"kay", "KAY 4096K", 5, 4096, 69888, 224, 16128, 66, {8 + 4, 8 + 7, 7, 6, 5}, {{0x1FFD, 4}}},
    {"profi", "Profi 1024K", 6, 1024, 69888, 224, 12580, 64, {8 + 0, 8 + 1, 8 + 2}, {{0xDFFD, 0}}},
    {"atm2", "ATM Turbo 2", 2, 128, 69888, 224, 14395, 65}, // other banks can be reached only from TR-DOS
    {"evo", "ZX Evolution", 7, 1024, 71680, 224, 17990, 68, {5, 6, 7}, {}, false, true},
    {"tsconf", "ZX Evolution TS", 8, 4096, 71680, 224, 17990, 67, {8 + 3, 8 + 4, 8 + 5, 8 + 6, 8 + 7}, {{0x13AF, 0}}, false, false, true},
    {"next", "ZX Spectrum Next", 9, 1024, 70908, 228, 14426, 69, {8 + 3, 8 + 4, 8 + 5}, {{-1, 0}}, false, false, true, true},
    {"next", "ZX Spectrum Next 2048K", 9, 2048, 70908, 228, 14426, 69, {8 + 3, 8 + 4, 8 + 5, 8 + 6}, {{-1, 0}}, false, false, true, true},
};

string Machine::port_copy(size_t port) const { return z80n ? "bank_mapped" : "port_" + lower(hex(ports[port].address)); }

string Machine::key() const {
    int n = 0;
    for (auto& m : MACHINES) n += string(m.platform) == platform;
    return n > 1 ? cat(platform, ram) : platform;
}
const vector<std::pair<string, int>> CONSTS = {
    {"BLACK", 0},  {"BLUE", 1},     {"RED", 2},     {"MAGENTA", 3}, {"GREEN", 4}, {"CYAN", 5},    {"YELLOW", 6},
    {"WHITE", 7},  {"BRIGHT", 64},  {"FLASH", 128}, {"true", 1},    {"false", 0}, {"MIRROR", 64}, {"UPSIDE", 128},
    {"SPECTRUM48", 48}, {"SPECTRUM128", 128}, {"PLUS3", 3}, {"PENTAGON", 1}, {"SCORPION", 4}, {"KAY", 5}, {"PROFI", 6}, {"ATM2", 2}, {"EVO", 7}, {"TSCONF", 8}, {"NEXT", 9},
};
const char* const MODE_NAME[] = {"main", "crit", "isr"};

static bool read_file(const string& path, string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::stringstream s;
    s << f.rdbuf();
    out = s.str();
    return true;
}
static string text_file(string s) { return replace(replace(std::move(s), "\r\n", "\n"), "\r", "\n"); }
static string beside(const string& file, const string& name) {
    size_t i = file.find_last_of('/');
    return std::filesystem::path(name).is_absolute() ? name : (i == file.npos ? "" : file.substr(0, i + 1)) + name;
}

Loc place_of(const Places& p, const Key& k) {
    for (auto& x : p)
        if (x.first == k) return x.second;
    return MEM;
}
Places with(Places p, const Key& k, Loc l) {
    for (auto& x : p)
        if (x.first == k) {
            x.second = l;
            return p;
        }
    p.emplace_back(k, l);
    return p;
}

// ---- loading
static Decl* const DATA = [] {
    Decl* d = new Decl();
    d->k = Decl::FN;
    d->line = 1;
    d->n = sym("(data)");
    return d;
}();
static const Places NOWHERE;

Compiler::Compiler(const string& path, const Options& o) : opt(o), path(path) {
    for (auto& [n, v] : o.sets) sets.emplace_back(sym(n), v);
    g0 = std::make_unique<FnGen>(*this, DATA, "_data", Mode::MAIN, NOBANK, NOWHERE);
}
Compiler::~Compiler() = default;

const SrcFile* Compiler::file(const string& path, const string& src) {
    files.push_back(std::make_unique<SrcFile>(SrcFile{path, split(src, '\n')}));
    return files.back().get();
}

void Compiler::load(const string& raw) {
    string src = text_file(raw);
    vector<Decl*> ds = load(src, path);
    stop_if_errors();
    vector<Decl*> target, rest;
    for (Decl* d : ds) (d->k == Decl::TARGET || d->k == Decl::RAM ? target : rest).push_back(d);
    choose(target);
    add_all(rest);
    if (!sets.empty()) {
        stop_if_errors();
        throw CompileError{1, "--set " + *sets[0].first + ": the program has no const with this name"};
    }
    string lib;
    if (prelude_path().empty() || !read_file(prelude_path(), lib)) lib = PRELUDE;
    for (Decl* d : load(text_file(lib), "prelude.bri")) add(d);
    count_arguments();
    for (auto& e : errors)
        if (e.msg.find("argument") != string::npos) stop_if_errors();
    if (memory) attempting(memory->line, memory->file, [&] { read_memory(); });
    for (Decl* g : globals.all()) {
        if (g->k == Decl::GLOBAL) attempting(g->line, g->file, [&] { settle(g); });
        if (g->k == Decl::FN) {
            attempting(g->line, g->file, [&] { g->ret = ty(g->ret); });
            for (auto& p : g->ps) attempting(p.line, g->file, [&] { ty(p.ty); });
        }
        if (g->k == Decl::CONST) attempting(g->line, g->file, [&] { fold(name(g->line, g->n), nullptr); });
    }
    for (Decl* d : structs.all())
        for (auto& f : d->fs) attempting(d->line, d->file, [&] { ty(f.second); });
    stop_if_errors();
    link_functions();
    stop_if_errors();
    fill_regions();
    warn();
    font_names();
    for (Decl* d : asserts) attempting(d->line, d->file, [&] { check_assert(d->line, d->e, d->text, g0.get()); });
    for (Decl* g : globals.all())
        if (g->k == Decl::GLOBAL && g->init && g->init->k != K::Incbin) attempting(g->line, g->file, [&] { values(g->ty, g->init, g); });
    stop_if_errors();
}

vector<Decl*> Compiler::load(const string& src, const string& path) {
    cur = file(path, src);
    vector<std::pair<int, string>> found;
    vector<Decl*> ds = parse(src, &found);
    for (auto& [line, msg] : found) errors.push_back({cur, line, msg});
    return expand(ds);
}

/** An import inside a bank block puts what it brings into that bank */
static void into_bank(const vector<Decl*>& ds, int bank) {
    for (Decl* d : ds) {
        if (d->k == Decl::WHEN) into_bank(d->yes, bank), into_bank(d->no, bank);
        if (can_have_bank(d) && d->bank == Decl::NONE) d->bank = bank;
    }
}

vector<Decl*> Compiler::expand(const vector<Decl*>& ds) {
    vector<Decl*> out;
    const SrcFile* here = cur;
    for (Decl* d : ds) {
        d->file = here;
        if (d->k != Decl::IMPORT) {
            out.push_back(d);
            continue;
        }
        string f = beside(here->path, *d->text), src;
        if (!read_file(f, src)) {
            errors.push_back({here, d->line, "cannot find " + *d->text});
            continue;
        }
        vector<Decl*> more = load(text_file(src), f);
        if (d->bank != Decl::NONE) into_bank(more, d->bank);
        out.insert(out.end(), more.begin(), more.end());
        cur = here;
    }
    return out;
}

/** Work out what machines the lines "target" and "ram" ask for, and take one of them */
void Compiler::choose(const vector<Decl*>& ds) {
    const Decl *target_line = nullptr, *ram_line = nullptr;
    for (const Decl* d : ds) {
        const Decl*& here = d->k == Decl::RAM ? ram_line : target_line;
        cur = d->file;
        if (here) throw CompileError{d->line, string("there is already a ") + (d->k == Decl::RAM ? "ram" : "target") + " line"};
        here = d;
    }
    vector<int> sizes;
    if (ram_line)
        for (auto& x : ram_line->targets) sizes.push_back(atoi(x.c_str()));
    struct Build {
        const Machine* m;
        string label;
        vector<int> asked; // the sizes that it is for
    };
    vector<Build> builds;
    for (const string& n : target_line ? target_line->targets : vector<string>{"48"}) {
        cur = target_line ? target_line->file : ram_line ? ram_line->file : cur;
        int line = target_line ? target_line->line : ram_line ? ram_line->line : 1;
        vector<const Machine*> all;
        vector<Build> here;
        for (auto& m : MACHINES)
            if (n == m.platform) all.push_back(&m); // the smallest one comes first
        if (all.empty()) { // with the memory in the name
            for (auto& m : MACHINES)
                if (n == cat(m.platform, m.ram)) here.push_back({&m, n, {m.ram}});
            if (here.empty()) {
                string names;
                std::set<string> once;
                for (auto& m : MACHINES)
                    if (once.insert(m.platform).second) names += (names.empty() ? "" : ", ") + string(m.platform);
                throw CompileError{line, "unknown target " + repr(n) + "; there are " + names};
            }
        } else if (sizes.empty()) {
            here.push_back({all[0], n, {all[0]->ram}});
        } else {
            for (int size : sizes) {
                auto m = std::find_if(all.begin(), all.end(), [&](const Machine* x) { return x->ram >= size; });
                if (m == all.end()) continue;
                if (!here.empty() && here.back().m == *m) here.back().asked.push_back(size);
                else here.push_back({*m, n, {size}});
            }
            if (here.empty()) {
                cur = ram_line->file;
                throw CompileError{ram_line->line, cat("this program needs ", *std::min_element(sizes.begin(), sizes.end()), "K, and the target ", n, " has at most ", all.back()->ram, "K")};
            }
            if (here.size() > 1)
                for (auto& b : here) b.label = b.m->key();
        }
        for (auto& b : here)
            if (std::none_of(builds.begin(), builds.end(), [&](const Build& x) { return x.m == b.m; })) builds.push_back(b);
    }
    int line = target_line ? target_line->line : 1;
    cur = target_line ? target_line->file : cur;
    first = builds[0].label;
    const Build* chosen = nullptr;
    string names;
    for (auto& b : builds) {
        names += (names.empty() ? "" : ", ") + b.label;
        if (opt.ram && b.m->ram != opt.ram && std::find(b.asked.begin(), b.asked.end(), opt.ram) == b.asked.end()) continue;
        targets.push_back(b.label);
        if (!chosen && (opt.target.empty() || opt.target == b.label || opt.target == b.m->platform || opt.target == b.m->key())) chosen = &b;
    }
    if (!chosen) {
        string what = opt.target.empty() ? "" : repr(opt.target);
        if (opt.ram) what += cat(what.empty() ? "" : " with ", opt.ram, "K");
        throw CompileError{line, "this program is not for " + what + ", only for " + names};
    }
    machine = chosen->m;
    target = chosen->label;
    paged = machine->banks() > 0;
    for (auto& [n, v] : CONSTS) consts[sym(n)] = v;
    consts[sym("MACHINE")] = machine->id;
    consts[sym("BANKS")] = machine->banks();
    consts[sym("FRAME_T")] = machine->frame;
    consts[sym("LINE_T")] = machine->line;
    consts[sym("SCREEN_T")] = machine->screen;
}

/** Register declarations. A "when" waits until everything around it is known. */
void Compiler::add_all(const vector<Decl*>& ds) {
    for (Decl* d : ds) {
        if (d->k == Decl::TARGET || d->k == Decl::RAM) {
            cur = d->file;
            throw CompileError{d->line, string(d->k == Decl::RAM ? "ram" : "target") + " cannot be inside when"};
        }
        if (d->k != Decl::WHEN) attempting(d->line, d->file, [&] { add(d); });
    }
    for (Decl* d : ds) {
        if (d->k != Decl::WHEN) continue;
        cur = d->file;
        Val v = fold(d->e, nullptr);
        if (!v) throw CompileError{d->line, "when needs a condition made of constants that are declared outside it"};
        auto &in = v.truth() ? d->yes : d->no, &not_in = v.truth() ? d->no : d->yes;
        skipped.insert(skipped.end(), not_in.begin(), not_in.end());
        add_all(expand(in));
    }
}

void Compiler::add(Decl* d) {
    Keep keep;
    cur = d->file;
    if (d->k == Decl::MEMORY) {
        if (memory) throw CompileError{d->line, "there is already a memory block"};
        memory = d;
        return;
    }
    if (d->k == Decl::ASSERT) {
        asserts.push_back(d);
        return;
    }
    if ((d->k == Decl::STRUCT || d->k == Decl::ENUM || d->k == Decl::BITS) && (structs.get(d->n) || enums.get(d->n) || bitsets.get(d->n)))
        throw CompileError{d->line, repr(*d->n) + " is defined twice"};
    if (d->k == Decl::BITS) {
        bitsets.set(d->n, d);
        int64_t at = 0;
        d->bit_at.clear();
        for (auto& x : d->items) {
            Val v = x.e ? fold(x.e, nullptr) : Val::of(at);
            if (!v || !v.whole() || v.trunc() < 0 || v.trunc() > 7) throw CompileError{x.line, *x.n + ": a byte has bits 0 to 7"};
            at = v.trunc();
            for (auto& o : d->bit_at)
                if (o.first == x.n) throw CompileError{x.line, *x.n + ": this name is there twice"};
            for (auto& o : d->bit_at)
                if (o.second == at) throw CompileError{x.line, *x.n + ": this bit is there twice"};
            d->bit_at.emplace_back(x.n, int(at++));
        }
        return;
    }
    if (d->k == Decl::STRUCT) return structs.set(d->n, d);
    if (d->k == Decl::ENUM) {
        enums.set(d->n, d);
        Sym before = nullptr;
        for (auto& x : d->items) {
            Decl* c = new Decl();
            c->k = Decl::CONST;
            c->line = x.line;
            c->n = x.n;
            c->file = d->file;
            c->in_enum = d->n;
            c->e = x.e ? x.e : before ? bin(x.line, Op::ADD, name(x.line, before), num(x.line, 1)) : num(x.line, 0); // one more than the name before it
            attempting(d->line, d->file, [&] { add(c); });
            before = x.n;
        }
        return;
    }
    if (globals.get(d->n)) {
        if (d->file->path == "prelude.bri") return; // definitions of the program win
        throw CompileError{d->line, repr(*d->n) + " is defined twice"};
    }
    if (consts.count(d->n)) throw CompileError{d->line, repr(*d->n) + " is a built-in constant"};
    globals.set(d->n, d);
    if (d->k == Decl::CONST)
        for (size_t i = 0; i < sets.size(); i++)
            if (sets[i].first == d->n) {
                d->e = parse_expr(sets[i].second);
                sets.erase(sets.begin() + i);
                break;
            }
    if (d->bank != Decl::NONE && !paged) throw CompileError{d->line, "banks need \"target 128\" or a bigger machine at the top of the file"};
    for (int b = d->bank; d->bank != Decl::NONE && b < d->bank + d->banks; b++)
        if (b == 2 || b == 5 || b < 0 || b >= machine->banks()) {
            string all = "0, 1, 3, 4, 6, 7";
            if (machine->banks() > 8) all += cat(", and 8 to ", machine->banks() - 1);
            throw CompileError{d->line, cat("there is no bank ", b, " to use on the ", machine->name, ": ", all, " (5 and 2 are always mapped at $4000 and $8000)")};
        }
    if (d->banks > 1)
        for (auto& [n, g] : globals.items())
            if (g->banks > 1 && g->bank < d->bank + d->banks && d->bank < g->bank + g->banks && (g->bank != d->bank || g->banks != d->banks))
                throw CompileError{d->line, cat("the banks ", d->bank, "..", d->bank + d->banks, " overlap with ", g->bank, "..", g->bank + g->banks, " of ", repr(*g->n))};
    if (d->k == Decl::SPRITE) sprite(d);
    if (d->k == Decl::FONT) font(d);
}

// ---- the memory block
void Compiler::read_memory() {
    cur = memory->file;
    for (auto& m : memory->items) {
        if (m.off) {
            quiet = true;
            continue;
        }
        Val lo = fold(m.e, g0.get()), hi = m.hi ? fold(m.hi, g0.get()) : Val();
        if (!lo || (m.hi && !hi)) throw CompileError{m.line, "addresses in the memory block must be constants"};
        int64_t a = lo.trunc(), b = hi ? hi.trunc() : -1;
        if (a < 0x4000 || a > 0xFFFF || (hi && (b < a || b > 0xFFFF))) throw CompileError{m.line, "addresses go from $4000 to $FFFF, lowest first"};
        if (paged && (hi ? b : a) > (*m.n == "stack" && !hi ? 0xC000 : 0xBFFF))
            throw CompileError{m.line, "with banks everything from $C000 up is paged; use bank blocks for it"};
        if (fixed_places.count(*m.n) || regions.count(m.n)) throw CompileError{m.line, *m.n + " is given twice"};
        if (*m.n == "program" || *m.n == "stack" || *m.n == "interrupts" || *m.n == "shifts") fixed_places[*m.n] = {a, b, m.line};
        else if (!hi) throw CompileError{m.line, *m.n + " is a region and needs a range, like $5B00..$7FFF"};
        else if (globals.get(m.n)) throw CompileError{m.line, repr(*m.n) + " is already the name of something else"};
        else regions[m.n] = {a, b};
    }
    if (auto p = fixed_places.find("program"); p != fixed_places.end()) {
        org = int(p->second.a);
        if (org < 0x5E00) throw CompileError{p->second.line, "the program can start at $5E00 or later; the tape loader lives below"};
    }
    if (auto p = fixed_places.find("shifts"); p != fixed_places.end())
        if (p->second.b >= 0 || p->second.a & 255) throw CompileError{p->second.line, "shifts takes one address, on a page boundary, like $F000"};
    if (auto p = fixed_places.find("interrupts"); p != fixed_places.end()) {
        auto [a, b, line] = p->second;
        if (b >= 0) throw CompileError{line, "interrupts takes one address"};
        if (a & 255) throw CompileError{line, "the interrupt table must start on a page boundary, like $FD00"};
        if (a < 0x8000 || a > (paged ? 0xBE00 : 0xFD00))
            throw CompileError{line, string("the interrupt table goes from $8000 (lower down it causes snow on the screen) to ") + (paged ? "$BE00" : "$FD00")};
    }
}

void Compiler::put(Decl* g, Val addr) {
    if (!addr) throw CompileError{g->line, "after \"at\" comes a constant address or a region of the memory block"};
    g->addr = addr.trunc();
    if (g->addr < 0x4000 || g->addr > 0xFFFF) throw CompileError{g->line, *g->n + " must be between $4000 and $FFFF"};
    if (g->on_page && g->addr & 255) throw CompileError{g->line, "$" + hex(g->addr) + " is not a page boundary"};
}

/** Place every buffer that names a region: in order, each at the lowest free address */
void Compiler::fill_regions() {
    vector<Decl*> placed;
    for (Decl* g : globals.all())
        if (g->k == Decl::GLOBAL && g->addr >= 0) placed.push_back(g);
    for (Decl* g : in_regions) {
        cur = g->file;
        auto [first, last] = regions[g->at->n];
        int64_t size = sizeof_(g->ty), step = g->on_page ? 256 : 1;
        auto up = [&](int64_t a) { return (a + step - 1) / step * step; };
        int64_t a = up(first);
        for (;;) {
            Decl* hit = nullptr;
            for (Decl* p : placed)
                if (p->addr < a + size && a < p->addr + sizeof_(p->ty)) {
                    hit = p;
                    break;
                }
            if (!hit) break;
            a = up(hit->addr + sizeof_(hit->ty));
        }
        if (a + size - 1 > last)
            throw CompileError{g->line, cat(g->n, " (", size, " bytes) does not fit in ", g->at->n, ": it would end at $", hex(a + size - 1), ", past $", hex(last))};
        g->addr = a;
        placed.push_back(g);
    }
    for (Decl* g : placed) // a small array on a page boundary is indexed through its low byte alone
        if (!(g->addr & 255) && is_arr(g->ty) && sizeof_(g->ty->el) == 1 && g->ty->n <= 256) g->layout = Layout::ALIGN;
}

// ---- types
const Type* Compiler::ty(const Type* t) {
    if (!t || t->k <= Type::BITS) return t;
    auto i = resolved.find(t);
    if (i != resolved.end()) return i->second;
    const Type* r = t;
    switch (t->k) {
        case Type::PTR: r = t_ptr(ty(t->el)); break;
        case Type::FN: {
            vector<const Type*> ps;
            for (auto p : t->ps) ps.push_back(ty(p));
            r = t_fn(ps, ty(t->ret));
            break;
        }
        case Type::ARR: {
            int64_t n = t->n;
            if (t->dim) {
                Val v = fold(t->dim, nullptr);
                if (!v) throw CompileError{t->dim->line, "array size must be a constant"};
                n = v.trunc();
            }
            r = t_arr(n, ty(t->el));
            break;
        }
        default:
            if (bitsets.get(t->name)) r = t_bits(t->name);
            else if (enums.get(t->name)) r = enum_top(t->name) <= 256 ? T_u8 : T_u16;
            else if (!structs.get(t->name)) throw CompileError{0, "unknown type " + repr(*t->name)};
    }
    return resolved[t] = r;
}

int64_t Compiler::sizeof_(const Type* t) {
    if (is8(t)) return 1;
    if (t->k == Type::U16 || t->k == Type::I16 || t->k == Type::PTR || t->k == Type::NUM) return 2;
    if (t->k == Type::ARR) return t->n * sizeof_(t->el);
    if (t->k == Type::FN) throw CompileError{0, "a function has no size; only its address can be stored"};
    int64_t s = 0;
    for (auto& f : structs.get(t->name)->fs) s += sizeof_(ty(f.second));
    return s;
}

std::pair<int64_t, const Type*> Compiler::field(Sym s, Sym f, FnGen& gen) {
    int64_t o = 0;
    for (auto& [n, x] : structs.get(s)->fs) {
        const Type* t = ty(x);
        if (n == f) return {o, t};
        o += sizeof_(t);
    }
    gen.err("struct " + *s + " has no field " + repr(*f));
}

/** One more than the biggest value of an enum: the size of a table indexed by it */
int64_t Compiler::enum_top(Sym n) {
    auto i = tops.find(n);
    if (i != tops.end()) return i->second;
    Decl* d = enums.get(n);
    int64_t top = -1;
    bool bad = false;
    for (auto& x : d->items) {
        Val v = fold(name(x.line, x.n), nullptr);
        if (!v || !v.whole() || v.trunc() < 0 || v.trunc() > 65535) bad = true;
        else top = std::max(top, v.trunc());
    }
    if (bad) throw CompileError{d->line, "the values of enum " + *n + " must be whole numbers from 0 to 65535"};
    return tops[n] = top + 1;
}

// ---- variables and tables
void Compiler::settle(Decl* g) {
    Keep keep;
    cur = g->file;
    const Type* t = ty(g->ty);
    g->label = "_" + *g->n;
    if (g->at) {
        if (g->at->k == K::Name && regions.count(g->at->n)) in_regions.push_back(g); // placed when all sizes are known
        else put(g, fold(g->at, g0.get()));
    }
    Node* i = g->init;
    if (i && i->k == K::Incbin) {
        string raw;
        if (!read_file(beside(g->file->path, *i->s), raw)) throw CompileError{g->line, "cannot find " + *i->s};
        g->raw.assign(raw.begin(), raw.end());
        g->has_raw = true;
        if (!is_arr(t)) throw CompileError{g->line, "incbin needs an array type"};
        if (g->banks > 1) { // each bank has a part of the file
            int64_t part = t->n < 0 ? 16384 : sizeof_(t), need = (int64_t(g->raw.size()) + part - 1) / part;
            if (need > g->banks)
                throw CompileError{g->line, cat(*i->s, " has ", g->raw.size(), " bytes: that takes ", need, " banks with ", part, " in each, and here are ", g->banks)};
            g->raw.resize(part * g->banks);
            t = t_arr(part / sizeof_(t->el), t->el);
        } else t = t_arr(int64_t(g->raw.size()), t->el);
    } else if (is_arr(t) && t->n < 0) {
        if (!i || (i->k != K::List && i->k != K::Str)) throw CompileError{g->line, "size _ needs a list or string"};
        t = t_arr(i->k == K::List ? i->args->n : int64_t(letters(*i->s).size()) + 1, t->el);
    }
    g->ty = t;
    if (i) g->init = hoist(t, i, g);
    if (g->layout == Layout::SPLIT && !(is_arr(t) && is16(t->el) && t->n <= 256)) throw CompileError{g->line, "split tables hold up to 256 words"};
    if (g->layout == Layout::ALIGN && !(is_arr(t) && sizeof_(t) <= 65536)) throw CompileError{g->line, "aligned needs an array"};
    if (g->layout == Layout::ALIGN && t->n > 256) g->layout = Layout::NO, g->page = true; // it begins a page, but an index has two bytes
}

/** Where a pointer is wanted and a list is given, store the list on its own and use its address */
Node* Compiler::hoist(const Type* t, Node* e, Decl* g) {
    if (e->k != K::List) return e;
    if (is_arr(t)) {
        for (Node*& x : *e->args) x = hoist(t->el, x, g);
    } else if (is_struct(t)) {
        auto& fs = structs.get(t->name)->fs;
        for (int i = 0; i < e->args->n && i < int(fs.size()); i++) (*e->args)[i] = hoist(ty(fs[i].second), (*e->args)[i], g);
    } else if (is_ptr(t) && !g->ro) throw CompileError{e->line, "a list behind a pointer can only be in a table, not in a var"};
    else if (is_ptr(t)) {
        // a pointer to a struct takes one struct, or a list of them
        bool one = is_struct(t->el) && !std::all_of(e->args->begin(), e->args->end(), [](Node* x) { return x->k == K::List; });
        Decl* d = new Decl();
        d->k = Decl::GLOBAL;
        d->line = e->line;
        d->n = sym(cat("_", g->n, "_", globals.items().size()));
        d->ty = one ? t->el : t_arr(e->args->n, t->el);
        d->init = e;
        d->bank = g->bank;
        d->ro = true;
        d->file = g->file;
        globals.set(d->n, d);
        settle(d);
        Node* n = name(e->line, d->n);
        return one ? unary(K::Ref, e->line, n) : n;
    }
    return e;
}

/** Flatten an initial value: width and text of each number */
vector<std::pair<int, string>> Compiler::values(const Type* t, const Node* e, Decl* g) {
    using V = vector<std::pair<int, string>>;
    V out;
    auto add = [&](const V& v) { out.insert(out.end(), v.begin(), v.end()); };
    if (is_arr(t)) {
        if (!e || (e->k != K::Lam && e->k != K::Str && e->k != K::List)) {
            V v = values(t->el, e, g);
            for (int64_t i = 0; i < t->n; i++) add(v);
        } else if (e->k == K::Lam) {
            for (int64_t i = 0; i < t->n; i++) {
                Entity x;
                x.k = Entity::INT;
                x.v = i;
                g0->scopes = {{{e->n, x}}};
                add(values(t->el, e->a, g));
            }
            g0->scopes.clear();
        } else if (e->k == K::Str) {
            auto b = letters(*e->s);
            if (int64_t(b.size()) > t->n) throw CompileError{e->line, "string is longer than the array"};
            b.resize(t->n);
            for (auto c : b) out.emplace_back(1, std::to_string(c));
        } else {
            if (e->args->n != t->n) throw CompileError{e->line, cat("expected ", t->n, " values, found ", e->args->n)};
            for (Node* x : *e->args) add(values(t->el, x, g));
        }
        return out;
    }
    if (is_struct(t)) {
        auto& fs = structs.get(t->name)->fs;
        if (e && (e->k != K::List || e->args->n != int(fs.size()))) throw CompileError{e->line, cat(t->name, " needs a list of ", fs.size(), " values")};
        for (size_t i = 0; i < fs.size(); i++) add(values(ty(fs[i].second), e ? (*e->args)[int(i)] : nullptr, g));
        return out;
    }
    if (!e) return {{int(sizeof_(t)), "0"}};
    g0->line = e->line;
    if (is8(t)) {
        Val v = fold(e, g0.get());
        if (!v) throw CompileError{e->line, "initial values must be known at compile time"};
        return {{1, g0->imm8(v)}};
    }
    auto s = g0->symconst(e);
    if (!s) throw CompileError{e->line, "initial values must be known at compile time"};
    return {{2, *s}};
}

// ---- constants
int64_t scr_addr(int64_t x, int64_t y) { return 0x4000 | (y & 0xC0) << 5 | (y & 7) << 8 | (y & 0x38) << 2 | (x >> 3 & 31); }
int64_t cell_addr(int64_t c, int64_t r) { return 0x4000 | (r & 24) << 8 | (r & 7) << 5 | (c & 31); }
int64_t attr_addr(int64_t c, int64_t r) { return 0x5800 + r * 32 + c; }

/** Value of an expression if it is known at compile time */
Val Compiler::fold(const Node* e, FnGen* gen) {
    if (e->k == K::Num) return e->v;
    Val v = fold0(e, gen);
    if (v && gen && ((e->k == K::Un && e->op != Op::NOT) || (e->k == K::Bin && !is_cmp(e->op) && !is_logic(e->op)))) return wrap(gen->typeof_(e), v);
    return v;
}

static int64_t shifted(int64_t a, int64_t n) { return n >= 63 ? 0 : a << n; }

Val Compiler::fold0(const Node* e, FnGen* gen) {
    switch (e->k) {
        case K::Name: {
            if (gen)
                if (const Entity* x = gen->find(e->n)) return x->k == Entity::INT ? Val::of(x->v) : Val();
            Decl* g = globals.get(e->n);
            if (!g) {
                auto c = consts.find(e->n);
                return c == consts.end() ? Val() : Val::of(c->second);
            }
            if (g->k != Decl::CONST) return {};
            auto known = const_values.find(g);
            if (known != const_values.end()) return known->second;
            if (std::find(consting.begin(), consting.end(), e->n) != consting.end()) throw CompileError{g->line, repr(*e->n) + " is defined in terms of itself"};
            consting.push_back(e->n);
            Val v = fold(g->e, nullptr);
            consting.pop_back();
            if (v) return const_values[g] = v;
            Sym lost = nullptr;
            walk(g->e, [&](Node* x) {
                if (!lost && x->k == K::Name && !globals.get(x->n) && !consts.count(x->n)) lost = x->n;
            });
            throw CompileError{g->line, lost ? "unknown name " + repr(*lost) : repr(*e->n) + " is not a compile-time constant"};
        }
        case K::Un: {
            Val v = fold(e->a, gen);
            if (!v) return v;
            if (e->op == Op::NOT) return Val::of(!v.truth());
            if (e->op == Op::INV) return Val::of(~v.trunc());
            return v.k == 'i' ? Val::of(-v.i) : Val::real(-v.d);
        }
        case K::Bin: {
            Val a = fold(e->a, gen);
            if (!a) return a;
            Val b = fold(e->b, gen);
            if (!b) return b;
            bool ints = a.k == 'i' && b.k == 'i';
            switch (e->op) {
                case Op::ADD: return ints ? Val::of(a.i + b.i) : Val::real(a.num() + b.num());
                case Op::SUB: return ints ? Val::of(a.i - b.i) : Val::real(a.num() - b.num());
                case Op::MUL: return ints ? Val::of(a.i * b.i) : Val::real(a.num() * b.num());
                case Op::DIV: case Op::MOD: {
                    if (!b.truth()) throw CompileError{e->line, "division by zero"};
                    if (ints) {
                        int64_t q = a.i / b.i, r = a.i % b.i;
                        if (r && (r < 0) != (b.i < 0)) q--, r += b.i; // rounds down
                        return Val::of(e->op == Op::DIV ? q : r);
                    }
                    if (e->op == Op::DIV) return Val::real(a.num() / b.num());
                    double r = std::fmod(a.num(), b.num());
                    if (r != 0 && (r < 0) != (b.num() < 0)) r += b.num();
                    return Val::real(r);
                }
                case Op::EQ: return Val::of(::compare(a, b) == 0);
                case Op::NE: return Val::of(::compare(a, b) != 0);
                case Op::LT: return Val::of(::compare(a, b) < 0);
                case Op::GT: return Val::of(::compare(a, b) > 0);
                case Op::LE: return Val::of(::compare(a, b) <= 0);
                case Op::GE: return Val::of(::compare(a, b) >= 0);
                case Op::LAND: return Val::of(a.truth() && b.truth());
                case Op::LOR: return Val::of(a.truth() || b.truth());
                default: break;
            }
            int64_t x = a.trunc(), y = b.trunc();
            switch (e->op) {
                case Op::AND: return Val::of(x & y);
                case Op::OR: return Val::of(x | y);
                case Op::XOR: return Val::of(x ^ y);
                default: break;
            }
            if (y < 0) throw CompileError{e->line, "negative shift"};
            return Val::of(e->op == Op::SHL ? shifted(x, y) : x >> std::min<int64_t>(y, 63));
        }
        case K::Field:
            if (Decl* g = banked(e, gen)) return Val::of(g->bank);
            if (e->a->k == K::Name && bitsets.get(e->a->n) && !(gen && gen->find(e->a->n))) return Val::of(bit_mask(e->a->n, e->n, gen, e->line));
            if (e->n == S_lo || e->n == S_hi) {
                Val v = fold(e->a, gen);
                return v ? Val::of(v.trunc() >> (e->n == S_hi ? 8 : 0) & 255) : v;
            }
            return {};
        case K::Call: return builtin(e, gen);
        default: return {};
    }
}

/** The global whose bank this expression asks for, or nullptr */
Decl* Compiler::banked(const Node* e, FnGen* gen) {
    static const Sym S_bank = sym("bank");
    if (e->k != K::Field || e->n != S_bank || e->a->k != K::Name || (gen && gen->find(e->a->n))) return nullptr;
    Decl* g = globals.get(e->a->n);
    return g && g->bank != Decl::NONE && !(g->k == Decl::GLOBAL && (is_struct(g->ty) || is_structptr(g->ty))) ? g : nullptr;
}

int Compiler::bit_mask(Sym bits, Sym f, FnGen* gen, int line) {
    for (auto& [n, at] : bitsets.get(bits)->bit_at)
        if (n == f) return 1 << at;
    throw CompileError{line ? line : gen->line, "bits " + *bits + " has no " + repr(*f)};
}

/** A call of a function that works at compile time, with constant arguments */
Val Compiler::builtin(const Node* e, FnGen* gen) {
    enum F { SIN, COS, ABS, MIN, MAX, ROUND, INT, POW, ATAN2, INK, PAPER, WORD, U8, HIGH, LOW, U16, I8, SCR, CELL, ATTR, LEN, SIZEOF };
    static const std::unordered_map<Sym, F> all = [] {
        std::unordered_map<Sym, F> m;
        int i = 0;
        for (const char* n : {"sin", "cos", "abs", "min", "max", "round", "int", "pow", "atan2", "ink", "paper", "word", "u8", "high", "low", "u16", "i8", "scr", "cell", "attr", "len", "sizeof"})
            m[sym(n)] = F(i++);
        return m;
    }();
    auto found = all.find(e->n);
    if (found == all.end()) return {};
    F f = found->second;
    const List& args = *e->args;
    if (f == LEN) {
        if (args.n && args[0]->k == K::Name && enums.get(args[0]->n)) return Val::of(enum_top(args[0]->n));
        if (!gen) return {};
        const Type* t = gen->typeof_(args[0]);
        if (!is_arr(t)) gen->err("len() needs an array");
        return Val::of(t->n);
    }
    if (f == SIZEOF) {
        if (args.n != 1) return {};
        Sym n = args[0]->k == K::Name ? args[0]->n : nullptr;
        if (n && (structs.get(n) || enums.get(n))) return Val::of(sizeof_(ty(t_struct(n))));
        if (n && (n == S_u8 || n == S_i8 || n == S_bool)) return Val::of(1);
        if (n && (n == S_u16 || n == S_i16)) return Val::of(2);
        return gen ? Val::of(sizeof_(gen->typeof_(args[0]))) : Val();
    }
    Val x[3];
    bool known = true;
    for (int i = 0; i < args.n; i++) {
        Val v = fold(args[i], gen);
        if (i < 3) x[i] = v;
        known &= bool(v);
    }
    if (!known) return {};
    auto need = [&](int n, bool ints = false) {
        bool ok = args.n == n;
        for (int i = 0; ints && ok && i < n; i++) ok = x[i].k == 'i';
        if (!ok) throw CompileError{e->line, "wrong arguments for " + *e->n + "()"};
    };
    int64_t a = x[0].k ? x[0].trunc() : 0;
    switch (f) {
        case SIN: return need(1), Val::real(std::sin(x[0].num()));
        case COS: return need(1), Val::real(std::cos(x[0].num()));
        case ABS: return need(1), x[0].k == 'i' ? Val::of(std::abs(x[0].i)) : Val::real(std::fabs(x[0].d));
        case MIN: return need(2), ::compare(x[1], x[0]) < 0 ? x[1] : x[0];
        case MAX: return need(2), ::compare(x[1], x[0]) > 0 ? x[1] : x[0];
        case ROUND: return need(1), Val::of(x[0].round());
        case INT: return need(1), Val::of(a);
        case POW: {
            need(2);
            if (x[0].k == 'i' && x[1].k == 'i' && x[1].i >= 0) {
                int64_t r = 1;
                for (int64_t i = 0; i < std::min<int64_t>(x[1].i, 64); i++) r *= x[0].i;
                return Val::of(r);
            }
            return Val::real(std::pow(x[0].num(), x[1].num()));
        }
        case ATAN2: return need(2), Val::real(std::atan2(x[0].num(), x[1].num()));
        case INK: return need(1), x[0];
        case PAPER: return need(1, true), Val::of(x[0].i * 8);
        case WORD: return need(2, true), Val::of((x[0].i & 255) << 8 | (x[1].i & 255));
        case U8: case LOW: return need(1), Val::of(a & 255);
        case HIGH: return need(1), Val::of(a >> 8 & 255);
        case U16: return need(1), Val::of(a & 65535);
        case I8: return need(1), Val::of(int8_t(a & 255));
        case SCR: return need(2, true), Val::of(scr_addr(x[0].i, x[1].i));
        case CELL: return need(2, true), Val::of(cell_addr(x[0].i, x[1].i));
        case ATTR: return need(2, true), Val::of(attr_addr(x[0].i, x[1].i));
        default: return {};
    }
}

Sym Compiler::string_label(Sym s) {
    Sym& l = string_at[s];
    if (!l) {
        l = sym(cat("str_", strings.size()));
        strings.emplace_back(s, l);
    }
    return l;
}

Sym Compiler::srcline(int ln, const SrcFile* f) {
    auto [i, fresh] = srclines.try_emplace({f, ln}, nullptr);
    if (fresh && ln > 0 && ln <= int(f->lines.size())) {
        const string& l = f->lines[ln - 1];
        string t = strip(string_view(l).substr(0, l.find("//")));
        if (!t.empty()) i->second = sym(cat(ln, ": ", t));
    }
    return i->second;
}

// ---- pointers to functions
const Type* Compiler::signature(Decl* f) {
    vector<const Type*> ps;
    for (auto& p : f->ps) ps.push_back(ty(p.ty));
    return t_fn(ps, f->ret);
}

/** The registers that carry the arguments of a call through a pointer. False if there are too many. */
bool Compiler::convention(const vector<const Type*>& types, vector<Loc>& out) {
    vector<Loc> left = {IX, DE, BC};
    auto has = [&](Loc l) { return std::find(left.begin(), left.end(), l) != left.end(); };
    auto drop = [&](Loc l) { left.erase(std::find(left.begin(), left.end(), l)); };
    out.clear();
    for (auto t : types) {
        Loc r = NOLOC;
        if (is16(t)) {
            for (Loc p : left)
                if (r == NOLOC && (p != IX || is_structptr(t)) && !is_reg8(p)) r = p;
        } else if (is8(t)) {
            for (Loc p : {B, C, D, E})
                if (r == NOLOC && (has(pair_with(p)) || has(p))) r = p;
            if (r != NOLOC && has(pair_with(r))) { // the other half stays available
                drop(pair_with(r));
                for (Loc q : regs_of(pair_with(r))) left.push_back(q);
            }
        }
        if (r == NOLOC) return false;
        drop(r);
        out.push_back(r);
    }
    return true;
}

/** Find the functions whose address is used, and the calls that go through a pointer */
void Compiler::link_functions() {
    Keep keep;
    for (Decl* g : globals.all()) {
        if (g->k != Decl::FN && g->k != Decl::GLOBAL && g->k != Decl::CONST) continue;
        Names mine;
        if (g->k == Decl::FN) {
            for (auto& p : g->ps) mine.add(p.n);
            mine.add(var_names(g->body));
            mine.add(loop_names(g->body));
        }
        vector<Node*> nodes;
        outer_nodes(g, [&](Node* x) { nodes.push_back(x); });
        for (Node* x : nodes) {
            if (x->k == K::Call && x->n != S_empty && arguments_of(x->n) < 0) {
                Decl* f = globals.get(x->n);
                if (f ? f->k == Decl::GLOBAL : mine.has(x->n)) {
                    x->a = name(x->line, x->n);
                    x->n = S_empty;
                }
            }
            if (x->k != K::Name) continue;
            Decl* f = globals.get(x->n);
            if (f && f->k == Decl::FN && !f->taken) {
                cur = g->file;
                attempting(g->line, g->file, [&] { take_address(f, x->line); });
            }
        }
    }
}

/** Give a function the fixed argument registers that calls through a pointer rely on */
void Compiler::take_address(Decl* f, int line) {
    if (f->inl || f->irq || f->n == S_main)
        throw CompileError{line, *f->n + ": " + (f->inl ? "an inline function" : "this function") + " has no address to use"};
    f->taken = true;
    taken.push_back(f);
    if (!convention(signature(f)->ps, f->brought)) throw CompileError{line, *f->n + "() has more arguments than a call through a pointer can carry"};
}

InstP Compiler::pointed_at(Decl* f, int line) {
    return instance(f, usual(), !paged ? NOBANK : f->bank == Decl::NONE ? 0 : f->bank, line);
}

// ---- versions of a function
std::pair<bool, bool> Compiler::traits(Decl* f, vector<Decl*> seen) {
    if (f->needs_mode >= 0) return {f->needs_mode, f->needs_bank};
    if (std::find(seen.begin(), seen.end(), f) != seen.end()) return {false, false};
    bool m = false, b = f->bank != Decl::NONE, first = seen.empty();
    seen.push_back(f);
    auto also = [&](Decl* g) {
        auto [p, q] = traits(g, seen);
        m |= p;
        b |= q;
    };
    auto get = [&](Sym n) { return n ? globals.get(n) : nullptr; };
    outer_nodes(f, [&](Node* x) {
        switch (x->k) {
            case K::Critical: case K::Stack: case K::Wait: case K::Flip: m = true; break;
            case K::WithBank: m = b = true; break;
            case K::Name:
                if (Decl* g = get(x->n)) b |= g->bank != Decl::NONE;
                m |= isr_writes.count(x->n) > 0;
                break;
            case K::Draw: {
                Decl* g = get(x->n);
                if (x->a || (g && g->loose)) m = true; // interrupts are off while it draws
                if (*x->s == "back_" || (g && g->bank != Decl::NONE)) b = true;
                break;
            }
            case K::Print: {
                Decl* g = get(x->to);
                if (!x->s->empty() || (g && g->bank != Decl::NONE)) b = true;
                break;
            }
            case K::Call:
                if (starts(*x->n, "back_")) b = true;
                if (x->a)
                    for (Decl* g : taken) also(g);
                if (Decl* g = get(x->n); g && g->k == Decl::FN) also(g);
                break;
            default: break;
        }
    });
    if (first) f->needs_mode = m, f->needs_bank = b;
    return {m, b};
}

/** All functions that f can call, and f itself */
vector<Decl*> Compiler::reach(Decl* f) {
    vector<Decl*> seen;
    std::unordered_set<Decl*> have;
    std::function<void(Decl*)> go = [&](Decl* f) {
        if (!have.insert(f).second) return;
        seen.push_back(f);
        auto visit = [&](Sym n) {
            Decl* g = globals.get(n);
            if (g && g->k == Decl::FN) go(g);
        };
        vector<Node*> nodes;
        outer_nodes(f, [&](Node* x) {
            if (x->k == K::Name || x->k == K::Call || x->k == K::Print) nodes.push_back(x);
        });
        for (Node* x : nodes) {
            if (x->k == K::Name) visit(x->n);
            else if (x->k == K::Print) {
                if (!x->to && !x->d && !x->e) visit(S_print_str), visit(S_print_num);
            } else if (x->n != S_empty) visit(x->n);
            else
                for (Decl* g : taken) visit(g->n);
        }
    };
    go(f);
    return seen;
}

InstP Compiler::instance(Decl* f, Mode mode, int bank, int line) {
    auto [m, b] = traits(f);
    Mode md = mode == Mode::ISR || m ? mode : Mode::MAIN;
    int bk = b ? bank : NOBANK;
    InstKey key{f, md, bk};
    auto known = insts.find(key);
    if (known != insts.end()) return known->second;
    if (std::find(active.begin(), active.end(), f) != active.end()) {
        string chain;
        for (Decl* g : active) chain += *g->n + " -> ";
        throw CompileError{line, *f->n + "() calls itself (" + chain + *f->n + "); Bright locals are static, so recursion is not possible"};
    }
    string label = "_" + *f->n;
    if (md != Mode::MAIN && md != usual() && !f->irq) label += string("_") + MODE_NAME[int(md)];
    if (bk == VARIED) label += "_bn";
    if (bk > 0 && bk != f->bank) label += cat("_b", bk);
    active.push_back(f);
    const SrcFile* keep = cur;
    cur = f->file;
    f->ps_ty.clear();
    for (auto& p : f->ps) f->ps_ty.push_back(ty(p.ty));
    InstP i = search(f, label, md, b ? bk : md == Mode::ISR ? UNKNOWN : 0);
    active.pop_back();
    insts[key] = i;
    order.push_back(i);
    if (f->budget && !checking) {
        Val v = fold(f->budget, nullptr);
        if (i->w == INF) errors.push_back({f->file, f->line, *f->n + "() has a budget but no upper bound: " + i->why});
        else if (i->w > v.num())
            errors.push_back({f->file, f->line, cat(f->n, "() can take ", int64_t(i->w), "T, over its budget of ", v.trunc(), "T by ", int64_t(i->w - v.num()), "T")});
    }
    cur = keep;
    return i;
}

/** How many places call this function */
int Compiler::calls_of(Decl* f) {
    if (!calls_known) {
        calls_known = true;
        for (Decl* g : globals.all())
            if (g->k == Decl::FN)
                walk(g->body, [&](Node* x) {
                    if (x->k == K::Call) calls[x->n]++;
                    else if (x->k == K::Print) calls[x->a->k == K::Str ? S_print_str : S_print_num]++;
                });
    }
    auto i = calls.find(starts(*f->n, "print_") ? sym(f->n->substr(0, 9)) : f->n);
    return i == calls.end() ? 1 : std::max(1, i->second);
}

/** Can this table be kept from crossing a page? Then the high byte of its elements is known. */
bool Compiler::in_one_page(Decl* g, int64_t size) {
    if (!g || g->k != Decl::GLOBAL || size > 256) return false;
    if (g->addr >= 0) return (g->addr & 255) <= 256 - size;
    if (g->layout == Layout::NO) g->whole = int(size);
    return true;
}

/** Label of a local that lives in memory */
Sym Compiler::memlabel(const string& fn, Key key, Sym name) {
    Sym& l = memlabels[{fn, key}];
    if (!l) {
        string base = fn + "__";
        for (char c : *name)
            if (is_word(c) && !(c & 0x80)) base += c;
        l = sym(base);
        for (int n = 2; memlabels_used.count(l); n++) l = sym(cat(base, n));
        memlabels_used.insert(l);
    }
    return l;
}

/** Does every way through this block end by returning? */
static bool returns(const List* b) {
    if (!b || !b->n) return false;
    const Node* l = (*b)[b->n - 1];
    if (l->k == K::Return) return true;
    if (l->k == K::If) return l->other && returns(l->body) && returns(l->other);
    if (l->k == K::While) return l->a->k == K::Num;
    if (l->k != K::Match || !l->other || !returns(l->other)) return false;
    for (int i = 0; i < l->ncases; i++)
        if (!returns(l->cases[i].body)) return false;
    return true;
}

/** Compile a function with one particular choice of registers */
InstP Compiler::attempt(Decl* f, const string& label, Mode mode, int bank, const Places& am) {
    struct Scratch { // what is made here is forgotten afterwards
        Arena* old = arena;
        Arena::Mark mark = scratch.mark();
        Scratch() { arena = &scratch; }
        ~Scratch() {
            scratch.back(mark);
            arena = old;
        }
    } temporary;
    FnGen g(*this, f, label, mode, bank, am);
    lastslots = g.slots;
    g.scopes.emplace_back();
    vector<Slot*> ps;
    for (size_t x = 0; x < f->ps.size(); x++) {
        Param& p = f->ps[x];
        const Type* t = f->ps_ty[x];
        for (auto& o : g.scopes[0])
            if (o.first == p.n) throw CompileError{p.line, "parameter " + repr(*p.n) + " appears twice"};
        g.line = p.line;
        Slot* s = g.declare(p.n, t, p.reg, {f, int(x)});
        s->written = p.ty;
        g.set(p.n, s);
        ps.push_back(s);
        if (f->taken) continue;
        bool thing = is_structptr(t); // callers usually have those in ix
        bool far = is_shadow(s->loc) || is_half(s->loc) || is_idx(s->loc);
        double away = s->loc == MEM ? 4 * thing + 3 : far ? 2 : 0;
        g.around += calls_of(f) * (!thing ? away : s->loc == IX ? 0 : away + 3);
        if (thing) {
            g.e += s->loc == IX ? 0 : 25;
            continue;
        }
        g.e += (s->loc == MEM ? 13 : far ? 17 : 5) * (is8(t) ? 1 : 1.5); // what callers pay to load it
    }
    auto i = std::make_shared<Inst>();
    for (Slot* s : ps) i->params.push_back(*s);
    if (f->taken) { // the arguments come in fixed registers, and move to where the function wants them
        vector<std::pair<Loc, Slot*>> todo;
        for (size_t x = 0; x < ps.size(); x++) {
            i->params[x].loc = f->brought[x];
            i->params[x].label = nullptr;
            todo.emplace_back(f->brought[x], ps[x]);
        }
        g.unload(todo);
    }
    if (f->ret && !returns(f->body)) throw CompileError{f->line, *f->n + "() must end by returning " + tname(f->ret)};
    g.block(f->body, ps);
    i->clob = g.clob; // what callers load for it, they know themselves
    // callers often keep pointers in ix and iy, or something in the shadow set: spoiling them has a price
    for (Loc p : {IX, IY, SBC, SDE, SHL})
        if (i->clob & mask_of(p)) g.e += 5;
    if (f->irq) {
        for (Loc p : {BC, DE, HL, IX, IY, SBC, SDE, SHL})
            if (i->clob & mask_of(p)) i->saves.push_back(p);
        Lines post, pre = saving(i->saves, label, false, post);
        double c = 19 + 10;
        for (auto part : {&pre, &post})
            for (auto& l : *part)
                if (l.k == 'i') c += l.in->t;
        pre.insert(pre.end(), g.out.begin(), g.out.end());
        pre.insert(pre.end(), post.begin(), post.end());
        g.out = std::move(pre);
        g.w += c;
        g.e += c;
    } else if (!(!g.out.empty() && g.out.back().k == 'i' && g.out.back().in->text == "ret")) g.emit("ret");
    i->f = f;
    i->label = label;
    i->mode = mode;
    i->w = g.w;
    i->e = g.e;
    i->why = g.why;
    i->slots = *g.slots;
    for (auto& [l, n] : g.memslots) {
        auto x = std::find_if(i->mem.begin(), i->mem.end(), [&](auto& m) { return m.first == l; });
        if (x == i->mem.end()) i->mem.emplace_back(l, n);
        else x->second = n;
    }
    i->bank = f->bank;
    double size = 0;
    for (auto& l : g.out)
        if (l.k == 'i') size += l.in->size;
    i->score = i->e + thrift * (size + g.around);
    i->out = std::move(g.out);
    i->sources = g.sources;
    return i;
}

/** Random numbers (MT19937) that are the same on every computer, so that the search is too */
class Random {
    uint32_t s[624];
    int at = 624;
    uint32_t next() {
        if (at == 624) {
            for (int i = 0; i < 624; i++) {
                uint32_t y = (s[i] & 0x80000000u) | (s[(i + 1) % 624] & 0x7fffffffu);
                s[i] = s[(i + 397) % 624] ^ (y >> 1) ^ (y & 1 ? 0x9908b0dfu : 0);
            }
            at = 0;
        }
        uint32_t y = s[at++];
        y ^= y >> 11;
        y ^= y << 7 & 0x9d2c5680u;
        y ^= y << 15 & 0xefc60000u;
        return y ^ y >> 18;
    }

public:
    explicit Random(uint32_t key) {
        s[0] = 19650218u;
        for (int i = 1; i < 624; i++) s[i] = 1812433253u * (s[i - 1] ^ s[i - 1] >> 30) + i;
        int i = 1;
        for (int k = 624; k; k--) {
            s[i] = (s[i] ^ (s[i - 1] ^ s[i - 1] >> 30) * 1664525u) + key;
            if (++i == 624) s[0] = s[623], i = 1;
        }
        for (int k = 623; k; k--) {
            s[i] = (s[i] ^ (s[i - 1] ^ s[i - 1] >> 30) * 1566083941u) - i;
            if (++i == 624) s[0] = s[623], i = 1;
        }
        s[0] = 0x80000000u;
    }
    size_t below(size_t n) {
        int bits = 0;
        while (n >> bits) bits++;
        size_t r;
        do r = next() >> (32 - bits);
        while (r >= n);
        return r;
    }
};

/** Stands in for the search in tests: reaches far more of the code generator */
InstP Compiler::any_that_works(Decl* f, const string& label, Mode mode, int bank) {
    static Random rnd(uint32_t(opt.random));
    vector<Loc> eight = {B, C, D, E, H, L, MEM, IXL, IXH}, sixteen = {HL, DE, BC, MEM};
    if (iy_free) eight.insert(eight.end(), {IYL, IYH});
    if (mode != Mode::ISR) {
        eight.insert(eight.end(), {SC, SB, SE, SD, SL, SH});
        sixteen.insert(sixteen.end(), {SHL, SDE, SBC});
    }
    InstP best;
    Slots seen;
    Places am;
    Infeasible last{0, ""};
    for (size_t turn = 0; turn < 60; turn++) {
        try {
            best = attempt(f, label, mode, bank, am);
            if (turn) return best;
        } catch (Infeasible& e) {
            last = e;
        }
        for (auto& s : *lastslots)
            if (std::none_of(seen.begin(), seen.end(), [&](auto& x) { return x.first == s.first; })) seen.push_back(s);
        am.clear();
        for (auto& [k, s] : seen) // less ambitious with every failure
            if (!s.fixed && rnd.below(60) >= turn) {
                auto& all = is8(s.ty) ? eight : sixteen;
                am.emplace_back(k, all[rnd.below(all.size())]);
            }
    }
    if (!best) throw CompileError{last.line, last.msg + " register"};
    return best;
}

/** Start with every local in memory, unless the source places it, then climb on measured cost */
InstP Compiler::search(Decl* f, const string& label, Mode mode, int bank) {
    if (opt.random && !checking) return any_that_works(f, label, mode, bank);
    std::map<Places, InstP> tried;
    Slots seen;
    Infeasible last{0, ""};
    auto go = [&](const Places& am) -> InstP { // nullptr if it cannot work; remembers what has been tried
        Places key;
        for (auto& x : am)
            if (x.second != MEM) key.push_back(x);
        std::sort(key.begin(), key.end());
        auto known = tried.find(key);
        if (known != tried.end()) return known->second;
        InstP r;
        try {
            r = attempt(f, label, mode, bank, am);
        } catch (Infeasible& e) {
            last = e;
            for (auto& s : *lastslots) {
                auto i = std::find_if(seen.begin(), seen.end(), [&](auto& x) { return x.first == s.first; });
                if (i == seen.end()) seen.push_back(s);
                else i->second = s.second;
            }
        }
        return tried[key] = r;
    };
    /* Places worth trying for a local of type t. Spare registers that behave the same are offered one at a time. */
    auto cands = [&](const Type* t, const Places& am) {
        Regs used = 0;
        for (auto& x : am) used |= mask_of(x.second);
        vector<Loc> c;
        auto spare = [&](std::initializer_list<Loc> xs, size_t n = 99) {
            size_t i = 0;
            for (Loc x : xs)
                if (i++ < n && !(used & mask_of(x))) {
                    c.push_back(x);
                    break;
                }
            i = 0;
            for (Loc x : xs) // one in use may be free again by then
                if (i++ < n && std::any_of(am.begin(), am.end(), [&](auto& y) { return y.second == x; })) c.push_back(x);
        };
        bool shadows = mode != Mode::ISR; // leaving them alone there lets the interrupt save registers with exx
        if (is8(t)) {
            c = {B, C, D, E, H, L, MEM};
            spare({IXL, IXH, IYL, IYH}, iy_free ? 4 : 2);
            if (shadows) spare({SC, SB, SE, SD, SL, SH});
            return c;
        }
        c = {HL, DE, BC, MEM};
        if (shadows) spare({SHL, SDE, SBC});
        if (is_structptr(t)) {
            c.push_back(IX);
            if (iy_free) c.push_back(IY);
        }
        return c;
    };
    Places am;
    InstP best = go(am);
    if (!best && !seen.empty()) { // some code only works with locals in registers: probe for a start
        Random rnd(1);
        for (int n = 0; n < 3000 && !best; n++) {
            am.clear();
            Slots ks = seen;
            for (auto& [k, s] : ks)
                if (!s.fixed) {
                    auto c = cands(s.ty, {});
                    am.emplace_back(k, c[rnd.below(c.size())]);
                }
            best = go(am);
        }
    }
    if (!best) {
        CompileError x{last.line, last.msg + ". Free a register, split the expression, or drop an \"in\" placement"};
        x.placed = true; // not the fault of whoever calls this function
        throw x;
    }
    if (checking) return best;
    Slots slots;
    for (auto& s : best->slots)
        if (!s.second.fixed) slots.push_back(s);

    /* Keep making the move that lowers the cost, until none does */
    auto climb = [&](Places& am, InstP& best, Regs banned, bool pairs) {
        for (int n = 0; n < 6; n++) {
            double before = best->score;
            auto take = [&](const Places& to) {
                InstP r = go(to);
                if (r && r->score < best->score) best = r, am = to;
            };
            for (auto& [k, s] : slots)
                for (Loc c : cands(s.ty, am)) {
                    if (c == place_of(am, k) || (!is_idx(c) && banned & mask_of(c))) continue;
                    take(with(am, k, c));
                }
            if (pairs && slots.size() <= 9) // moves that need two locals to move together
                for (size_t x = 0; x < slots.size(); x++)
                    for (size_t y = x + 1; y < slots.size(); y++) {
                        auto& [k, s] = slots[x];
                        auto& [k2, s2] = slots[y];
                        vector<std::pair<Loc, Loc>> both;
                        if (slots.size() <= 7) {
                            for (Loc a : cands(s.ty, am))
                                for (Loc b : cands(s2.ty, with(am, k, a))) both.emplace_back(a, b); // the next spare one, if a took the first
                        } else if (is8(s.ty) == is8(s2.ty)) both = {{place_of(am, k2), place_of(am, k)}};
                        for (auto [a, b] : both) {
                            if ((a == place_of(am, k) && b == place_of(am, k2)) || (a == b && b != MEM)) continue;
                            take(with(with(am, k, a), k2, b));
                        }
                    }
            if (best->score >= before) break;
        }
    };
    // Climbing stops at the first peak it finds, so start from several places: anywhere, without the
    // spare registers, and with bc kept free, which block copies need.
    InstP top;
    for (Regs banned : {Regs(0), ALL_HALVES | ALL_SHADOWS, bit(B) | bit(C)}) {
        Places a = am;
        InstP b = best;
        climb(a, b, banned, false);
        climb(a, b, 0, true);
        if (!top || b->score < top->score) top = b;
    }
    return top;
}

// ---- the whole program
void Compiler::compile() {
    check();
    start();
    stop_if_errors();
}

/** Compile everything the interrupt and main reach */
void Compiler::start() {
    vector<Decl*> irqs;
    for (Decl* g : globals.all())
        if (g->k == Decl::FN && g->irq) irqs.push_back(g);
    Decl* m = globals.get(S_main);
    if (!irqs.empty() && quiet) {
        cur = irqs[0]->file;
        throw CompileError{irqs[0]->line, "the memory block says that interrupts are off"};
    }
    if (!m || m->k != Decl::FN) throw CompileError{1, "there is no fn main()"};
    if (irqs.size() > 1) {
        cur = irqs[1]->file;
        throw CompileError{irqs[1]->line, "only one interrupt fn is allowed"};
    }
    vector<Decl*> roots = irqs;
    roots.push_back(m);
    for (Decl* f : roots) {
        cur = f->file;
        if (!f->ps.empty() || f->ret || f->bank != Decl::NONE) throw CompileError{f->line, *f->n + " must live outside banks and take and return nothing"};
    }
    iy_free = !irqs.empty() || quiet; // otherwise the ROM interrupt handler runs and needs iy
    timed = false;
    for (Decl* g : globals.all())
        if (g->k == Decl::FN) walk(g->body, [&](Node* x) { timed |= x->k == K::Exact || (x->k == K::Wait && x->a); });
    irq = nullptr;
    if (!irqs.empty()) {
        for (Decl* f : reach(irqs[0])) {
            Names loc = var_names(f->body);
            loc.add(loop_names(f->body));
            for (auto& p : f->ps) loc.add(p.n);
            Names w = assigned(f->body);
            w.remove(loc);
            for (Sym n : w.v) {
                Decl* g = globals.get(n);
                if (g && g->k == Decl::GLOBAL) isr_writes.try_emplace(n, f->line);
            }
            walk(f->body, [&](Node* x) { isr_flips |= x->k == K::Flip; });
        }
        irq = instance(irqs[0], Mode::ISR, UNKNOWN, irqs[0]->line);
    }
    main = instance(m, usual(), paged ? 0 : NOBANK, m->line);
    Decl* t = globals.get(sym("build_shift_tables"));
    tables = t ? instance(t, usual(), NOBANK, 1) : nullptr;
    for (Decl* f : vector<Decl*>(taken)) pointed_at(f, f->line); // the ones that no call has asked for yet
    if (!checking && errors.empty()) layout();
}
