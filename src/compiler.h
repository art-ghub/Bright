// The compiler: everything about a whole program. codegen.h has what is about one function.
#pragma once
#include "ast.h"
#include "z80asm.h"

constexpr double INF = HUGE_VAL;

/** What the compiler has to know about a computer with one size of memory. banks is 0 if there is no paging.
 *  Port $7FFD has the low three bits of a bank everywhere. bits says where the ones above them are, in order:
 *  0 to 7 are bits of $7FFD, 8 to 15 of the first of the other ports, 16 to 23 of the second. */
struct Machine {
    struct Port {
        int address, base; // base: what the bits that have nothing to do with the bank have to be
    };
    const char *platform, *name;
    int id, ram; // K
    int frame, line, screen; // T-states of a frame, of a scan line, and from the interrupt until the picture begins
    int z80;                 // number of the machine in a .z80 file
    vector<int> bits = {};
    vector<Port> ports = {}; // the other ports
    bool even = false;       // every instruction begins at an even T-state, so an odd one takes 1T more

    int banks() const { return ram < 128 ? 0 : z80n ? (ram - 256) / 16 : whole ? 0xE0 : ram / 16; } // the Next needs 256K itself
    int time(int t) const { return even ? t + (t & 1) : t; }
    int part(int bank, int from) const {
        int v = 0;
        for (size_t i = 0; i < bits.size(); i++)
            if (bits[i] >= from && bits[i] < from + 8 && bank >> (3 + i) & 1) v |= 1 << (bits[i] - from);
        return v;
    }
    int port_bits(int bank) const { return (bank & 7) | part(bank, 0); } // what selects a bank in port $7FFD
    int port_keep() const { return 0xF8 & ~part(-1, 0); } // the bits of port $7FFD that have nothing to do with the bank
    bool pages(size_t port) const { return part(-1, 8 * int(port) + 8); } // does this other port select banks?
    int port_value(size_t port, int bank) const { return whole ? bank : ports[port].base | part(bank, 8 * int(port) + 8); }
    string port_copy(size_t port) const; // the variable with its last value
    bool unlocks = false; // bit 5 of $7FFD is part of the bank, once port $EFF7 allows it
    bool whole = false;   // the number of a bank is written as it is, $7FFD is not used: with port $13AF on the TS configuration,
                          // whose .spg cannot fill the last 32 banks because the system needs them
    bool z80n = false;    // the ZX Spectrum Next: that goes to its registers $56 and $57, and its processor has more instructions
    string key() const;   // the platform, and its memory if there are several sizes
};
extern const vector<Machine> MACHINES;
extern const vector<std::pair<string, int>> CONSTS;

enum class Mode : uint8_t { MAIN, CRIT, ISR }; // interrupts are on, off, or this is the interrupt itself
extern const char* const MODE_NAME[];

/** What a local is known by, whichever registers are tried: the node that declares it, and which one of it */
struct Key {
    const void* p;
    int sub = -1;
    auto operator<=>(const Key&) const = default;
};

struct Slot {
    Sym name;
    const Type* ty;
    Loc loc;
    Key key;
    Sym label = nullptr;            // in memory
    const Type* written = nullptr;  // the type as it is in the source, where an enum still has its name
};

/** For the debugger: a local at the beginning of a statement */
struct Local {
    Sym name;
    const Type* ty;
    enum { GONE, REGISTER, MEMORY, ADDRESS, NUMBER } where; // GONE: the value is not needed any more
    Loc loc = NOLOC;
    Sym text = nullptr; // label or address
    int64_t v = 0;
};

/** Which source line the next instructions come from */
struct Src {
    const SrcFile* file;
    int line;
    Sym fn = nullptr; // at the beginning of a statement, where locals is what is known there
    std::shared_ptr<const vector<Local>> locals;
};

using Places = vector<std::pair<Key, Loc>>;
Loc place_of(const Places& p, const Key& k); // MEM if it is not there
Places with(Places p, const Key& k, Loc l);

struct SlotInfo {
    Sym name;
    const Type* ty;
    bool fixed;
};
using Slots = vector<std::pair<Key, SlotInfo>>;

/** A compiled version of a function */
struct Inst {
    Decl* f;
    string label;
    Mode mode;
    vector<Slot> params;
    double w = 0, e = 0;  // T-states: upper bound, estimate
    string why;           // there is no bound
    Lines out, final;
    Slots slots;
    vector<std::pair<Sym, int64_t>> mem; // locals in memory: label, size
    int bank = NOBANK;
    bool timed = false;  // has parts that take an exact time
    bool kept = false;   // and they do
    Regs clob = 0;
    vector<Loc> saves;
    double score = 0;
    std::shared_ptr<const void> sources; // keeps what the comments point at
};
using InstP = std::shared_ptr<Inst>;

/** Declarations by name, in the order in which they came */
class Dict {
    vector<std::pair<Sym, Decl*>> v;
    std::unordered_map<Sym, size_t> at;

public:
    Decl* get(Sym n) const {
        auto i = at.find(n);
        return i == at.end() ? nullptr : v[i->second].second;
    }
    void set(Sym n, Decl* d) {
        auto [i, fresh] = at.try_emplace(n, v.size());
        if (fresh) v.emplace_back(n, d);
        else v[i->second].second = d;
    }
    vector<Decl*> all() const {
        vector<Decl*> r;
        for (auto& x : v) r.push_back(x.second);
        return r;
    }
    const vector<std::pair<Sym, Decl*>>& items() const { return v; }
};

struct FnGen;

struct Inlined { // the copy of an inline function for one call
    List *body = nullptr, *main = nullptr;
    std::unique_ptr<Names> changing, assigned, rebound;
};

struct Options {
    string target; // empty: the first machine that the source lists
    int ram = 0;   // K, 0: any that the source lists
    vector<std::pair<string, string>> sets;
    bool small = false; // functions share equal endings
    bool debug = false; // note where locals are
    int random = 0;     // for tests: any registers that work, however bad
};

struct Failed {}; // errors have been reported in Compiler::errors

class Compiler {
public:
    Compiler(const string& path, const Options& o);
    ~Compiler();
    void load(const string& src);
    void compile();

    // what comes out
    string asm_text() const;
    string sld() const;
    string dbg();
    vector<uint8_t> sna() const, z80() const, spg() const, nex() const, tap() const;
    string map_text() const;
    string report() const;

    const Options& opt;
    string path;
    const SrcFile* cur = nullptr; // where errors are reported
    const Machine* machine = nullptr;
    vector<string> targets; // all machines that the source is for, or those with the chosen memory
    string first, target;   // the first one of the source, and the one chosen
    vector<Found> errors, warnings;
    bool paged = false;

    // ---- for the code generator
    Dict globals, structs, enums, bitsets;
    vector<Decl*> taken; // functions whose address is used
    bool iy_free = false;
    bool checking = false;
    std::unordered_map<Sym, int> isr_writes;
    bool isr_flips = false;
    bool timed = false;  // something in the program takes an exact time
    std::unordered_map<const Node*, Inlined> inlined;
    double thrift = 0.4; // how many T-states a byte is worth

    const Type* ty(const Type* t);
    int64_t sizeof_(const Type* t);
    std::pair<int64_t, const Type*> field(Sym s, Sym f, FnGen& gen);
    Val fold(const Node* e, FnGen* gen);
    Sym string_label(Sym s);
    Sym srcline(int ln, const SrcFile* file); // the line with its number, or nullptr if there is nothing
    int bit_mask(Sym bits, Sym name, FnGen* gen, int line = 0);
    const Type* signature(Decl* f);
    bool convention(const vector<const Type*>& types, vector<Loc>& out);
    InstP pointed_at(Decl* f, int line);
    Mode usual() const { return quiet ? Mode::CRIT : Mode::MAIN; } // the interrupt mode of code outside critical blocks
    std::pair<bool, bool> traits(Decl* f, vector<Decl*> seen = {}); // depends on: interrupt mode, mapped bank
    vector<Decl*> reach(Decl* f);
    Decl* banked(const Node* e, FnGen* gen); // NAME.bank
    InstP instance(Decl* f, Mode mode, int bank, int line);
    bool in_one_page(Decl* g, int64_t size);
    Sym memlabel(const string& fn, Key key, Sym name);
    Sym drawfn(Decl* s, Sym mode, const string& back, FnGen& gen);
    Sym fontfn(Decl* f, Sym name, const Node* s, bool signed_);
    Sym loosefn(Sym buf, bool flip, FnGen& gen);
    bool flips_used();
    void check_assert(int line, const Node* e, Sym m, FnGen* gen);
    const int64_t* constant(Sym n) const { // one that is part of the language, like WHITE or BANKS
        auto i = consts.find(n);
        return i == consts.end() ? nullptr : &i->second;
    }

private:
    int org = 0x8000;
    vector<std::pair<Sym, string>> sets;
    Decl* memory = nullptr;
    struct Fixed {
        int64_t a, b; // b is -1 if only one address is given
        int line;
    };
    std::map<string, Fixed> fixed_places;               // the entries of the memory block with a meaning
    std::unordered_map<Sym, std::pair<int64_t, int64_t>> regions;
    bool quiet = false;                                 // "interrupts off": for the whole program
    vector<Decl*> asserts, skipped, in_regions;         // skipped: declarations that a "when" left out
    std::unordered_map<Sym, int64_t> consts, tops;
    std::unordered_map<const Decl*, Val> const_values;
    std::unordered_map<const Type*, const Type*> resolved;
    vector<Sym> consting;
    vector<std::pair<Sym, Sym>> strings;                // text and label
    std::unordered_map<Sym, Sym> string_at;
    std::unique_ptr<FnGen> g0;                          // for expressions outside functions
    vector<std::unique_ptr<SrcFile>> files;
    std::map<std::pair<const SrcFile*, int>, Sym> srclines;

    struct InstKey {
        Decl* f;
        Mode mode;
        int bank;
        auto operator<=>(const InstKey&) const = default;
    };
    std::map<InstKey, InstP> insts;
    vector<Decl*> active;
    vector<InstP> order;
    std::map<std::pair<string, Key>, Sym> memlabels;
    std::unordered_set<Sym> memlabels_used;
    std::unordered_map<Sym, int> calls;
    bool calls_known = false;
    std::shared_ptr<Slots> lastslots; // of the attempt that began last
    InstP irq, main, tables;
    int table = 0, stack = 0;
    int waits = 0;          // labels made for waiting
    int64_t irq_time = -1;  // from the interrupt until it returns, or -1
    Assembled result;

    // compiler.cpp
    const SrcFile* file(const string& path, const string& src);
    void attempting(int line, const SrcFile* file, const std::function<void()>& f);
    vector<Decl*> load(const string& src, const string& path);
    vector<Decl*> expand(const vector<Decl*>& ds);
    void choose(const vector<Decl*>& ds);
    void add_all(const vector<Decl*>& ds);
    void add(Decl* d);
    void read_memory();
    void put(Decl* g, Val addr);
    void fill_regions();
    void settle(Decl* g);
    Node* hoist(const Type* t, Node* e, Decl* g);
    vector<std::pair<int, string>> values(const Type* t, const Node* e, Decl* g);
    Val fold0(const Node* e, FnGen* gen);
    Val builtin(const Node* e, FnGen* gen);
    int64_t enum_top(Sym n);
    void link_functions();
    void take_address(Decl* f, int line);
    int calls_of(Decl* f);
    InstP attempt(Decl* f, const string& label, Mode mode, int bank, const Places& am);
    InstP any_that_works(Decl* f, const string& label, Mode mode, int bank);
    InstP search(Decl* f, const string& label, Mode mode, int bank);
    void start();

    // pictures.cpp
    void sprite(Decl* s);
    void loose_sprite(Decl* s);
    void font(Decl* f);
    void font_names();
    vector<Decl*> loose_here();
    Decl* write(Sym name, const string& src);
    Decl* shift_tables();
    Decl* picture_data(Decl* s, const string& suffix, vector<uint8_t> raw);

    // checks.cpp
    void count_arguments();
    void stop_if_errors();
    void check();
    void reset(const Dict& keep);
    void take_out(CompileError& e);
    void warn();
    void warn_locals(Decl* f, struct Mentions& m);
    void warn_matches(Decl* f);

    // layout.cpp
    struct Place {
        int64_t a, b;
        string what;
        const SrcFile* file;
        int line;
    };
    vector<Place> places(int64_t end = -1);
    void check_places(int64_t end);
    string memory_map();
    void quick_save();
    Lines data(Decl* g);
    Lines memory_check();
    void layout();
    vector<InstP> in_line();
    void share_endings(const vector<InstP>& order);
    Lines pack(const vector<Decl*>& tables, std::unordered_map<Sym, Lines>& blocks, vector<Section> secs, size_t gap);
    const vector<uint8_t>* bytes_of(int bank) const;

    // timing.cpp
    void keep_time(Inst& f);
    void keep_times(const vector<InstP>& line);

    // debug.cpp
    string source_path(const SrcFile* f) const;
    string debug_type(const Type* t);
};

/** The number of arguments of a built-in function, or -1 */
int arguments_of(Sym f);
Lines saving(const vector<Loc>& pairs, const string& label, bool quick, Lines& post);
Lines peephole(Lines out);
int64_t scr_addr(int64_t x, int64_t y);
int64_t cell_addr(int64_t c, int64_t r);
int64_t attr_addr(int64_t c, int64_t r);
string prelude_path(); // empty if there is no such file next to the program
extern const char* const PRELUDE;
