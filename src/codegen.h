// The code generator.
//
// FnGen turns one function into Z80 instructions for one particular choice of registers.
// The search in compiler.cpp runs it many times and keeps the cheapest result.
//
// How values move:
//  * 8-bit expressions are evaluated into A (gen8), 16-bit ones into a pair (gen16).
//  * "bound" says which registers hold a local or a partial result. Taking a busy one
//    throws Infeasible, so a bad choice is rejected instead of producing wrong code.
//  * Locals are released after their last use, and pushed around calls that would destroy them.
//  * emit() adds up T-states: "w" is an upper bound, "e" an estimate used to compare choices.
#pragma once
#include "compiler.h"
#include <deque>
#include <optional>

/** What a name stands for */
struct Entity {
    enum K : uint8_t { NONE, SLOT, INT, FIXED, POISON, DECL } k = NONE;
    // INT: a constant. FIXED: a local pointer that never changes and points at a fixed address: it needs no place.
    // POISON: a local whose declaration has an error. Statements that use it are skipped, not reported.
    bool address = false; // a constant made from an address, like const TOP = scr(0, 8)
    Slot* slot = nullptr;
    int64_t v = 0;
    const Type* ty = nullptr; // of FIXED, or of an argument that became a constant
    Sym text = nullptr;
    Decl* d = nullptr;
};
using Scope = vector<std::pair<Sym, Entity>>;

/** A resolved memory operand */
struct Mem {
    string op;
    vector<string> post = {}; // instructions that follow, for *p++
    Loc pair = NOLOC;         // that holds the address; NOLOC: it is fixed
    bool tmp = false;
    int64_t off = 0;
    bool abs() const { return pair == NOLOC; }
    bool alu() const { return op == "(hl)" || op == "(hl')" || starts(op, "(ix") || starts(op, "(iy"); } // usable by ALU operations
};

struct Operand { // for an 8-bit operation
    string op;
    vector<string> post = {};
};

/** Where the result of a call goes: a register pair, or a jump if it is true (or false) */
struct Dst {
    Loc loc = HL;
    const string* jump = nullptr;
    bool sense = false;
};

struct FnGen {
    Compiler& C;
    Decl* fn;
    string label;
    Mode mode;
    int bank;
    const Places& places;

    Lines out;
    double w = 0, e = 0;
    string why;
    struct Held {
        Loc r;
        Slot* slot;
        const char* why;
        string name() const { return slot ? *slot->name : why; }
    };
    struct Bound { // which registers are in use, in the order in which they were taken
        vector<Held> v;
        Regs mask = 0;
        const Held* get(Loc r) const {
            if (mask & bit(r))
                for (auto& h : v)
                    if (h.r == r) return &h;
            return nullptr;
        }
        void set(Loc r, Slot* s, const char* why) {
            for (auto& h : v)
                if (h.r == r) {
                    h.slot = s, h.why = why;
                    return;
                }
            v.push_back({r, s, why});
            mask |= bit(r);
        }
        void remove(Loc r) {
            if (!(mask & bit(r))) return;
            mask &= ~bit(r);
            for (size_t i = 0; i < v.size(); i++)
                if (v[i].r == r) {
                    v.erase(v.begin() + i);
                    return;
                }
        }
    } bound;
    vector<Scope> scopes;
    std::shared_ptr<Slots> slots = std::make_shared<Slots>();
    Regs clob = 0;
    int nl = 0, depth = 0;
    struct Loop {
        string brk, cont;
        int depth;
        Sym label;
    };
    vector<Loop> loops;
    Sym named = nullptr; // the label in front of the loop that comes next
    struct Giving {      // for each inline function being pasted: where its result goes
        const Type* ret;
        Dst dst;
        bool busy;
        Inlined* cache;
    };
    vector<Giving> giving;
    int line;
    const SrcFile* file = nullptr; // of the inline function being pasted
    Sym inner = nullptr;           // its name
    bool instack = false;
    int exacting = 0; // inside so many exact blocks
    vector<std::pair<Sym, int64_t>> memslots;
    Names dying;
    double around = 0; // bytes that callers need to load the arguments, beyond the least
    std::deque<Slot> pool;
    std::shared_ptr<std::deque<Src>> sources = std::make_shared<std::deque<Src>>();
    vector<Loc> saved;

    FnGen(Compiler& C, Decl* fn, const string& label, Mode mode, int bank, const Places& places)
        : C(C), fn(fn), label(label), mode(mode), bank(bank), places(places), line(fn->line) {}

    // ---- plumbing
    [[noreturn]] void err(const string& m, int ln = 0) const { throw CompileError{ln ? ln : line, m}; }
    [[noreturn]] void no(const string& m) const { throw Infeasible{line, m}; }
    void emit(const string& i, int t = -1);
    template <class... T> void em(const T&... i) { (emit(i), ...); }
    void em(const vector<string>& v) {
        for (auto& i : v) emit(i);
    }
    void times(int n, const string& i) {
        while (n-- > 0) emit(i);
    }
    void raw(const string& i) { out.push_back(I(i)); }
    void exx();
    string lab() { return cat(label, '_', ++nl); }
    void place(const string& l) { out.push_back(Lab(l)); }
    using Cost = std::pair<double, double>;
    template <class F> Cost measured(F&& f) { // the cost of what f emits, without counting it yet
        double w0 = w, e0 = e;
        w = e = 0;
        f();
        Cost r{w, e};
        w = w0, e = e0;
        return r;
    }
    const string& last() const;
    void claim(Loc l, Slot* s, const char* why);
    void release(Loc l) {
        for (Loc r : regs_of(l)) bound.remove(r);
    }
    bool free(Loc l) const { return !(bound.mask & mask_of(l)); }

    /** Registers that are released at the end of a block */
    struct Hold {
        FnGen* g = nullptr;
        Loc l = NOLOC;
        Regs mine = 0;
        Hold() {}
        Hold(FnGen* g, Loc l, Regs mine) : g(g), l(l), mine(mine) {}
        Hold(Hold&& o) noexcept : g(o.g), l(o.l), mine(o.mine) { o.g = nullptr; }
        Hold(const Hold&) = delete;
        ~Hold() {
            if (g)
                for (Loc r : regs_of(l))
                    if (mine & bit(r)) g->bound.remove(r);
        }
        operator Loc() const { return l; }
    };
    Hold tmp(const vector<Loc>& prefs);
    Hold tmp8();
    Hold tmp16(const vector<Loc>& prefs = {HL, DE, BC}) { return tmp(prefs); }
    Hold holding(Loc l); // busy meanwhile, unless they already are

    // ---- names, constants, types
    const Entity* find(Sym n) const; // in the scopes
    Entity lookup(Sym n, int ln = 0) const;
    Slot* local(const Node* e) const;
    void touch(const Decl* g) const;
    Val fold(const Node* e) { return C.fold(e, this); }
    int64_t number(const Node* e, const string& what = "value");
    std::optional<string> symconst(const Node* e);
    bool isfnname(const Node* e) const;
    std::optional<string> static_(const Node* e, bool check = true);
    Layout layout(const Node* e) const;
    const Type* typeof_(const Node* e);
    const Type* pointed(const Node* e);
    bool is_address(const Node* e) const;
    Node* join(Node* e);

    // ---- operands
    Loc reg8_of(const Node* e);
    Loc pair_of(const Node* e);
    struct PtrOff {
        Node* p;
        int64_t off;
        bool post;
    };
    std::optional<PtrOff> ptr_off(const Node* e);
    std::optional<Mem> trivial(const Node* e);
    struct Resolved {
        Mem m;
        Hold h;
        const Mem* operator->() const { return &m; }
        const Mem& operator*() const { return m; }
    };
    Resolved mem(Node* e, const vector<Loc>& prefs = {HL, DE, BC});
    void addk(Loc dst, int64_t k);
    void addk(Loc dst, const string& k);
    Node* scaled(Node* i, int64_t s, int ln);
    void addr(Node* e, Loc dst);

    // ---- 8-bit expressions, into A
    string imm8(const Val& v) const;
    std::optional<Operand> operand8(const Node* e);
    bool effects(const Node* e) const;
    static bool meets(const string& a, const string& b);
    void gen8_to(Node* e, Loc r);
    void gen8(Node* e);
    void boolean(Node* e);
    void bin8(Node* e);
    void shift8(Op op, int n, bool signed_);
    void mul8(int k);
    void call8(Node* e);
    void lowbyte(Node* e);

    // ---- 16-bit expressions, into a pair
    bool refs(const Node* e, Regs regs) const;
    bool leftmost_only(const Node* e, Regs regs) const;
    void gen16s(Node* e, Loc dst);
    void move16(Loc d, Loc s);
    void gen16(Node* e, Loc dst);
    void gen16_(Node* e, Loc dst);
    void load16(Node* e, Loc dst);
    void add16(Loc dst, Node* b);
    void bin16(Node* e, Loc dst);
    void logic16(Op op, Loc dst, int k);
    void shift16(Loc dst, Op op, int n, bool signed_);
    void mul16(Loc dst, int k);
    void call16(Node* e, Loc dst);
    void scraddr(Sym g, Node* x, Node* y, Loc lo, Loc hi);

    // ---- conditions
    void cond(Node* e, const string& lbl, bool sense);
    void compare(Op op, Node* a, Node* b, const string& lbl);
    void cmpops(Node* a, Node* b, int bias, bool swapped = false);
    void compare16(Op op, Node* a, Node* b, const string& lbl);
    Hold pairval(Node* e);
    void cmp16(Op op, const string& lo, const string& hi, const string& l2, const string& h2, bool signed_, const string& lbl);

    // ---- calls
    struct Arg {
        Loc loc;
        const Type* ty;
        Sym label;
    };
    void invoke(const vector<Arg>& params, const vector<Node*>& args, Regs clob, const std::function<void()>& body, const string& what, Decl* callee = nullptr);
    void fits(const Node* e, const Type* ty, const string& what);
    void call(Node* e, const Dst& dst = {});
    void unload(vector<std::pair<Loc, Slot*>> todo);
    void call_pointer(Node* e, const Dst& dst);
    void inline_(Decl* g, Node* e, const Dst& dst);

    // ---- statements
    Slot* declare(Sym name, const Type* ty, Loc reg, Key key, Node* init = nullptr);
    void kill(Slot* s);
    void store16abs(const string& label, Node* e);
    void set(Sym n, const Entity& x);
    void set(Sym n, Slot* s);
    void set(Sym n, int64_t v);
    void block(List* ss, const vector<Slot*>& inherit = {});
    void statement(Node* s, const vector<Slot*>& inh);
    void mark(const string& what);
    void gap() { if (exacting) mark("gap"); }
    void meet(const string& l) { // a label where A and the flags are free, however one gets there
        gap();
        place(l);
        if (exacting) mark("free");
    }
    void s_exact(Node* s, const vector<Slot*>& inh);
    void s_until(Node* s);
    void point_stack(Node* e, const string& save = "");
    void comment(int ln);
    std::shared_ptr<const vector<Local>> visible() const;
    void directcall(const Node* e);
    const Names& changing();
    void s_var(Node* s);
    void s_expr(Node* s);
    void fill(Node* e);
    void copy(Node* e);
    void ldir(const Val& k);
    void guard(const Node* l, const Node* r, Op op);
    void s_assign(Node* s);
    void assign_bit(Node* l, Op op, Node* r);
    void name_bits(Node* s);
    void assign8(Node* l, Op op, Node* r);
    void assign16(Node* l, Op op, Node* r, const Type* t);
    void rmw16(Node* l, Op op, Node* r);
    void s_if(Node* s);
    void s_match(Node* s);
    void loop(const std::function<void()>& body, const std::function<void()>& extra, double n, double est, const string& brk, const string& cont);
    void s_while(Node* s);
    void s_repeat(Node* s);
    void s_for(Node* s);
    void s_each(Node* s);
    string leaving(bool cont, Sym to);
    void s_return(Node* s);
    void s_give(Node* s);
    void masked(const std::function<void()>& body);
    void pageout(const char* port = "$7FFD");
    void setbank(int n, int old);
    void mapbank();
    void s_withbank(Node* s, const vector<Slot*>& inh);
    void s_flip();
    void s_stack(Node* s, const vector<Slot*>& inh);
    void s_push(Node* s);
    void s_out(Node* s);
    void s_nextreg(Node* s);
    void s_down(Node* s);
    void s_asm(Node* s);
    void s_draw(Node* s);
    void s_print(Node* s);
};
