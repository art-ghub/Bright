#include "base.h"
#include <algorithm>
#include <deque>

Sym sym(string_view s) {
    static std::unordered_map<string_view, Sym> all;
    static std::deque<string> text;
    auto i = all.find(s);
    if (i != all.end()) return i->second;
    text.emplace_back(s);
    Sym p = &text.back();
    all.emplace(string_view(*p), p);
    return p;
}

bool Names::has(Sym s) const { return std::binary_search(v.begin(), v.end(), s); }

void Names::add(Sym s) {
    auto i = std::lower_bound(v.begin(), v.end(), s);
    if (i == v.end() || *i != s) v.insert(i, s);
}

void Names::add(const Names& o) {
    if (o.v.empty()) return;
    if (v.empty()) {
        v = o.v;
        return;
    }
    if (std::includes(v.begin(), v.end(), o.v.begin(), o.v.end())) return;
    vector<Sym> r;
    r.reserve(v.size() + o.v.size());
    std::set_union(v.begin(), v.end(), o.v.begin(), o.v.end(), std::back_inserter(r));
    v = std::move(r);
}

void Names::remove(const Names& o) {
    v.erase(std::remove_if(v.begin(), v.end(), [&](Sym s) { return o.has(s); }), v.end());
}

const string LOC_NAME[LOCS] = {"",    "mem", "b",  "c",  "d",  "e",  "h",  "l",  "ixh", "ixl", "iyh", "iyl", "b'",  "c'",
                               "d'",  "e'",  "h'", "l'", "a",  "bc", "de", "hl", "ix",  "iy",  "bc'", "de'", "hl'"};

Loc loc_named(string_view s) {
    for (int i = 1; i < LOCS; i++)
        if (LOC_NAME[i] == s) return Loc(i);
    return NOLOC;
}

Loc lo_of(Loc p) {
    switch (p) {
        case BC: return C;
        case DE: return E;
        case HL: return L;
        case SBC: return SC;
        case SDE: return SE;
        case SHL: return SL;
        default: return NOLOC;
    }
}

Loc hi_of(Loc p) {
    Loc l = lo_of(p);
    return l == NOLOC ? l : Loc(l - 1);
}

Loc pair_with(Loc r) {
    switch (r) {
        case B: case C: return BC;
        case D: case E: return DE;
        case H: case L: return HL;
        case IXH: case IXL: return IX;
        case IYH: case IYL: return IY;
        case SB: case SC: return SBC;
        case SD: case SE: return SDE;
        case SH: case SL: return SHL;
        default: return NOLOC;
    }
}

RegList regs_of(Loc l) {
    if (l == NOLOC || l == MEM) return {};
    if (l < BC) return {1, {l, NOLOC}};
    if (l == IX) return {2, {IXH, IXL}};
    if (l == IY) return {2, {IYH, IYL}};
    return {2, {hi_of(l), lo_of(l)}};
}

Regs mask_of(Loc l) {
    Regs m = 0;
    for (Loc r : regs_of(l)) m |= bit(r);
    return m;
}

vector<string> reg_names(Regs s) {
    vector<string> v;
    for (int i = B; i <= A; i++)
        if (s & bit(Loc(i))) v.push_back(LOC_NAME[i]);
    std::sort(v.begin(), v.end());
    return v;
}

int compare(const Val& a, const Val& b) {
    if (a.k == 'i' && b.k == 'i') return a.i < b.i ? -1 : a.i > b.i;
    double x = a.num(), y = b.num();
    return x < y ? -1 : x > y;
}

string Val::text() const {
    if (k == 'i') return std::to_string(i);
    char t[40];
    for (int p = 1; p <= 17; p++) {
        snprintf(t, sizeof t, "%.*g", p, d);
        if (strtod(t, nullptr) == d) break;
    }
    string s = t;
    double m = std::fabs(d);
    if (m >= 1e16 || (m < 1e-4 && m != 0)) return s;
    if (s.find('e') != string::npos) {
        snprintf(t, sizeof t, "%.0f", d);
        s = t;
    }
    if (s.find('.') == string::npos && s.find('n') == string::npos) s += ".0";
    return s;
}

string hex(int64_t v, int digits) {
    char t[24];
    snprintf(t, sizeof t, "%0*llX", digits, (unsigned long long)v);
    return t;
}

string signed_(int64_t v) { return (v < 0 ? "" : "+") + std::to_string(v); }

string fmt(int64_t v) {
    if (v > -10 && v < 10) return std::to_string(v);
    if (v > 255 || v < -255) return "$" + hex(v & 0xffff);
    return "$" + hex(v & 255, 2);
}

string repr(string_view s) {
    char q = s.find('\'') != s.npos && s.find('"') == s.npos ? '"' : '\'';
    string o(1, q);
    for (char c : s) {
        if (c == q || c == '\\') o += '\\', o += c;
        else if (c == '\n') o += "\\n";
        else if (c == '\t') o += "\\t";
        else if (c == '\r') o += "\\r";
        else if ((unsigned char)c < 32 || c == 127) {
            char t[8];
            snprintf(t, sizeof t, "\\x%02x", (unsigned char)c);
            o += t;
        } else o += c;
    }
    return o + q;
}

static bool space(char c) { return c == ' ' || (c >= 9 && c <= 13); }

string strip(string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && space(s[a])) a++;
    while (b > a && space(s[b - 1])) b--;
    return string(s.substr(a, b - a));
}

string upper(string_view s) {
    string o(s);
    for (char& c : o)
        if (c >= 'a' && c <= 'z') c -= 32;
    return o;
}

string lower(string_view s) {
    string o(s);
    for (char& c : o)
        if (c >= 'A' && c <= 'Z') c += 32;
    return o;
}

vector<string> split(string_view s, char c) {
    vector<string> v;
    for (size_t a = 0;;) {
        size_t b = s.find(c, a);
        v.emplace_back(s.substr(a, b == s.npos ? s.npos : b - a));
        if (b == s.npos) return v;
        a = b + 1;
    }
}

vector<string> words_of(string_view s) {
    vector<string> v;
    for (size_t a = 0; a < s.size();) {
        while (a < s.size() && space(s[a])) a++;
        size_t b = a;
        while (b < s.size() && !space(s[b])) b++;
        if (b > a) v.emplace_back(s.substr(a, b - a));
        a = b;
    }
    return v;
}

string join(const vector<string>& v, string_view with) {
    string o;
    for (size_t i = 0; i < v.size(); i++) {
        if (i) o += with;
        o += v[i];
    }
    return o;
}

string replace(string s, string_view what, string_view with, int times) {
    for (size_t a = 0; times && (a = s.find(what, a)) != s.npos; a += with.size(), times--) s.replace(a, what.size(), with);
    return s;
}

bool starts(string_view s, string_view w) { return s.substr(0, w.size()) == w; }
bool ends(string_view s, string_view w) { return s.size() >= w.size() && s.substr(s.size() - w.size()) == w; }

bool is_word(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || (c & 0x80); }

void each_word(string_view s, const std::function<void(string_view, size_t)>& f) {
    for (size_t a = 0; a < s.size();) {
        if (!is_word(s[a])) {
            a++;
            continue;
        }
        size_t b = a;
        while (b < s.size() && is_word(s[b])) b++;
        f(s.substr(a, b - a), a);
        a = b;
    }
}

vector<uint32_t> letters(string_view s) {
    vector<uint32_t> v;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i];
        int n = c < 0x80 ? 0 : c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        uint32_t x = n == 0 ? c : c & (0x3f >> n);
        i++;
        while (n-- && i < s.size()) x = x << 6 | (s[i++] & 0x3f);
        v.push_back(x);
    }
    return v;
}

string utf8(uint32_t c) {
    string o;
    if (c < 0x80) o += char(c);
    else if (c < 0x800) o += char(0xc0 | c >> 6), o += char(0x80 | (c & 63));
    else if (c < 0x10000) o += char(0xe0 | c >> 12), o += char(0x80 | (c >> 6 & 63)), o += char(0x80 | (c & 63));
    else o += char(0xf0 | c >> 18), o += char(0x80 | (c >> 12 & 63)), o += char(0x80 | (c >> 6 & 63)), o += char(0x80 | (c & 63));
    return o;
}
