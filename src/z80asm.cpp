#include "z80asm.h"
#include <algorithm>
#include <deque>

namespace {

int index_of(std::initializer_list<const char*> l, string_view s) {
    int i = 0;
    for (auto x : l) {
        if (s == x) return i;
        i++;
    }
    return -1;
}

int r8(string_view s) { return index_of({"b", "c", "d", "e", "h", "l", "(hl)", "a"}, s); }
int r16(string_view s) { return index_of({"bc", "de", "hl", "sp"}, s); }
int r16p(string_view s) { return index_of({"bc", "de", "hl", "af"}, s); }
int alu(string_view s) { return index_of({"add", "adc", "sub", "sbc", "and", "xor", "or", "cp"}, s); }
int rot(string_view s) { return index_of({"rlc", "rrc", "rl", "rr", "sla", "sra", "sll", "srl"}, s); }
int cc(const string& s) {
    int c = index_of({"nz", "z", "nc", "c", "po", "pe", "p", "m"}, lower(s));
    if (c < 0) throw OperandError{};
    return c;
}
int need8(string_view s) {
    int r = r8(s);
    if (r < 0) throw OperandError{};
    return r;
}
int number(const string& s) {
    char* e;
    string t = s;
    int base = 10;
    if (starts(t, "$")) t = t.substr(1), base = 16;
    else if (starts(t, "0x")) base = 16;
    long v = strtol(t.c_str(), &e, base);
    if (t.empty() || *e) throw OperandError{};
    return int(v);
}
bool is_reg(string_view s) {
    return index_of({"a", "b", "c", "d", "e", "h", "l", "i", "r", "af", "bc", "de", "hl", "sp", "ix", "iy", "ixh", "ixl", "iyh", "iyl"}, s) >= 0;
}
bool half(string_view s) { return index_of({"ixh", "ixl", "iyh", "iyl"}, s) >= 0; }

struct Simple {
    const char* name;
    uint8_t a, b;
    int t;
};
const Simple SIMPLE[] = {
    {"nop", 0, 0, 4},        {"rlca", 7, 0, 4},       {"rrca", 15, 0, 4},      {"rla", 0x17, 0, 4},     {"rra", 0x1F, 0, 4},
    {"daa", 0x27, 0, 4},     {"cpl", 0x2F, 0, 4},     {"scf", 0x37, 0, 4},     {"ccf", 0x3F, 0, 4},     {"halt", 0x76, 0, 4},
    {"di", 0xF3, 0, 4},      {"ei", 0xFB, 0, 4},      {"exx", 0xD9, 0, 4},     {"neg", 0xED, 0x44, 8},  {"reti", 0xED, 0x4D, 14},
    {"retn", 0xED, 0x45, 14}, {"rrd", 0xED, 0x67, 18}, {"rld", 0xED, 0x6F, 18}, {"ldi", 0xED, 0xA0, 16}, {"cpi", 0xED, 0xA1, 16},
    {"ini", 0xED, 0xA2, 16}, {"outi", 0xED, 0xA3, 16}, {"ldd", 0xED, 0xA8, 16}, {"cpd", 0xED, 0xA9, 16}, {"ind", 0xED, 0xAA, 16},
    {"outd", 0xED, 0xAB, 16}, {"ldir", 0xED, 0xB0, 21}, {"cpir", 0xED, 0xB1, 21}, {"inir", 0xED, 0xB2, 21}, {"otir", 0xED, 0xB3, 21},
    {"lddr", 0xED, 0xB8, 21}, {"cpdr", 0xED, 0xB9, 21}, {"indr", 0xED, 0xBA, 21}, {"otdr", 0xED, 0xBB, 21},
};
/** What only the processor of the ZX Spectrum Next has. Those without a name here need a number, see enc(). */
const Simple NEXT[] = {
    {"swapnib", 0xED, 0x23, 8}, {"mirror a", 0xED, 0x24, 8}, {"bsla de,b", 0xED, 0x28, 8}, {"bsra de,b", 0xED, 0x29, 8},
    {"bsrl de,b", 0xED, 0x2A, 8}, {"bsrf de,b", 0xED, 0x2B, 8}, {"brlc de,b", 0xED, 0x2C, 8}, {"mul d,e", 0xED, 0x30, 8},
    {"add hl,a", 0xED, 0x31, 8}, {"add de,a", 0xED, 0x32, 8}, {"add bc,a", 0xED, 0x33, 8}, {"outinb", 0xED, 0x90, 16},
    {"pixeldn", 0xED, 0x93, 8}, {"pixelad", 0xED, 0x94, 8}, {"setae", 0xED, 0x95, 8}, {"jp (c)", 0xED, 0x98, 13},
    {"ldix", 0xED, 0xA4, 16}, {"ldws", 0xED, 0xA5, 14}, {"lddx", 0xED, 0xAC, 16}, {"ldirx", 0xED, 0xB4, 21},
    {"ldpirx", 0xED, 0xB7, 21}, {"lddrx", 0xED, 0xBC, 21},
};

/** Is the whole operand one group in brackets? */
bool is_mem(const string& o) {
    if (o.empty() || o[0] != '(' || o.back() != ')') return false;
    int d = 0;
    for (size_t i = 0; i < o.size(); i++) {
        d += (o[i] == '(') - (o[i] == ')');
        if (!d) return i == o.size() - 1;
    }
    return false;
}

/** (ix+5), (IY), ( ix - 1 ): 'x' or 'y' and the offset; 0 if it is something else */
char index_operand(const string& o, string& offset) {
    if (o.size() < 4 || o[0] != '(' || o.back() != ')') return 0;
    size_t i = 1;
    while (i < o.size() && o[i] == ' ') i++;
    string r = lower(o.substr(i, 2));
    if (r != "ix" && r != "iy") return 0;
    i += 2;
    while (i < o.size() && o[i] == ' ') i++;
    if (i == o.size() - 1) offset = "0";
    else if (o[i] == '+' || o[i] == '-') offset = o.substr(i, o.size() - 1 - i);
    else return 0;
    return r[1];
}

using Bytes = vector<Code>;
Code byte(int v) { return {0, uint8_t(v), {}}; }
Code oper(char k, const string& e) { return {k, 0, e}; }

struct Encoded {
    Bytes b;
    int t;
};

Encoded enc(const string& mn, const vector<string>& ops, const AsmError& bad) {
    int n = int(ops.size());
    static const string none;
    const string &a = n ? ops[0] : none, &b = n > 1 ? ops[1] : none;
    auto one = [](int v, int t) { return Encoded{{byte(v)}, t}; };
    if (mn == "ld") {
        if (n != 2) throw bad;
        int ra = r8(a), rb = r8(b);
        if (ra >= 0 && rb >= 0 && !(ra == 6 && rb == 6)) return one(0x40 + 8 * ra + rb, ra == 6 || rb == 6 ? 7 : 4);
        if (a == "a" && (b == "(bc)" || b == "(de)")) return one(b == "(bc)" ? 0x0A : 0x1A, 7);
        if (b == "a" && (a == "(bc)" || a == "(de)")) return one(a == "(bc)" ? 2 : 0x12, 7);
        if (a == "sp" && b == "hl") return one(0xF9, 6);
        const struct { const char *x, *y; int c; } special[] = {{"i", "a", 0x47}, {"r", "a", 0x4F}, {"a", "i", 0x57}, {"a", "r", 0x5F}};
        for (auto& s : special)
            if (a == s.x && b == s.y) return {{byte(0xED), byte(s.c)}, 9};
        if (a == "a" && is_mem(b)) return {{byte(0x3A), oper('w', b)}, 13};
        if (b == "a" && is_mem(a)) return {{byte(0x32), oper('w', a)}, 13};
        int wa = r16(a), wb = r16(b);
        if (wa >= 0 && is_mem(b)) {
            if (a == "hl") return {{byte(0x2A), oper('w', b)}, 16};
            return {{byte(0xED), byte(0x4B + 16 * wa), oper('w', b)}, 20};
        }
        if (wb >= 0 && is_mem(a)) {
            if (b == "hl") return {{byte(0x22), oper('w', a)}, 16};
            return {{byte(0xED), byte(0x43 + 16 * wb), oper('w', a)}, 20};
        }
        if (is_reg(b) || is_mem(b)) throw bad;
        if (ra >= 0) return {{byte(6 + 8 * ra), oper('b', b)}, a == "(hl)" ? 10 : 7};
        if (wa >= 0) return {{byte(1 + 16 * wa), oper('w', b)}, 10};
        throw bad;
    }
    if (mn == "add" && n == 2 && r16(a) >= 0 && a != "sp" && !is_reg(b) && !is_mem(b)) return {{byte(0xED), byte(0x34 + (a == "hl" ? 0 : a == "de" ? 1 : 2)), oper('w', b)}, 16};
    if (mn == "test" && n == 1 && !is_reg(a) && !is_mem(a)) return {{byte(0xED), byte(0x27), oper('b', a)}, 11};
    if (mn == "nextreg" && n == 2 && !is_reg(a) && !is_mem(a)) {
        if (b == "a") return {{byte(0xED), byte(0x92), oper('b', a)}, 17};
        if (!is_reg(b) && !is_mem(b)) return {{byte(0xED), byte(0x91), oper('b', a), oper('b', b)}, 20};
    }
    int op = alu(mn);
    if (op >= 0) {
        if (a == "hl" && (mn == "add" || mn == "adc" || mn == "sbc") && r16(b) >= 0) {
            if (mn == "add") return one(9 + 16 * r16(b), 11);
            return {{byte(0xED), byte((mn == "adc" ? 0x4A : 0x42) + 16 * r16(b))}, 15};
        }
        const string& s = n == 2 && a == "a" ? b : a;
        if (n == 2 && a != "a") throw bad;
        if (n && r8(s) >= 0) return one(0x80 + 8 * op + r8(s), s == "(hl)" ? 7 : 4);
        if (!n || is_reg(s) || is_mem(s)) throw bad;
        return {{byte(0xC6 + 8 * op), oper('b', s)}, 7};
    }
    if ((mn == "inc" || mn == "dec") && n == 1) {
        int k = mn == "dec";
        if (r8(a) >= 0) return one(4 + k + 8 * r8(a), a == "(hl)" ? 11 : 4);
        if (r16(a) >= 0) return one((k ? 0x0B : 3) + 16 * r16(a), 6);
    }
    if (rot(mn) >= 0 && n && r8(a) >= 0) return {{byte(0xCB), byte(8 * rot(mn) + r8(a))}, a == "(hl)" ? 15 : 8};
    if ((mn == "bit" || mn == "res" || mn == "set") && n > 1 && r8(b) >= 0) {
        int k = mn == "bit" ? 0x40 : mn == "res" ? 0x80 : 0xC0;
        return {{byte(0xCB), byte(k + 8 * number(a) + r8(b))}, b != "(hl)" ? 8 : mn == "bit" ? 12 : 15};
    }
    if (mn == "jp") {
        if (a == "(hl)" || a == "hl") return one(0xE9, 4);
        if (n == 1) return {{byte(0xC3), oper('w', a)}, 10};
        return {{byte(0xC2 + 8 * cc(a)), oper('w', b)}, 10};
    }
    if (mn == "jr") {
        if (n == 1) return {{byte(0x18), oper('r', a)}, 12};
        return {{byte(0x20 + 8 * cc(a)), oper('r', b)}, 12};
    }
    if (mn == "djnz" && n) return {{byte(0x10), oper('r', a)}, 13};
    if (mn == "call") {
        if (n == 1) return {{byte(0xCD), oper('w', a)}, 17};
        return {{byte(0xC4 + 8 * cc(a)), oper('w', b)}, 17};
    }
    if (mn == "ret") return n == 0 ? one(0xC9, 10) : one(0xC0 + 8 * cc(a), 11);
    if (mn == "rst") return one(0xC7 + number(a), 11);
    if (mn == "push" && r16p(a) >= 0) return one(0xC5 + 16 * r16p(a), 11);
    if (mn == "push" && n == 1 && !is_reg(a) && !is_mem(a)) return {{byte(0xED), byte(0x8A), oper('W', a)}, 23}; // the high byte first
    if (mn == "pop" && r16p(a) >= 0) return one(0xC1 + 16 * r16p(a), 10);
    if (mn == "ex") {
        if (n == 2 && a == "de" && b == "hl") return one(0xEB, 4);
        if (a == "af") return one(8, 4);
        if (n == 2 && a == "(sp)" && b == "hl") return one(0xE3, 19);
    }
    if (mn == "im") {
        int m = index_of({"0", "1", "2"}, a);
        if (m < 0) throw OperandError{};
        return {{byte(0xED), byte(m == 0 ? 0x46 : m == 1 ? 0x56 : 0x5E)}, 8};
    }
    if (mn == "in" && n > 1) {
        if (b == "(c)") return {{byte(0xED), byte(0x40 + 8 * need8(a))}, 12};
        return {{byte(0xDB), oper('b', b)}, 11};
    }
    if (mn == "out" && n) {
        if (a == "(c)") return {{byte(0xED), byte(0x41 + 8 * need8(b))}, 12};
        return {{byte(0xD3), oper('b', a)}, 11};
    }
    throw bad;
}

void cut(const string& text, string& mn, string& rest) {
    string s = strip(text);
    size_t i = 0;
    while (i < s.size() && s[i] != ' ' && s[i] != '\t') i++;
    mn = lower(s.substr(0, i));
    rest = strip(s.substr(i));
}

Encoded encode(const string& text) {
    string mn, rest;
    cut(text, mn, rest);
    vector<string> ops = split_ops(rest);
    AsmError bad{"cannot encode: " + text};
    for (auto& o : ops) {
        string l = replace(lower(o), " ", "");
        if (is_reg(l) || index_of({"(hl)", "(bc)", "(de)", "(sp)", "(c)", "af'", "(ix)", "(iy)"}, l) >= 0) o = l;
    }
    if (ops.empty())
        for (auto& s : SIMPLE)
            if (mn == s.name) return s.b ? Encoded{{byte(s.a), byte(s.b)}, s.t} : Encoded{{byte(s.a)}, s.t};
    string whole = mn;
    for (size_t i = 0; i < ops.size(); i++) whole += (i ? "," : " ") + lower(ops[i]);
    for (auto& s : NEXT)
        if (whole == s.name) return {{byte(s.a), byte(s.b)}, s.t};
    string off;
    bool halves = false, clash = false;
    char which = 0;
    for (auto& o : ops) {
        if (half(o)) {
            halves = true;
            if (which && which != o[1]) clash = true;
            which = o[1];
        } else if (o == "h" || o == "l" || o == "(hl)" || index_operand(o, off)) clash = true;
    }
    // the prefix would turn h and l into halves of the index register too
    if (halves && (clash || rot(mn) >= 0 || index_of({"bit", "set", "res", "in", "out"}, mn) >= 0)) throw bad;
    // index registers: rewrite ix as hl, with a prefix
    int pre = 0;
    bool disp = false;
    string offset;
    for (auto& o : ops) {
        char x = index_operand(o, off);
        if (x && mn != "jp") {
            pre = x == 'x' ? 0xDD : 0xFD;
            offset = off;
            disp = true;
            o = "(hl)";
        } else if (o == "ix" || o == "iy" || o == "(ix)" || o == "(iy)") {
            pre = o.find("ix") != o.npos ? 0xDD : 0xFD;
            o = o[0] == '(' ? "(hl)" : "hl";
        } else if (half(o)) {
            pre = o[1] == 'x' ? 0xDD : 0xFD;
            o = string(1, o[2]);
        }
    }
    Encoded e = enc(mn, ops, bad);
    if (!pre) return e;
    if (e.b[0].k == 0 && e.b[0].v == 0xED) throw bad; // those have no form for ix and iy
    if (disp) {
        if (e.b[0].k == 0 && e.b[0].v == 0xCB) return {{byte(pre), byte(0xCB), oper('d', offset), e.b[1]}, mn == "bit" ? 20 : 23};
        Bytes b = {byte(pre), e.b[0], oper('d', offset)};
        b.insert(b.end(), e.b.begin() + 1, e.b.end());
        return {b, mn == "inc" || mn == "dec" ? 23 : 19};
    }
    e.b.insert(e.b.begin(), byte(pre));
    return {e.b, e.t + 4};
}

} // namespace

Regs writes(const string& text) {
    string mn, rest;
    cut(text, mn, rest);
    vector<string> ops = split_ops(lower(rest));
    static const string none;
    const string &a = ops.empty() ? none : ops[0], &b = ops.size() > 1 ? ops[1] : none;
    auto reg = [](const string& x) -> Regs {
        if (x == "af") return bit(A);
        Loc l = loc_named(x);
        return l == NOLOC || l == MEM || is_shadow(l) ? 0 : mask_of(l);
    };
    if (index_of({"ld", "inc", "dec", "pop", "in"}, mn) >= 0) return reg(a);
    if (index_of({"add", "adc", "sbc"}, mn) >= 0 && (a == "hl" || a == "de" || a == "bc" || a == "ix" || a == "iy")) return reg(a);
    if (index_of({"mul", "bsla", "bsra", "bsrl", "bsrf", "brlc"}, mn) >= 0) return mask_of(DE);
    if (mn == "pixeldn" || mn == "pixelad" || mn == "outinb") return mask_of(HL);
    if (mn == "ldws" || mn == "ldpirx") return ALL_MAIN;
    if (index_of({"swapnib", "mirror", "setae"}, mn) >= 0) return bit(A);
    if (alu(mn) >= 0 && mn != "cp") return bit(A);
    if (rot(mn) >= 0) return reg(a);
    if (mn == "res" || mn == "set") return reg(b);
    if (mn == "ex") return a == "de" ? mask_of(DE) | mask_of(HL) : a == "af" ? bit(A) : reg(b);
    if (mn == "exx" || mn == "call" || mn == "rst") return ALL_MAIN | bit(A) | ALL_HALVES | ALL_SHADOWS;
    if (mn == "djnz") return bit(B);
    string s = mn.substr(0, 3);
    if (s == "ldi" || s == "ldd") return ALL_MAIN;
    if (index_of({"cpi", "cpd", "ini", "ind", "out", "oti", "otd"}, s) >= 0 && mn != "out") return mask_of(BC) | mask_of(HL);
    if (index_of({"rlca", "rrca", "rla", "rra", "cpl", "neg", "daa", "rrd", "rld"}, mn) >= 0) return bit(A);
    return 0;
}

namespace {

bool main_reg(string_view w) { return index_of({"b", "c", "d", "e", "h", "l", "bc", "de", "hl"}, w) >= 0; }

bool find_neutral(const string& text) {
    size_t sp = text.find(' ');
    string mn = text.substr(0, sp), ops = sp == text.npos ? "" : text.substr(sp + 1);
    if (index_of({"ld", "add", "adc", "sub", "sbc", "and", "or", "xor", "cp", "inc", "dec", "out", "in", "srl", "sra"}, mn) >= 0) {
        string o; // without the hexadecimal numbers
        for (size_t i = 0; i < ops.size(); i++) {
            size_t j = i + 1;
            if (ops[i] == '$')
                while (j < ops.size() && ((ops[j] >= '0' && ops[j] <= '9') || (ops[j] >= 'A' && ops[j] <= 'F'))) j++;
            if (j > i + 1) i = j - 1;
            else o += ops[i];
        }
        bool found = false;
        each_word(o, [&](string_view w, size_t) { found |= main_reg(w); });
        return !found;
    }
    if (mn == "push" || mn == "pop") return ops == "ix" || ops == "iy" || ops == "af";
    return index_of({"rlca", "rrca", "rla", "rra", "cpl", "neg", "scf", "ccf"}, mn) >= 0;
}

} // namespace

vector<string> split_ops(string_view s) {
    vector<string> out;
    string cur;
    int d = 0;
    char q = 0;
    for (char ch : s) {
        if (q) {
            cur += ch;
            if (ch == q) q = 0;
            continue;
        }
        if ((ch == '"' || ch == '\'') && !ends(strip(cur), "af")) q = ch;
        if (ch == '(') d++;
        if (ch == ')') d--;
        if (ch == ',' && !d) {
            out.push_back(strip(cur));
            cur.clear();
        } else cur += ch;
    }
    if (!strip(cur).empty()) out.push_back(strip(cur));
    return out;
}

const Ins* ins(const string& text) {
    static std::unordered_map<string, Ins*> all;
    auto [i, fresh] = all.try_emplace(text, nullptr);
    if (!fresh) return i->second;
    Ins* x = i->second = new Ins;
    x->text = text;
    x->plain = x;
    x->call = starts(text, "call");
    x->shadow = text.find('\'') != text.npos && !starts(text, "ex af");
    if (x->shadow) {
        each_word(text, [&](string_view w, size_t at) {
            if (main_reg(w) && !(at + w.size() < text.size() && text[at + w.size()] == '\'')) x->mixed = true;
        });
        const Ins* p = ins(replace(text, "'", ""));
        *x = Ins{text, p, p->state, p->error, p->code, p->t, p->size, 0, true, x->mixed, p->neutral, x->call};
        for (Loc r : {B, C, D, E, H, L})
            if (p->writes & bit(r)) x->writes |= bit(Loc(r - B + SB));
        x->writes |= p->writes & ~ALL_MAIN;
        return x;
    }
    try {
        Encoded e = encode(text);
        x->code = std::move(e.b);
        x->t = e.t;
        for (auto& c : x->code) x->size += c.k == 'w' || c.k == 'W' ? 2 : 1;
        static const string_view EXTRA = "\x23\x24\x27\x28\x29\x2A\x2B\x2C\x30\x31\x32\x33\x34\x35\x36\x8A\x90\x91\x92\x93\x94\x95\x98\xA4\xA5\xAC\xB4\xB7\xBC";
        x->next = x->code.size() > 1 && !x->code[0].k && x->code[0].v == 0xED && EXTRA.find(char(x->code[1].v)) != EXTRA.npos;
    } catch (AsmError& e) {
        x->state = Ins::BAD;
        x->error = e.msg;
    } catch (OperandError&) {
        x->state = Ins::NOT_AN_OPERAND;
        x->error = "cannot encode: " + text;
    }
    x->writes = writes(text);
    x->neutral = find_neutral(text);
    return x;
}

// ---- values of operands
namespace {
struct Eval {
    const string& s;
    const Symbols& syms;
    size_t i = 0;
    [[noreturn]] void bad(const string& why = "invalid syntax") { throw AsmError{"bad expression \"" + s + "\": " + why}; }
    char at() {
        while (i < s.size() && s[i] == ' ') i++;
        return i < s.size() ? s[i] : 0;
    }
    bool take(const char* t) {
        at();
        size_t n = strlen(t);
        if (s.compare(i, n, t)) return false;
        i += n;
        return true;
    }
    int64_t atom() {
        char c = at();
        if (take("(")) {
            int64_t v = bits_or();
            if (!take(")")) bad();
            return v;
        }
        if (c == '-') return i++, -unary();
        if (c == '+') return i++, unary();
        if (c == '~') return i++, ~unary();
        if (c == '$' || (c >= '0' && c <= '9')) {
            int base = 10;
            if (c == '$') base = 16, i++;
            else if (c == '0' && i + 1 < s.size() && (s[i + 1] | 32) == 'x') base = 16, i += 2;
            else if (c == '0' && i + 1 < s.size() && (s[i + 1] | 32) == 'b') base = 2, i += 2;
            const char* b = s.c_str() + i;
            char* e;
            int64_t v = strtoll(b, &e, base);
            if (e == b) bad();
            i += e - b;
            if (i < s.size() && is_word(s[i])) bad();
            return v;
        }
        if ((c == '"' || c == '\'') && i + 2 < s.size() && s[i + 2] == c) return i += 3, uint8_t(s[i - 2]);
        if (is_word(c)) {
            size_t b = i;
            while (i < s.size() && is_word(s[i])) i++;
            string n = s.substr(b, i - b);
            if ((n == "low" || n == "high") && take("(")) {
                int64_t v = bits_or();
                if (!take(")")) bad();
                return n == "low" ? v & 255 : v >> 8 & 255;
            }
            auto f = syms.find(n);
            if (f == syms.end()) throw AsmError{"undefined symbol in \"" + s + "\": name '" + n + "' is not defined"};
            return f->second;
        }
        bad();
    }
    int64_t unary() { return atom(); }
    int64_t product() {
        int64_t v = unary();
        for (;;) {
            if (take("*")) v *= unary();
            else if (take("//") || take("/")) {
                int64_t d = unary();
                if (!d) bad("division by zero");
                v /= d;
            } else if (take("%")) {
                int64_t d = unary();
                if (!d) bad("division by zero");
                v = (v % d + d) % d;
            } else return v;
        }
    }
    int64_t sum() {
        int64_t v = product();
        for (;;)
            if (take("+")) v += product();
            else if (take("-")) v -= product();
            else return v;
    }
    int64_t shift() {
        int64_t v = sum();
        for (;;)
            if (take("<<")) v <<= sum();
            else if (take(">>")) v >>= sum();
            else return v;
    }
    int64_t bits_and() {
        int64_t v = shift();
        while (take("&")) v &= shift();
        return v;
    }
    int64_t bits_xor() {
        int64_t v = bits_and();
        while (take("^")) v ^= bits_and();
        return v;
    }
    int64_t bits_or() {
        int64_t v = bits_xor();
        while (take("|")) v |= bits_xor();
        return v;
    }
};
} // namespace

int64_t evaluate(const string& expr, const Symbols& syms) {
    Eval e{expr, syms};
    int64_t v = e.bits_or();
    if (e.at()) e.bad();
    return v;
}

// ---- whole programs
static void cut_data(const string& t, string& kind, string& rest) {
    size_t i = t.find(' ');
    kind = t.substr(0, i);
    rest = i == t.npos ? "" : strip(t.substr(i));
}

static int64_t up_to(int64_t pc, int64_t n) { return ((-pc) % n + n) % n; }

Assembled assemble(const vector<Section>& sections) {
    Assembled r;
    vector<vector<char>> far(sections.size());
    for (size_t s = 0; s < sections.size(); s++) far[s].resize(sections[s].lines.size());
    vector<vector<int64_t>> pcs(sections.size());
    string kind, rest;
    // the size of data never changes
    vector<vector<int64_t>> sizes(sections.size());
    for (size_t s = 0; s < sections.size(); s++)
        for (auto& l : sections[s].lines) {
            int64_t n = 0;
            if (l.k == 'i') {
                if (l.in->state != Ins::GOOD) throw AsmError{l.in->error};
                n = l.in->size;
            } else if (l.k == 'd') {
                cut_data(*l.t, kind, rest);
                if (kind == "db") n = int64_t(split_ops(rest).size());
                else if (kind == "dw") n = 2 * int64_t(split_ops(rest).size());
                else if (kind == "ds") n = atoll(split_ops(rest)[0].c_str());
                else if (kind == "align") n = -atoll(rest.c_str());
                else if (kind == "whole") n = -1000000 - atoll(rest.c_str());
            }
            sizes[s].push_back(n);
        }
    auto advance = [](int64_t pc, int64_t n) {
        if (n >= 0) return pc + n;
        if (n > -1000000) return pc + up_to(pc, -n);
        return pc + (pc % 256 + (-1000000 - n) > 256 ? up_to(pc, 256) : 0); // the next bytes must not cross a page
    };
    for (bool grew = true; grew;) {
        r.syms.clear();
        r.order.clear();
        for (size_t s = 0; s < sections.size(); s++) {
            int64_t pc = sections[s].org;
            pcs[s].clear();
            auto& ls = sections[s].lines;
            for (size_t i = 0; i < ls.size(); i++) {
                pcs[s].push_back(pc);
                if (ls[i].k == 'l') {
                    if (!r.syms.emplace(*ls[i].t, pc).second) throw AsmError{"duplicate label " + *ls[i].t};
                    r.order.emplace_back(*ls[i].t, pc);
                } else if (ls[i].k == 'q') {
                    cut_data(*ls[i].t, kind, rest);
                    int64_t v = atoll(rest.c_str());
                    if (r.syms.emplace(kind, v).second) r.order.emplace_back(kind, v);
                } else if (ls[i].k != 'c') {
                    pc = advance(pc, sizes[s][i]);
                    if (far[s][i]) pc += ls[i].in->text[0] == 'd' ? 2 : 1;
                }
            }
        }
        grew = false;
        for (size_t s = 0; s < sections.size(); s++) {
            auto& ls = sections[s].lines;
            for (size_t i = 0; i < ls.size(); i++) {
                if (ls[i].k != 'i' || far[s][i]) continue;
                const Code& c = ls[i].in->code.back();
                if (c.k != 'r') continue;
                int64_t d = evaluate(c.expr, r.syms) - pcs[s][i] - 2;
                if (d < -128 || d > 127) far[s][i] = 1, grew = true;
            }
        }
    }
    for (size_t s = 0; s < sections.size(); s++) {
        vector<uint8_t> buf;
        Lines fl;
        auto& ls = sections[s].lines;
        auto word = [&](int64_t v) { buf.push_back(v & 255), buf.push_back(v >> 8 & 255); };
        for (size_t i = 0; i < ls.size(); i++) {
            Line l = ls[i];
            int64_t pc = pcs[s][i];
            if (l.k == 'i') {
                const string& t = l.in->text;
                if (far[s][i]) {
                    if (starts(t, "djnz")) {
                        string to = strip(t.substr(4));
                        fl.push_back(I("dec b"));
                        fl.push_back(I("jp nz," + to));
                        buf.push_back(5), buf.push_back(0xC2);
                        word(evaluate(to, r.syms));
                        continue;
                    }
                    l = I("jp" + t.substr(2));
                }
                fl.push_back(l);
                for (auto& c : l.in->code) {
                    if (!c.k) {
                        buf.push_back(c.v);
                        continue;
                    }
                    int64_t v = evaluate(c.expr, r.syms);
                    if (c.k == 'w') word(v);
                    else if (c.k == 'W') word((v & 255) << 8 | (v >> 8 & 255));
                    else if (c.k == 'r') buf.push_back((v - pc - 2) & 255);
                    else if (c.k == 'd') {
                        if (v < -128 || v > 127) throw AsmError{"index offset out of range: " + l.in->text};
                        buf.push_back(v & 255);
                    } else {
                        if (v < -128 || v > 255) throw AsmError{cat("byte out of range (", v, "): ", l.in->text)};
                        buf.push_back(v & 255);
                    }
                }
                continue;
            }
            if (l.k == 'd') {
                cut_data(*l.t, kind, rest);
                if (kind == "whole") { // other assemblers do not know it
                    if (pc % 256 + atoll(rest.c_str()) > 256) {
                        buf.resize(buf.size() + up_to(pc, 256));
                        fl.push_back(Data("align 256"));
                    }
                    continue;
                }
                fl.push_back(l);
                if (kind == "db")
                    for (auto& o : split_ops(rest)) buf.push_back(evaluate(o, r.syms) & 255);
                else if (kind == "dw")
                    for (auto& o : split_ops(rest)) word(evaluate(o, r.syms));
                else if (kind == "ds" || kind == "align") buf.resize(buf.size() + advance(pc, sizes[s][i]) - pc);
                continue;
            }
            fl.push_back(l);
        }
        r.bytes.emplace_back(sections[s].bank, std::move(buf));
        r.final.push_back({sections[s].bank, sections[s].org, std::move(fl)});
    }
    return r;
}
