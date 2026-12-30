// Basic things that every part of the compiler uses: names, numbers, errors, places for values.
#pragma once
#include <cmath>
#include <bit>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using std::string;
using std::string_view;
using std::vector;

// ---- names. Equal names are the same pointer, so comparing them is cheap.
using Sym = const string*;
Sym sym(string_view s);

inline const Sym S_u8 = sym("u8"), S_i8 = sym("i8"), S_u16 = sym("u16"), S_i16 = sym("i16"), S_bool = sym("bool"),
                 S_lo = sym("lo"), S_hi = sym("hi"), S_word = sym("word"), S_ptr = sym("ptr"), S_high = sym("high"),
                 S_low = sym("low"), S_abs = sym("abs"), S_distance = sym("distance"), S_in = sym("in"), S_key = sym("key"),
                 S_pop = sym("pop"), S_scr = sym("scr"), S_cell = sym("cell"), S_attr = sym("attr"), S_len = sym("len"),
                 S_sizeof = sym("sizeof"), S_fill = sym("fill"), S_copy = sym("copy"), S_empty = sym(""), S_main = sym("main"),
                 S_back_scr = sym("back_scr"), S_back_cell = sym("back_cell"), S_back_attr = sym("back_attr"),
                 S_print_str = sym("print_str"), S_print_num = sym("print_num"), S_shift_tables = sym("shift_tables"),
                 S_counter = sym("(counter)"), S_sp = sym("sp");

/** A set of names, small and sorted */
struct Names {
    vector<Sym> v;
    bool has(Sym s) const;
    void add(Sym s);
    void add(const Names& o);
    void remove(const Names& o);
    void clear() { v.clear(); }
};

// ---- registers and other places of a value
enum Loc : uint8_t {
    NOLOC, MEM,
    B, C, D, E, H, L, IXH, IXL, IYH, IYL,
    SB, SC, SD, SE, SH, SL, // the shadow set, written b' c' d' e' h' l'
    A,
    BC, DE, HL, IX, IY, SBC, SDE, SHL,
    LOCS
};
extern const string LOC_NAME[LOCS];
inline const string& nm(Loc l) { return LOC_NAME[l]; }
Loc loc_named(string_view s); // NOLOC if there is none

using Regs = uint32_t; // a set of 8-bit registers
constexpr Regs bit(Loc r) { return Regs(1) << r; }
constexpr Regs ALL_MAIN = bit(B) | bit(C) | bit(D) | bit(E) | bit(H) | bit(L);
constexpr Regs ALL_HALVES = bit(IXH) | bit(IXL) | bit(IYH) | bit(IYL);
constexpr Regs ALL_SHADOWS = bit(SB) | bit(SC) | bit(SD) | bit(SE) | bit(SH) | bit(SL);

inline bool is_half(Loc l) { return l >= IXH && l <= IYL; }
inline bool is_main8(Loc l) { return l >= B && l <= L; }
inline bool is_shadow(Loc l) { return (l >= SB && l <= SL) || l >= SBC; }
inline bool is_reg8(Loc l) { return l >= B && l <= SL; }
inline bool is_idx(Loc l) { return l == IX || l == IY; }
inline bool is_main16(Loc l) { return l == BC || l == DE || l == HL; }
inline bool is_pair(Loc l) { return is_main16(l) || l >= SBC; } // has a high and a low register of its own
Loc lo_of(Loc p);
Loc hi_of(Loc p);
Loc pair_with(Loc r); // the pair that an 8-bit register belongs to, which is what push and pop work on

/** The 8-bit registers that a place occupies, the high one first */
struct RegList {
    int n = 0;
    Loc r[2] = {NOLOC, NOLOC};
    const Loc* begin() const { return r; }
    const Loc* end() const { return r + n; }
};
RegList regs_of(Loc l);
Regs mask_of(Loc l);
vector<string> reg_names(Regs s); // sorted

// ---- numbers known at compile time
struct Val {
    char k = 0; // 0: not known, 'i' or 'f'
    int64_t i = 0;
    double d = 0;
    Val() {}
    static Val of(int64_t v) { Val x; x.k = 'i'; x.i = v; return x; }
    static Val real(double v) { Val x; x.k = 'f'; x.d = v; return x; }
    explicit operator bool() const { return k != 0; } // is it known?
    bool truth() const { return k == 'i' ? i != 0 : d != 0; }
    double num() const { return k == 'i' ? double(i) : d; }
    int64_t trunc() const { return k == 'i' ? i : int64_t(d); }
    int64_t round() const { return k == 'i' ? i : int64_t(std::nearbyint(d)); } // half to even
    bool whole() const { return k == 'i' || d == std::floor(d); }
    bool is(int64_t v) const { return k == 'i' ? i == v : k && d == double(v); }
    string text() const;
};
int compare(const Val& a, const Val& b); // -1, 0, 1

// ---- text
template <class T> void put_text(string& o, const T& x) {
    if constexpr (std::is_same_v<T, Loc>) o += nm(x);
    else if constexpr (std::is_same_v<T, Sym>) o += *x;
    else if constexpr (std::is_same_v<T, char>) o += x;
    else if constexpr (std::is_same_v<T, Val>) o += x.text();
    else if constexpr (std::is_integral_v<T>) o += std::to_string(x);
    else o += x;
}
/** Everything one after the other as text */
template <class... T> string cat(const T&... x) {
    string o;
    (put_text(o, x), ...);
    return o;
}
string hex(int64_t v, int digits = 1);   // upper case
string repr(string_view s);            // in quotes: 'x'
string signed_(int64_t v);               // with + or -
string fmt(int64_t v);                   // a number for the assembler
inline string fmt(const Val& v) { return fmt(v.trunc()); }
string strip(string_view s);
string upper(string_view s);
string lower(string_view s);
vector<string> split(string_view s, char c);
vector<string> words_of(string_view s); // at white space
string join(const vector<string>& v, string_view with);
string replace(string s, string_view what, string_view with, int times = -1);
bool starts(string_view s, string_view with);
bool ends(string_view s, string_view with);
bool is_word(char c); // letter, digit or _
void each_word(string_view s, const std::function<void(string_view, size_t)>& f); // with its position
vector<uint32_t> letters(string_view utf8);
string utf8(uint32_t c);

// ---- errors
struct SrcFile {
    string path;
    vector<string> lines;
};

struct Found {
    const SrcFile* file;
    int line;
    string msg;
};

struct List;

/** An error in the source. When several were found, this is the first and "all" has every one. */
struct CompileError {
    int line;
    string msg;
    vector<Found> all = {};
    bool placed = false;      // has the statement to blame been looked for?
    List* where = nullptr;    // the block and
    int at = 0;               // the number of the statement
    bool follows = false;     // not an error of its own: it follows from one that is already reported
};

/** This choice of registers cannot work; the search tries another */
struct Infeasible {
    int line;
    string msg;
};
