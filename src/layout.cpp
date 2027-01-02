// Tidying the code, and arranging code, tables and variables in memory.
#include "codegen.h"
#include <algorithm>
#include <set>

using Strings = std::set<string>;
static bool has(const Strings& s, const string& x) { return s.count(x) > 0; }
static bool one_of(const string& s, std::initializer_list<const char*> with) { // does it begin with one of these?
    return std::any_of(with.begin(), with.end(), [&](const char* w) { return starts(s, w); });
}
static bool all_word(string_view s) { return !s.empty() && std::all_of(s.begin(), s.end(), is_word); }

/** Entry and exit of an interrupt handler. quick swaps register sets instead of pushing. */
Lines saving(const vector<Loc>& pairs, const string& label, bool quick, Lines& post) {
    Lines pre;
    post = {Lab(label + "_x")};
    auto add = [](Lines& l, const string& s) { l.push_back(I(s)); };
    if (quick) {
        vector<Loc> rest;
        bool main = false;
        for (Loc p : pairs)
            if (is_main16(p)) main = true;
            else rest.push_back(p);
        add(pre, "ex af,af'");
        if (main) add(pre, "exx");
        for (Loc p : rest) add(pre, cat("push ", p));
        for (size_t i = rest.size(); i--;) add(post, cat("pop ", rest[i]));
        if (main) add(post, "exx");
        add(post, "ex af,af'");
    } else {
        add(pre, "push af");
        for (Loc p : pairs) add(pre, cat("push ", p));
        for (size_t i = pairs.size(); i--;) add(post, cat("pop ", pairs[i]));
        add(post, "pop af");
    }
    add(post, "ei");
    add(post, "ret");
    return pre;
}

// ---- small improvements
/** jr or jp: the condition (or nothing) and the label */
static bool jump(const string& t, string& cond, string& to) {
    if (!starts(t, "jr ") && !starts(t, "jp ")) return false;
    string s = t.substr(3);
    size_t c = s.find(',');
    cond = c == s.npos ? "" : s.substr(0, c);
    to = c == s.npos ? s : s.substr(c + 1);
    return all_word(to) && (c == s.npos || all_word(cond));
}
static bool simple_cond(const string& c) { return c.empty() || c == "z" || c == "nz" || c == "c" || c == "nc"; }
static bool constant(string_view s, int64_t& v) {
    if (s.empty()) return false;
    bool h = s[0] == '$';
    if (h) s.remove_prefix(1);
    if (s.empty()) return false;
    for (char c : s)
        if (!((c >= '0' && c <= '9') || (h && c >= 'A' && c <= 'F'))) return false;
    v = strtoll(string(s).c_str(), nullptr, h ? 16 : 10);
    return true;
}
static bool plain_memory(const string& x) { return x[0] == '(' && !one_of(x, {"(hl", "(de", "(bc", "(ix)", "(iy)"}); }
static bool sets_zero(const string& t) { return one_of(t, {"or a", "and ", "sub ", "dec a"}); }

/** Could the carry that the instruction at j leaves be used? */
static bool carry_matters(const Lines& out, size_t j) {
    for (j++; j < out.size(); j++) {
        if (out[j].k == 'c' || out[j].k == 'l') continue;
        if (out[j].k != 'i') return true;
        const string& t = out[j].in->text;
        if (one_of(t, {"adc", "sbc", "rla", "rra", "rl ", "rr ", "daa", "ccf", "push af", "ex af", "ret nc", "ret c"})) return true;
        bool found = false;
        each_word(t, [&](string_view w, size_t i) { found |= (w == "c" || w == "nc") && i + w.size() < t.size() && t[i + w.size()] == ','; });
        if (found) return true;
        if (one_of(t, {"add", "sub", "and", "or", "xor", "cp", "call"}) || t == "ret") return false;
        if (one_of(t, {"jr ", "jp "}) && t.find(',') == t.npos) return false;
    }
    return false;
}

/** ld r,constant for a register of a main pair */
static bool load_constant(const string& t, char& r, int64_t& v) {
    if (!starts(t, "ld ") || t.size() < 6 || t[4] != ',' || !strchr("bcdehl", t[3])) return false;
    r = t[3];
    return constant(string_view(t).substr(5), v);
}

/** Drop useless loads and jumps, turn call + ret into jp */
Lines peephole(Lines out) {
    static const std::map<string, string> other = {{"z", "nz"}, {"nz", "z"}, {"c", "nc"}, {"nc", "c"}};
    for (int round = 0; round < 6; round++) {
        std::unordered_map<string, int> uses; // how often each label is mentioned
        Strings patched;                      // labels that something is written next to: the code there changes while it runs
        for (auto& l : out) {
            if (l.k != 'i' && l.k != 'd') continue;
            const string& t = l.text();
            each_word(t, [&](string_view w, size_t i) {
                uses[string(w)]++;
                i += w.size();
                if (l.k == 'i' && i + 1 < t.size() && (t[i] == '+' || t[i] == '-') && isdigit((unsigned char)t[i + 1])) patched.insert(string(w));
            });
        }
        out.erase(std::remove_if(out.begin(), out.end(), [&](Line& l) { return l.k == 'l' && !uses.count(*l.t); }), out.end());
        std::unordered_map<string, string> target; // the instruction that follows each label
        vector<string> here;
        for (auto& l : out) {
            if (l.k == 'l') here.push_back(*l.t);
            else if (l.k == 'i' || l.k == 'd') {
                for (auto& h : here) target[h] = l.k == 'i' ? l.in->text : "";
                here.clear();
            }
        }
        std::unordered_map<string, vector<Strings>> ways; // what A is equal to at the jumps to a label
        Lines r;
        bool changed = false, dead = false;
        Strings eq; // what A is known to equal
        std::set<size_t> skip;
        int exact = 0; // in an exact block branches must meet where there is a place to wait
        auto next = [&](size_t j) {
            while (j < out.size() && out[j].k == 'c' && (*out[j].t)[0] != MARK) j++;
            return j;
        };
        static const string none;
        auto text = [&](size_t j, char k) -> const string& { return j < out.size() && out[j].k == k ? out[j].text() : none; };
        auto drop_memory = [&] {
            for (auto i = eq.begin(); i != eq.end();) i = (*i)[0] == '(' ? eq.erase(i) : std::next(i);
        };
        for (size_t j = 0; j < out.size(); j++) {
            if (skip.count(j)) continue;
            const Line& l = out[j];
            if (l.k == 'c' || l.k == 'd') {
                if (l.k == 'c' && (*l.t)[0] == MARK) {
                    eq.clear(); // waiting may be added here, which changes A
                    exact += starts(*l.t, string(1, MARK) + "begin") - starts(*l.t, string(1, MARK) + "end");
                }
                r.push_back(l);
                continue;
            }
            if (l.k == 'l') {
                // what every way to this label agrees on is still known, if all of them have been seen
                bool any = !dead;
                auto& w = ways[*l.t];
                for (auto& known : w) {
                    if (!any) eq = known, any = true;
                    else
                        for (auto i = eq.begin(); i != eq.end();) i = known.count(*i) ? std::next(i) : eq.erase(i);
                }
                if (!any || int(w.size()) < uses[*l.t]) eq.clear();
                dead = false;
                r.push_back(l);
                continue;
            }
            if (dead) {
                changed = true;
                continue;
            }
            string t = l.in->text;
            size_t n1 = next(j + 1), n2 = n1 < out.size() ? next(n1 + 1) : n1, n3 = n2 < out.size() ? next(n2 + 1) : n2;
            const string &a = text(n1, 'i'), &b = text(n2, 'i'), &c = text(n3, 'i'), &la = text(n1, 'l'), &lb = text(n2, 'l');
            if ((t == "exx" || t == "ex de,hl") && a == t) {
                skip.insert(n1);
                changed = true;
                continue;
            }
            string cond, to, c2, to2;
            if (!exact && jump(t, cond, to) && simple_cond(cond)) {
                auto i = target.find(to);
                const string& then = i == target.end() ? none : i->second;
                if (then == "ret") {
                    t = cond.empty() ? "ret" : "ret " + cond;
                    changed = true;
                } else if (jump(then, c2, to2) && c2.empty() && to2 != to && la != to) {
                    t = replace(t, to, to2);
                    changed = true;
                } else if (!cond.empty() && lb == to && a == "ret") {
                    t = "ret " + other.at(cond);
                    skip.insert(n1);
                    changed = true;
                } else if (!cond.empty() && lb == to && jump(a, c2, to2) && c2.empty()) {
                    t = "jr " + other.at(cond) + "," + to2;
                    skip.insert(n1);
                    changed = true;
                }
            }
            // jump to the next line
            if (starts(t, "jr ") && !la.empty() && la == t.substr(t.find(',') == t.npos ? 3 : t.rfind(',') + 1)) {
                changed = true;
                continue;
            }
            // inc and dec have set Z already
            if (t.size() == 5 && one_of(t, {"inc ", "dec "}) && strchr("bcdehl", t[4]) && a == string("ld a,") + t[4] && b == "or a" && one_of(c, {"jr z,", "jr nz,"})) {
                r.push_back(I(t));
                skip.insert({n1, n2});
                changed = true;
                eq.erase(t.substr(4));
                continue;
            }
            int64_t v1, v2;
            if (starts(t, "and ") && constant(string_view(t).substr(4), v1) && starts(a, "and ") && constant(string_view(a).substr(4), v2)) {
                t = "and " + fmt(v1 & v2);
                skip.insert(n1);
                changed = true;
            }
            if (starts(t, "call ") && a == "ret") {
                t = "jp " + t.substr(5);
                changed = true;
            }
            // two constants for one register pair
            char r1, r2;
            if (load_constant(t, r1, v1) && load_constant(a, r2, v2) && !(!r.empty() && r.back().k == 'l' && patched.count(*r.back().t))) {
                bool swap = strchr("cel", r1);
                char h = swap ? r2 : r1, lo = swap ? r1 : r2;
                string pair = {h, lo};
                if (pair == "bc" || pair == "de" || pair == "hl") {
                    t = "ld " + pair + "," + fmt(((swap ? v2 : v1) & 255) << 8 | ((swap ? v1 : v2) & 255));
                    skip.insert(n1);
                    changed = true;
                }
            }
            if (t == "xor a" && has(eq, "0") && !carry_matters(out, j)) {
                changed = true;
                continue;
            }
            // track what A is known to equal
            const string before = !r.empty() && r.back().k == 'i' ? r.back().in->text : "";
            if (starts(t, "ld a,")) {
                string x = t.substr(5);
                if (has(eq, x)) {
                    changed = true;
                    continue;
                }
                eq.clear();
                bool number = x[0] == '$' ? x.size() > 1 : true;
                for (char ch : x.substr(x[0] == '$')) number &= (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'F');
                if ((x.size() == 1 && strchr("bcdehl", x[0])) || (plain_memory(x) && x.find(')') == x.size() - 1) || number) eq.insert(x);
            } else if (starts(t, "ld ") && ends(t, ",a")) {
                string x = t.substr(3, t.size() - 5);
                bool reg = x.size() == 1 && strchr("bcdehl", x[0]);
                if (reg && has(eq, x)) { // it is there already
                    changed = true;
                    continue;
                }
                if (x[0] == '(') drop_memory();
                if (reg || plain_memory(x)) eq.insert(x);
            } else if (one_of(t, {"call", "ex"})) eq.clear();
            else {
                Regs w = writes(t);
                if (w & bit(A) && t != "or a" && t != "and a") {
                    eq.clear();
                    if (t == "xor a") eq.insert("0");
                }
                bool was = sets_zero(before);
                if (one_of(t, {"jr nz,", "ret nz"}) && was) eq.insert("0");
                if (jump(t, cond, to)) {
                    Strings known = eq;
                    bool zero = known.erase("0");
                    if ((cond == "z" && was) || (cond != "nz" && zero) || (cond == "nz" && !was && zero)) known.insert("0");
                    ways[to].push_back(known);
                }
                for (auto i = eq.begin(); i != eq.end();) {
                    const string& q = *i;
                    Loc reg = loc_named(q);
                    bool gone = (reg != NOLOC && w & mask_of(reg)) || (starts(q, "(ix") && w & bit(IXL)) || (starts(q, "(iy") && w & bit(IYL));
                    i = gone ? eq.erase(i) : std::next(i);
                }
                size_t sp = t.find(' ');
                string mn = t.substr(0, sp), rest = sp == t.npos ? "" : t.substr(sp + 1);
                bool store = (mn == "ld" || mn == "inc" || mn == "dec" || mn == "set" || mn == "res") &&
                             (starts(rest, "(") || (rest.size() > 2 && isdigit((unsigned char)rest[0]) && rest[1] == ',' && rest[2] == '('));
                if (store || one_of(t, {"ldi", "ldd", "push"}) || t == "halt") drop_memory();
            }
            if (t == "ret" || (one_of(t, {"jp ", "jr "}) && t.find(',') == t.npos)) dead = true;
            r.push_back(I(t));
        }
        out = std::move(r);
        if (!changed) break;
    }
    Lines res;
    Sym last = nullptr;
    for (Line l : out) {
        if (l.k == 'c' && (*l.t)[0] != MARK) {
            if (l.t == last) {
                if (l.src) { // the listing shows the line once, the debugger needs all of them
                    l.t = S_empty;
                    res.push_back(l);
                }
                continue;
            }
            last = l.t;
        }
        res.push_back(l);
    }
    return res;
}

// ---- the memory map
/** Everything with a fixed address, sorted. This settles where the stack and the interrupt table are. */
vector<Compiler::Place> Compiler::places(int64_t end) {
    vector<Place> out;
    for (Decl* g : globals.all())
        if (g->k == Decl::GLOBAL && g->addr >= 0) out.push_back({g->addr, g->addr + sizeof_(g->ty), *g->n, g->file, g->line});
    auto add = [&](int64_t a, int64_t b, const char* what, const char* blame) {
        auto f = fixed_places.find(blame);
        bool known = f != fixed_places.end();
        out.push_back({a, b, what, known ? memory->file : nullptr, known ? f->second.line : 0});
    };
    auto t = fixed_places.find("interrupts"), s = fixed_places.find("stack");
    table = t != fixed_places.end() ? int(t->second.a) : paged ? 0xBD00 : 0xFD00;
    int64_t a = irq ? table : paged ? 0xC000 : 0xFF00, b = -1;
    if (s != fixed_places.end()) a = s->second.a, b = s->second.b;
    stack = int(b < 0 ? a : b + 1);
    add(b < 0 ? a - 128 : a, stack, "the stack", "stack");
    if (irq) {
        int jump = (table >> 8) * 257 + 257;
        add(table, table + 257, "the interrupt table", "interrupts");
        add(jump, jump + 3, "the interrupt jump", "interrupts");
    }
    if (end >= 0) add(org, end, "the program", "program");
    std::stable_sort(out.begin(), out.end(), [](const Place& x, const Place& y) { return std::pair(x.a, x.b) < std::pair(y.a, y.b); });
    return out;
}

/** Nothing may overlap anything else */
void Compiler::check_places(int64_t end) {
    auto ps = places(end);
    if (auto p = fixed_places.find("program"); p != fixed_places.end() && p->second.b >= 0 && end > p->second.b + 1) {
        cur = memory->file;
        throw CompileError{p->second.line, cat("the program ends at $", hex(end - 1), ", ", end - p->second.b - 1, " bytes past its range")};
    }
    for (size_t x = 0; x < ps.size(); x++)
        for (size_t y = x + 1; y < ps.size(); y++) {
            Place &p = ps[x], &q = ps[y];
            if (q.a >= p.b) continue;
            Place& who = p.file ? p : q;
            cur = who.file ? who.file : main->f->file;
            bool program = p.what == "the program" || q.what == "the program";
            throw CompileError{who.file ? who.line : main->f->line,
                               cat(p.what, " ($", hex(p.a), "-$", hex(p.b - 1), ") and ", q.what, " ($", hex(q.a), "-$", hex(q.b - 1), ") overlap",
                                   paged && program ? "; move tables or functions into banks" : "")};
        }
}

/** The map as text, with the gaps */
string Compiler::memory_map() {
    string o = "memory map:";
    auto line = [&](int64_t a, int64_t b, const string& what) {
        char t[64];
        snprintf(t, sizeof t, "\n  $%04llX-$%04llX %6lld  ", (long long)a, (long long)b - 1, (long long)(b - a));
        o += t + what;
    };
    auto ps = places(org + int64_t(bytes_of(FIXED)->size()));
    ps.insert(ps.begin(), {0x4000, 0x5B00, "the screen", nullptr, 0});
    std::stable_sort(ps.begin(), ps.end(), [](const Place& x, const Place& y) { return std::pair(x.a, x.b) < std::pair(y.a, y.b); });
    int64_t at = 0x4000, top = paged ? 0xC000 : 0x10000;
    for (auto& p : ps) {
        if (p.a > at) line(at, p.a, "(free)");
        line(p.a, p.b, p.what);
        at = std::max(at, p.b);
    }
    if (at < top) line(at, top, "(free)");
    for (auto& [b, d] : result.bytes)
        if (b != FIXED) {
            char t[64];
            snprintf(t, sizeof t, "\n  bank %-2d     %6zu  of 16384", b, d.size());
            o += t;
        }
    return o;
}

// ---- arranging the program
/** If nothing outside the interrupt uses the shadow registers, the handler can save with them */
void Compiler::quick_save() {
    if (!irq) return;
    for (auto& i : order) {
        if (i->mode != Mode::ISR && i->clob & ALL_SHADOWS) return;
        for (auto& l : i->out)
            if (l.k == 'i' && (l.in == I_exx || l.in->text == "ex af,af'")) return;
    }
    Lines post, post2, pre = saving(irq->saves, irq->label, false, post), pre2 = saving(irq->saves, irq->label, true, post2);
    auto cost = [](const Lines& ls) {
        double t = 0;
        for (auto& l : ls)
            if (l.k == 'i') t += l.in->t;
        return t;
    };
    Lines out = pre2;
    out.insert(out.end(), irq->out.begin() + pre.size(), irq->out.end() - post.size());
    out.insert(out.end(), post2.begin(), post2.end());
    irq->out = out;
    irq->w += cost(pre2) + cost(post2) - cost(pre) - cost(post);
}

/** Lines for a global */
Lines Compiler::data(Decl* g) {
    cur = g->file;
    if (g->addr >= 0) return {{'q', sym(cat(g->label, " ", g->addr))}};
    bool page = g->layout != Layout::NO || g->page;
    Lines out;
    if (page) out.push_back(Data("align 256"));
    else if (g->whole) out.push_back(Data(cat("whole ", g->whole)));
    out.push_back(Lab(g->label));
    using V = vector<std::pair<int, string>>;
    auto rows = [&](const V& v) {
        for (size_t i = 0; i < v.size();) {
            int wide = v[i].first;
            string t = wide == 1 ? "db " : "dw ";
            for (int n = 0; i < v.size() && v[i].first == wide && n < 16 / wide; i++, n++) t += (n ? "," : "") + v[i].second;
            out.push_back(Data(t));
        }
    };
    V v;
    if (g->has_raw)
        for (uint8_t b : g->raw) v.emplace_back(1, fmt(b));
    else if (!g->init) {
        out.push_back(Data(cat("ds ", sizeof_(g->ty))));
        return out;
    } else v = values(g->ty, g->init, g);
    if (g->layout != Layout::SPLIT) {
        rows(v);
        return out;
    }
    for (const char* f : {"low(", "high("}) {
        V half;
        for (auto& x : v) half.emplace_back(1, f + x.second + ")");
        if (f[0] == 'h') out.push_back(Data("align 256"));
        rows(half);
    }
    return out;
}

/** Startup code: stop with a message if a high bank is the same memory as bank 0.
 *  Interrupts are off. On an ordinary 128K port $1FFD acts as $7FFD, so $1FFD is always written first.
 *  Bit 5 of $7FFD may lock paging on a smaller machine: that test fails then, and the program stops with
 *  bank 0 and the right ROM in place. */
Lines Compiler::memory_check() {
    Lines out;
    using Code = vector<string>;
    auto add = [&](const Code& c) {
        for (auto& s : c) out.push_back(s.back() == ':' ? Lab(s.substr(0, s.size() - 1)) : starts(s, "db ") ? Data(s) : I(s));
    };
    Code begin, bank0;
    vector<Code> tests;
    auto more = [](Code& c, const Code& x) { c.insert(c.end(), x.begin(), x.end()); };
    bool other = machine->pages(0);
    auto set = [&](int bank) -> Code {
        Code c;
        if (machine->z80n) return {"nextreg $56," + fmt(2 * bank)};
        if (machine->whole) return {"ld bc,$" + hex(machine->ports[0].address), "ld a," + fmt(bank), "out (c),a"};
        if (!other) return {"ld a," + fmt(0x10 | machine->port_bits(bank)), "out (c),a"};
        for (size_t i = 0; i < machine->ports.size(); i++)
            more(c, {"ld b," + fmt(machine->ports[i].address >> 8), "ld a," + fmt(machine->port_value(i, bank)), "out (c),a"});
        more(c, {"ld b,$7F", "ld a," + fmt(0x10 | machine->port_bits(bank)), "out (c),a"});
        return c;
    };
    // port $EFF7: bit 2 is 0, allow more than 128K. Bit 4 is 1, normal speed
    if (machine->unlocks) begin = {"ld a,$10", "ld bc,$EFF7", "out (c),a"};
    if (!machine->whole) begin.push_back(other ? "ld c,$FD" : "ld bc,$7FFD");
    bank0 = set(0);
    for (size_t i = 0; i < machine->bits.size(); i++) tests.push_back(set(8 << i));
    add({"ld hl,$C000"});
    add(begin);
    for (size_t i = 0; i < tests.size(); i++) {
        add(bank0);
        add({"ld d,(hl)"});
        add(tests[i]);
        add({"ld e,(hl)", "ld (hl),$AA"});
        add(bank0);
        add({"ld (hl),$55"});
        add(tests[i]);
        add({"ld a,(hl)", "ld (hl),e", "cp $AA"});
        add(bank0); // none of this changes the flags
        add({"ld (hl),d", i + 1 == tests.size() ? "jr z,memory_ok" : "jr nz,memory_bad"});
    }
    string text = "db ";
    for (char c : "NEEDS A " + upper(machine->name)) text += std::to_string(int(c)) + ",";
    add({"memory_bad:", "ld a,2", "out ($FE),a", "ld hl,memory_text", "ld de,$4000"});
    add({"memory_letter:", "ld a,(hl)", "or a", "memory_stop:", "jr z,memory_stop", "inc hl"});
    add({"push hl", "push de", "ld l,a", "ld h,0", "add hl,hl", "add hl,hl", "add hl,hl"});
    add({"ld bc,$3C00", "add hl,bc", "ld b,8"});
    add({"memory_line:", "ld a,(hl)", "ld (de),a", "inc hl", "inc d", "djnz memory_line"});
    add({"pop de", "pop hl", "inc e", "jr memory_letter", "memory_text:"});
    add({text + "0", "memory_ok:"});
    return out;
}

static void append(Lines& to, const Lines& more) { to.insert(to.end(), more.begin(), more.end()); }

/** Arrange code, tables and variables in memory and assemble them */
void Compiler::layout() {
    places(); // settles where the stack and the interrupt table are
    int pg = table >> 8, vb = pg + 1; // the table is filled with this byte, so every interrupt jumps to vb * 257
    Lines fixed = {Lab("start")};
    auto add = [&](const string& s) { fixed.push_back(I(s)); };
    add("di");
    add("ld sp,$" + hex(stack));
    if (machine->z80n) add("nextreg $07,0"); // 3.5 MHz, a program begins with 28
    else if (machine->whole) add("ld iy,$5C3A"); // an .spg does not set it, and the interrupt of the ROM needs it
    if (irq)
        for (const string& s : {"ld hl,$" + hex(pg, 2) + "00", "ld de,$" + hex(pg, 2) + "01", string("ld bc,256"), "ld (hl),$" + hex(vb, 2), string("ldir"), string("ld a,$C3"),
                                "ld ($" + hex(vb * 257) + "),a", "ld hl," + irq->label, "ld ($" + hex(vb * 257 + 1) + "),hl", "ld a,$" + hex(pg, 2), string("ld i,a"), string("im 2")})
            add(s);
    if (paged) {
        if (machine->banks() > 8) append(fixed, memory_check());
        add("ld a,(port_7ffd)");
        add("ld bc,$7FFD");
        add("out (c),a");
        if (machine->z80n) add("nextreg $56,0"), add("nextreg $57,1"); // the port may have bits of a bank in another one
    }
    if (tables) add("call " + tables->label);
    if (!quiet) add("ei");
    add("call " + main->label);
    fixed.push_back(Lab("finished"));
    add("jr finished");

    std::map<int, Lines> banks;
    // with a low org the first code sits in slow memory; keep the interrupt out of it
    std::stable_sort(order.begin(), order.end(), [](const InstP& a, const InstP& b) { return (a->mode == Mode::ISR) < (b->mode == Mode::ISR); });
    quick_save();
    for (auto& i : order) i->final = peephole(i->out);
    if (machine->z80n) { // the function for mul() is there in case that its registers are not free, which is rare
        auto called = [&](const InstP& f) {
            for (auto& i : order)
                for (auto& l : i->final)
                    if (i != f && (l.k == 'i' || l.k == 'd') && ends(l.text(), f->label)) return true;
            return false;
        };
        order.erase(std::remove_if(order.begin(), order.end(), [&](const InstP& i) { return *i->f->n == "mul" && i->f->file->path == "prelude.bri" && !called(i); }), order.end());
    }
    vector<InstP> line = in_line();
    keep_times(line);
    if (opt.small) share_endings(line);
    for (auto& i : line) {
        string ps;
        for (auto& s : i->params) ps += (ps.empty() ? "" : ", ") + *s.name + "=" + (s.loc != MEM ? nm(s.loc) : "(" + *s.label + ")");
        string uses = join(reg_names(i->clob), " ");
        Lines& to = i->bank == NOBANK ? fixed : banks[i->bank];
        to.push_back(Note(""));
        to.push_back(Note(cat("---- ", i->f->n, "(", ps, ")  worst ", i->w != INF ? std::to_string(int64_t(i->w)) + "T" : "unbounded", "  uses ", uses.empty() ? "nothing" : uses)));
        to.push_back(Lab(i->label));
        append(to, i->final);
    }
    Strings words;             // everything that the code mentions
    std::set<string> todo, done;
    bool by_pointer = false;
    auto look = [&](const Lines& ls) {
        for (auto& l : ls)
            if (l.k == 'i') {
                by_pointer |= ends(l.in->text, " call_hl");
                each_word(l.in->text, [&](string_view w, size_t) {
                    words.insert(string(w));
                    if (w[0] == '_' && w.size() > 1) todo.insert(string(w));
                });
            }
    };
    look(fixed);
    for (auto& b : banks) look(b.second);
    if (by_pointer) {
        fixed.push_back(Lab("call_hl"));
        add("jp (hl)");
    }
    vector<Decl*> gs;
    std::unordered_map<string, Decl*> by_label;
    for (Decl* g : globals.all())
        if (g->k == Decl::GLOBAL) {
            gs.push_back(g);
            if (!g->label.empty()) by_label.emplace(g->label, g);
        }
    std::unordered_map<Sym, Lines> blocks; // of the globals that are used
    while (!todo.empty()) {
        std::set<string> now;
        std::swap(now, todo);
        for (auto& n : now) {
            if (!done.insert(n).second) continue;
            auto g = by_label.find(n);
            if (g == by_label.end()) continue;
            Lines& b = blocks[g->second->n] = data(g->second);
            for (auto& l : b)
                if (l.k == 'd')
                    each_word(*l.t, [&](string_view w, size_t) {
                        if (w[0] == '_' && w.size() > 1 && !done.count(string(w))) todo.insert(string(w));
                    });
        }
    }
    gs.erase(std::remove_if(gs.begin(), gs.end(), [&](Decl* g) { return !blocks.count(g->n); }), gs.end());
    auto packed = [](Decl* g) { return g->bank == Decl::NONE && g->whole && g->layout == Layout::NO; };
    vector<Decl*> whole;
    for (Decl* g : gs)
        if (packed(g)) whole.push_back(g);
    // The ULA slows down everything below $8000. If the program starts there, what is only read goes first,
    // so that the code and the variables get the fast memory.
    bool slow = org < 0x8000;
    Lines early;
    Lines& first = slow ? early : fixed;
    size_t gap = slow ? 0 : fixed.size(); // tables that must not cross a page go here
    std::stable_sort(gs.begin(), gs.end(), [](Decl* a, Decl* b) { return a->layout < b->layout; });
    std::map<int, Lines> front; // what is at the same address in several banks comes first in them
    for (Decl* g : gs) {
        if (g->banks == 1) continue;
        bool named = true;
        auto all = g->raw;
        for (int b = g->bank; b < g->bank + g->banks; b++) {
            Lines part = blocks[g->n];
            if (g->has_raw) {
                auto from = all.begin() + all.size() / g->banks * (b - g->bank);
                g->raw.assign(from, from + all.size() / g->banks);
                part = data(g);
            }
            for (auto& l : part)
                if (named || l.k != 'l') front[b].push_back(l);
            named = false;
        }
        g->raw = all;
    }
    for (auto& [b, l] : front) banks[b].insert(banks[b].begin(), l.begin(), l.end());
    for (Decl* g : gs)
        if (g->banks == 1 && !packed(g) && (g->layout == Layout::NO || g->bank != Decl::NONE)) append(g->bank != Decl::NONE ? banks[g->bank] : g->ro ? first : fixed, blocks[g->n]);
    for (auto& [s, l] : strings) {
        string t = "db ";
        for (uint32_t c : letters(*s)) t += std::to_string(c) + ",";
        first.push_back(Lab(*l));
        first.push_back(Data(t + "0"));
    }
    if (paged) {
        append(fixed, {Lab("port_7ffd"), Data("db $10"), Lab("back_hi"), Data("db $80")});
        for (size_t i = 0; i < machine->ports.size(); i++)
            if (machine->pages(i)) append(fixed, {Lab(machine->port_copy(i)), Data("db " + fmt(machine->ports[i].base))});
        for (const char* l : {"bank_now", "bank_now_isr"})
            if (words.count(l)) append(fixed, {Lab(l), Data("ds 1")});
    }
    for (auto& i : order)
        for (auto& [l, n] : i->mem)
            if (words.count(*l)) append(fixed, {Lab(*l), Data(cat("ds ", n))}); // callers may store to a parameter that its function never reads
    for (Decl* g : gs)
        if (g->layout != Layout::NO && g->bank == Decl::NONE) append(fixed, blocks[g->n]);
    if (slow) fixed.insert(fixed.begin(), early.begin(), early.end());
    auto sections = [&] {
        vector<Section> s = {{FIXED, org, fixed}};
        for (auto& [b, l] : banks) s.push_back({b, 0xC000, l});
        return s;
    };
    if (!whole.empty()) {
        Lines p = pack(whole, blocks, sections(), gap);
        fixed.insert(fixed.begin() + gap, p.begin(), p.end());
    }
    result = assemble(sections());
    check_places(org + int64_t(bytes_of(FIXED)->size()));
    for (auto& [b, d] : result.bytes)
        if (b != FIXED && d.size() > 16384) throw CompileError{1, cat("bank ", b, " is ", d.size() - 16384, " bytes too big")};
    if (bytes_of(7))
        for (auto& i : order)
            walk(i->f->body, [&](Node* x) {
                if (x->k == K::Flip) throw CompileError{1, "bank 7 holds the shadow screen when flip is used; put code and data in another bank"};
            });
}

const vector<uint8_t>* Compiler::bytes_of(int bank) const {
    for (auto& [b, d] : result.bytes)
        if (b == bank) return &d;
    return nullptr;
}

/** The functions in an order where one that ends by jumping to another stands right before it */
vector<InstP> Compiler::in_line() {
    std::unordered_map<string, InstP> by, after;
    std::unordered_set<string> taken;
    for (auto& i : order) by[i->label] = i;
    for (auto& i : order) {
        size_t n = i->final.size();
        while (n && i->final[n - 1].k == 'c') n--;
        if (!n || i->final[n - 1].k != 'i' || !starts(i->final[n - 1].in->text, "jp ")) continue;
        auto f = by.find(i->final[n - 1].in->text.substr(3));
        if (f == by.end()) continue;
        InstP to = f->second;
        if (to == i || taken.count(to->label) || to->bank != i->bank || to->mode == Mode::ISR) continue;
        InstP j = to; // not in a circle
        while (j && j != i) {
            auto next = after.find(j->label);
            j = next == after.end() ? nullptr : next->second;
        }
        if (j) continue;
        after[i->label] = to;
        taken.insert(to->label);
        i->final.erase(i->final.begin() + (n - 1));
    }
    vector<InstP> out;
    for (InstP i : order) {
        if (taken.count(i->label)) continue;
        while (i) {
            out.push_back(i);
            auto next = after.find(i->label);
            i = next == after.end() ? nullptr : next->second;
        }
    }
    for (auto& i : out) // near enough, a tail jump can be a short one
        for (auto& l : i->final)
            if (l.k == 'i' && starts(l.in->text, "jp _") && all_word(string_view(l.in->text).substr(3))) l = I("jr" + l.in->text.substr(2));
    return out;
}

/** Where two functions end with the same instructions, let one jump into the other */
void Compiler::share_endings(const vector<InstP>& line) {
    struct Spot {
        Inst* i;
        int from, to;
    };
    struct Group {
        int size;
        vector<Spot> spots;
    };
    for (int count = 1;; count++) {
        std::map<vector<string>, Group> groups; // by the instructions at the end, from every point before each way out of a function
        for (auto& i : line) {
            if (i->bank != NOBANK || i->f->budget || i->mode == Mode::ISR || i->timed) continue;
            Strings local;
            for (auto& l : i->final)
                if (l.k == 'l') local.insert(*l.t);
            for (int e = 0; e < int(i->final.size()); e++) {
                if (i->final[e].k != 'i') continue;
                const string& t = i->final[e].in->text;
                bool out = t == "ret" || (one_of(t, {"jr _", "jp _", "jr shared_", "jp shared_"}) && all_word(string_view(t).substr(3)) && !local.count(t.substr(3)));
                if (!out) continue;
                vector<string> back; // last first
                int n = 0;
                for (int j = e; j >= 0; j--) {
                    const Line& l = i->final[j];
                    if (l.k == 'c') continue;
                    if (l.k != 'i') break;
                    const string& t = l.in->text;
                    if (j < e) {
                        bool bad = one_of(t, {"jr", "jp", "djnz"});
                        each_word(t, [&](string_view w, size_t) { bad |= local.count(string(w)) > 0; });
                        if (bad) break;
                    }
                    back.push_back(t);
                    n += l.in->size;
                    if (back.size() > 1 && n >= 5) {
                        Group& g = groups.try_emplace(vector<string>(back.rbegin(), back.rend()), Group{n, {}}).first->second;
                        g.spots.push_back({i.get(), j, e});
                    }
                }
            }
        }
        int best = 0;
        Group* top = nullptr;
        for (auto& [ins, g] : groups) {
            int more = int(g.spots.size()) - 1, gain = (g.size - 2) * more - more;
            if (more > 0 && gain > 0 && gain >= best) best = gain, top = &g;
        }
        if (!top) return;
        string label = cat("shared_", count);
        vector<Spot> rest(top->spots.begin() + 1, top->spots.end());
        // from the back, so that the positions in the same function stay right
        std::stable_sort(rest.begin(), rest.end(), [](const Spot& a, const Spot& b) { return a.from > b.from; });
        Spot keep = top->spots[0];
        int gone = 0;
        for (auto& s : rest) {
            auto& f = s.i->final;
            f.erase(f.begin() + s.from, f.begin() + s.to + 1);
            f.insert(f.begin() + s.from, I("jr " + label));
            if (s.i == keep.i && s.from < keep.from) gone += s.to - s.from;
        }
        keep.i->final.insert(keep.i->final.begin() + (keep.from - gone), Lab(label));
    }
}

/** Put tables in an order that leaves few gaps, though none may cross a page */
Lines Compiler::pack(const vector<Decl*>& tables, std::unordered_map<Sym, Lines>& blocks, vector<Section> secs, size_t gap) {
    Lines lines = {Lab("tables_start")};
    for (Decl* g : tables) append(lines, blocks[g->n]);
    secs[0].lines.insert(secs[0].lines.begin() + gap, lines.begin(), lines.end());
    int64_t end = assemble(secs).syms["tables_start"];
    vector<Decl*> left = tables;
    std::stable_sort(left.begin(), left.end(), [](Decl* a, Decl* b) { return a->whole > b->whole; });
    Lines out;
    while (!left.empty()) {
        int64_t room = 256 - end % 256;
        auto g = std::find_if(left.begin(), left.end(), [&](Decl* g) { return g->whole <= room; });
        if (g == left.end()) {
            end += room;
            g = left.begin();
        }
        append(out, blocks[(*g)->n]);
        end += (*g)->whole;
        left.erase(g);
    }
    return out;
}
