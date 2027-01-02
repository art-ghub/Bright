// The code generator: registers, names, operands, expressions, conditions and calls.
#include "codegen.h"
#include <algorithm>

static const char* PARTIAL = "a partial result";
static const char* ARGUMENT = "an argument";
static const char* TEMPORARY = "a temporary";

static const char* alu_op(Op o) {
    switch (o) {
        case Op::ADD: return "add a,";
        case Op::SUB: return "sub ";
        case Op::AND: return "and ";
        case Op::OR: return "or ";
        case Op::XOR: return "xor ";
        default: return "";
    }
}
static Op negate(Op o) {
    switch (o) {
        case Op::EQ: return Op::NE;
        case Op::NE: return Op::EQ;
        case Op::LT: return Op::GE;
        case Op::GE: return Op::LT;
        case Op::GT: return Op::LE;
        default: return Op::GT;
    }
}
static Op swapped_(Op o) { return o == Op::LT ? Op::GT : o == Op::GT ? Op::LT : o == Op::LE ? Op::GE : o == Op::GE ? Op::LE : o; }
static int log2_(int64_t k) { return std::bit_width(uint64_t(k)) - 1; }
static bool power(int64_t k) { return k > 0 && !(k & (k - 1)); }

// ---------------------------------------------------------------- plumbing
/** Output an instruction and add up its cost.
 *  Shadow registers are written with a quote, as in "ld a,b'". Such an instruction is
 *  wrapped in exx, and an exx that directly follows another one cancels it. */
void FnGen::emit(const string& i, int t) {
    const Ins* x = ins(i);
    if (x->shadow) {
        if (x->mixed) no(i + ": main and shadow registers cannot meet in one instruction");
        exx();
    }
    const Ins* p = x->plain;
    if (t < 0) {
        if (p->state == Ins::BAD) no(p->error);
        if (p->state == Ins::NOT_AN_OPERAND) throw OperandError{};
        t = p->t;
    }
    t = C.machine->time(t);
    Line l{'i', nullptr, p};
    int k = int(out.size()) - 1;
    if (!x->shadow && p->neutral)
        while (k >= 0 && out[k].k == 'c') k--;
    if (!x->shadow && p->neutral && k >= 0 && out[k].in == I_exx) { // stay in the shadow set a little longer
        out.erase(out.begin() + k);
        out.push_back(l);
        out.push_back({'i', nullptr, I_exx});
    } else out.push_back(l);
    w += t;
    e += t;
    if (!x->call) clob |= x->writes;
    if (x->shadow) exx();
}

/** Switch register sets, or undo the switch just made */
void FnGen::exx() {
    int k = int(out.size()) - 1;
    while (k >= 0 && out[k].k == 'c') k--;
    int cost = 4;
    if (k >= 0 && out[k].in == I_exx) {
        out.erase(out.begin() + k);
        cost = -4;
    } else out.push_back({'i', nullptr, I_exx});
    w += cost;
    e += cost;
}

/** The last instruction, if nothing has been placed after it */
const string& FnGen::last() const { return !out.empty() && out.back().k == 'i' ? out.back().in->text : *S_empty; }

/** Mark registers as holding something. Fails if they already do. */
void FnGen::claim(Loc l, Slot* s, const char* why) {
    for (Loc r : regs_of(l))
        if (auto h = bound.get(r)) no(cat("register ", r, " is already holding ", h->name()));
    for (Loc r : regs_of(l)) bound.set(r, s, why);
}

FnGen::Hold FnGen::tmp(const vector<Loc>& prefs) {
    for (Loc p : prefs)
        if (free(p)) {
            claim(p, nullptr, TEMPORARY);
            return {this, p, mask_of(p)};
        }
    string all;
    for (Loc p : prefs) all += (all.empty() ? "" : ", ") + nm(p);
    no(string("no register left for ") + TEMPORARY + " (tried " + all + ")");
}

FnGen::Hold FnGen::tmp8() {
    vector<Loc> p = {::C, B, E, D, L, H, IXL, IXH};
    if (C.iy_free) p.insert(p.end(), {IYL, IYH});
    if (mode != Mode::ISR) p.insert(p.end(), {SC, SB, SE, SD, SL, SH});
    return tmp(p);
}

FnGen::Hold FnGen::holding(Loc l) {
    Regs mine = 0;
    for (Loc r : regs_of(l))
        if (!(bound.mask & bit(r))) {
            bound.set(r, nullptr, PARTIAL);
            mine |= bit(r);
        }
    return {this, l, mine};
}

// ---------------------------------------------------------------- names, constants, types
const Entity* FnGen::find(Sym n) const {
    for (size_t i = scopes.size(); i--;)
        for (auto& x : scopes[i])
            if (x.first == n) return &x.second;
    return nullptr;
}

/** Innermost scope first, then globals */
Entity FnGen::lookup(Sym n, int ln) const {
    if (const Entity* x = find(n)) {
        if (x->k == Entity::POISON) {
            CompileError e{line, *n};
            e.follows = true;
            throw e;
        }
        return *x;
    }
    Entity x;
    x.k = Entity::DECL;
    x.d = C.globals.get(n);
    if (x.d) return x;
    const int64_t* v = C.constant(n);
    if (!v) err("unknown name " + repr(*n), ln);
    x.k = Entity::INT;
    x.v = *v;
    return x;
}

/** The local variable that an expression consists of, or nullptr */
Slot* FnGen::local(const Node* e) const {
    if (e->k != K::Name) return nullptr;
    const Entity* x = find(e->n);
    return x && x->k == Entity::SLOT ? x->slot : nullptr;
}

/** Check that the bank holding a global is mapped here */
void FnGen::touch(const Decl* g) const {
    if (g->bank == Decl::NONE || (bank >= g->bank && bank < g->bank + g->banks) || (g->banks > 1 && bank == VARIED)) return;
    err(cat(repr(*g->n), " lives in bank ", g->bank, ", but ",
            bank == UNKNOWN ? "the bank mapped here is not known (interrupt)" : bank == VARIED ? "the number of the bank mapped here is not a constant" : cat("bank ", bank == NOBANK ? "None" : std::to_string(bank), " is mapped here"),
            "; wrap this in \"with bank ", g->bank, " { ... }\""));
}

/** A value that must be known at compile time */
int64_t FnGen::number(const Node* e, const string& what) {
    Val v = fold(e);
    if (!v) err(what + " must be known at compile time");
    return v.round();
}

/** Text of a 16-bit link-time constant */
std::optional<string> FnGen::symconst(const Node* e) {
    if (Val v = fold(e)) {
        int64_t x = v.round();
        if (x < -32768 || x > 65535) err(cat(x, " does not fit in 16 bits"));
        return fmt(x);
    }
    switch (e->k) {
        case K::Sym: return *e->n;
        case K::Str: return *C.string_label(e->s);
        case K::Ref: {
            auto s = static_(e->a, false);
            if (!s && e->a->k == K::Name && lookup(e->a->n).k == Entity::SLOT)
                err("cannot take the address of local " + repr(*e->a->n) + ": it may live in a register. Make it a global var");
            return s;
        }
        case K::Name: {
            if (isfnname(e)) return "_" + *e->n;
            const Entity* x = find(e->n);
            if (x && x->k == Entity::FIXED) return *x->text;
            if (is_arr(typeof_(e))) return static_(e);
            return {};
        }
        case K::Field: case K::Index:
            if (is_arr(typeof_(e))) return static_(e);
            return {};
        case K::Bin: {
            if (e->op != Op::ADD && e->op != Op::SUB) return {};
            Val b = fold(e->b);
            if (!b && e->op == Op::SUB) { // the distance between two fixed addresses
                auto a = symconst(e->a), c = symconst(e->b);
                if (a && c) return *a + "-(" + *c + ")";
                return {};
            }
            if (!b) return {};
            auto a = symconst(e->a);
            if (!a || !b.truth()) return a;
            return *a + text(e->op) + fmt(b);
        }
        case K::Call:
            if ((e->n == S_u16 || e->n == S_ptr) && e->args->n == 1) return symconst((*e->args)[0]);
            return {};
        default: return {};
    }
}

/** Is this the name of a function, used as a value? */
bool FnGen::isfnname(const Node* e) const {
    Decl* g = C.globals.get(e->n);
    return g && g->k == Decl::FN && !find(e->n);
}

static std::optional<string> plus(const std::optional<string>& b, int64_t o) {
    if (!b || !o) return b;
    return cat(*b, "+", o);
}

/** Label expression for something with a fixed address */
std::optional<string> FnGen::static_(const Node* e, bool check) {
    if (e->k == K::Name) {
        Entity g = lookup(e->n, e->line);
        if (g.k == Entity::SLOT) return g.slot->loc == MEM ? std::optional(*g.slot->label) : std::nullopt;
        if (g.k != Entity::DECL || g.d->k != Decl::GLOBAL) return {};
        if (check) touch(g.d);
        return g.d->label;
    }
    if (e->k == K::Index && is_arr(typeof_(e->a))) {
        Val i = fold(e->b);
        auto b = static_(e->a, check);
        if (!i || !b || layout(e->a) == Layout::SPLIT) return {};
        const Type* t = typeof_(e->a);
        if (i.num() < 0 || i.num() >= double(t->n)) err(cat("index ", i, " is outside [", t->n, "]"));
        return plus(b, i.trunc() * C.sizeof_(t->el));
    }
    if (e->k == K::Field) {
        const Type* t = typeof_(e->a);
        if (is_structptr(t)) {
            auto b = symconst(e->a);
            return b ? plus(b, C.field(t->el->name, e->n, *this).first) : b;
        }
        auto b = static_(e->a, check);
        if (!b) return b;
        if (is_struct(t)) return plus(b, C.field(t->name, e->n, *this).first);
        return e->n == S_lo ? b : *b + "+1";
    }
    // a pointer that is a constant address
    if (e->k == K::Deref && !e->post) return symconst(e->a);
    if (e->k == K::Index && is_ptr(pointed(e->a)) && fold(e->b)) {
        auto b = symconst(e->a);
        int64_t o = fold(e->b).trunc() * C.sizeof_(typeof_(e));
        if (!b || !o) return b;
        return *b + signed_(o);
    }
    return {};
}

/** How a table is stored */
Layout FnGen::layout(const Node* e) const {
    if (e->k == K::Name) {
        Entity g = lookup(e->n);
        if (g.k == Entity::DECL && g.d->k == Decl::GLOBAL) return g.d->layout;
    }
    return Layout::NO;
}

/** Type of an expression. Constants without a declared type are T_num and fit in with the other side.
 *  nullptr: a call that returns nothing. */
const Type* FnGen::typeof_(const Node* e) {
    K k = e->k;
    if (k == K::Num) return T_num;
    if (k == K::Name) {
        const Entity* x = find(e->n);
        if (x && x->k != Entity::SLOT && x->ty) return x->ty;
    }
    if (k == K::Call) {
        if (e->n == S_u8) return T_u8;
        if (e->n == S_i8) return T_i8;
        if (e->n == S_u16) return T_u16;
        if (e->n == S_i16) return T_i16;
    }
    if (k != K::Bin && k != K::Un && fold(e)) return T_num;
    switch (k) {
        case K::Name: {
            Entity g = lookup(e->n, e->line);
            if (g.k == Entity::SLOT) return g.slot->ty;
            if (g.k == Entity::DECL && g.d->k == Decl::GLOBAL) return g.d->ty;
            if (g.k == Entity::DECL && g.d->k == Decl::FN) return t_ptr(C.signature(g.d));
            err(repr(*e->n) + " is not a value");
        }
        case K::Sym: return e->ty;
        case K::Str: return T_u8ptr;
        case K::Ref: {
            const Type* t = typeof_(e->a);
            if (!t) err("this call returns nothing");
            return t_ptr(is_arr(t) ? t->el : t);
        }
        case K::Deref: case K::Index: {
            const Type* t = pointed(e->a);
            if (is_ptr(t) || is_arr(t)) return t->el;
            err(k == K::Deref ? "* needs a pointer, this is " + tname(t) : "cannot index " + tname(t));
        }
        case K::Field: {
            if (C.banked(e, const_cast<FnGen*>(this))) return T_num;
            const Type* t = typeof_(e->a);
            if (is_structptr(t)) return C.field(t->el->name, e->n, *this).second;
            if (is_struct(t)) return C.field(t->name, e->n, *this).second;
            if (is16(t) && (e->n == S_lo || e->n == S_hi)) return T_u8;
            err(tname(t) + " has no field " + repr(*e->n));
        }
        case K::Un: {
            if (e->op == Op::NOT) return T_u8;
            const Type* t = typeof_(e->a);
            return e->op == Op::SUB && is8(t) ? T_i8 : t;
        }
        case K::Bin: {
            if (is_cmp(e->op) || is_logic(e->op)) return fold(e) ? T_num : T_u8;
            const Type *a = typeof_(e->a), *b = typeof_(e->b);
            if (!a || !b) err("this call returns nothing");
            if (is_struct(a) || is_struct(b)) err("structs cannot be used in arithmetic");
            if (e->op == Op::SHL || e->op == Op::SHR) return a;
            if (is_arr(a)) a = t_ptr(a->el);
            if (is_ptr(a)) return is_ptr(b) ? T_u16 : a;
            if (is_ptr(b)) return b;
            if (a == T_num && b == T_num) return T_num;
            if (a == T_num || b == T_num) {
                const Type* o = a == T_num ? b : a;
                Val c = fold(a == T_num ? e->a : e->b);
                return is16(o) || ((is_bitop(e->op) ? -256 : -128) <= c.num() && c.num() <= 255) ? o : T_u16;
            }
            return is16(a) ? a : is16(b) ? b : a;
        }
        case K::Call: {
            if (e->a) {
                const Type* t = typeof_(e->a);
                if (!is_fn(t)) err("this is " + tname(t) + ", not a function");
                return t->el->ret;
            }
            Sym f = e->n;
            if (f == S_in || f == S_key || f == S_high || f == S_low || f == S_abs || f == S_distance) return T_u8;
            if (f == S_word || f == S_pop) return T_u16;
            if (f == S_ptr || f == S_scr || f == S_cell || f == S_attr || f == S_back_scr || f == S_back_cell || f == S_back_attr) return T_u8ptr;
            Decl* g = C.globals.get(f);
            if (!g || g->k != Decl::FN) err("unknown function " + repr(*f), e->line);
            return g->ret;
        }
        default: err(string("cannot use ") + KIND[int(k)] + " here");
    }
}

/** Is this constant made from an address? */
bool FnGen::is_address(const Node* e) const {
    if (e->k == K::Call) return e->n == S_scr || e->n == S_cell || e->n == S_attr || e->n == S_ptr;
    if (e->k == K::Bin) return ((e->op == Op::ADD || e->op == Op::SUB) && is_address(e->a)) || (e->op == Op::ADD && is_address(e->b));
    if (e->k != K::Name) return false;
    if (const Entity* x = find(e->n)) return x->k == Entity::INT && x->address;
    Decl* g = C.globals.get(e->n);
    return g && g->k == Decl::CONST && is_address(g->e);
}

/** Type of something about to be used as a pointer.
 *  A constant address like scr(3, 5) is a plain number everywhere else, and a u8* here. */
const Type* FnGen::pointed(const Node* e) {
    const Type* t = typeof_(e);
    return t == T_num && is_address(e) ? T_u8ptr : t;
}

/** Bring the constants in a + 2 + 3 together: a + 5. The same for -, *, &, | and ^. */
Node* FnGen::join(Node* e) {
    if (e->k != K::Bin || !(is_comm(e->op) || e->op == Op::SUB || e->op == Op::MUL)) return e;
    struct Parts {
        Node* rest;
        int64_t c;
    };
    auto split = [&](Node* e) -> std::optional<Parts> { // the rest and the constant, with a subtracted constant turned negative
        Val v = fold(e->b);
        if (v && v.whole()) return Parts{e->a, e->op == Op::SUB ? -v.trunc() : v.trunc()};
        v = fold(e->a);
        if (v && v.whole() && e->op != Op::SUB) return Parts{e->b, v.trunc()};
        return {};
    };
    auto group = [](Op o) { return o == Op::SUB ? Op::ADD : o; };
    auto outer = split(e);
    if (!outer) return e;
    Node* inner = join(outer->rest);
    if (inner->k != K::Bin || group(inner->op) != group(e->op)) return e;
    auto in = split(inner);
    if (!in) return e;
    const Type* t = typeof_(e);
    // where the width changes on the way, so does the result
    if (!eq(typeof_(inner), typeof_(in->rest)) || !eq(typeof_(in->rest), t) || !(is8(t) || is16(t))) return e;
    int64_t c = in->c, d = outer->c, all = is8(t) ? 255 : 65535;
    Op op = group(e->op);
    int64_t v = (op == Op::ADD ? c + d : op == Op::MUL ? c * d : op == Op::AND ? c & d : op == Op::OR ? c | d : c ^ d) & all;
    if (op == Op::ADD) {
        if (!v) return in->rest;
        if (v > all / 2) op = Op::SUB, v = all + 1 - v;
    }
    return bin(e->line, op, in->rest, num(e->line, v));
}

// ---------------------------------------------------------------- operands
/** The register that holds this 8-bit value, if one does */
Loc FnGen::reg8_of(const Node* e) {
    if (e->k == K::Name) {
        Entity s = lookup(e->n, e->line);
        if (s.k == Entity::SLOT && s.slot->loc != MEM && is8(s.slot->ty)) return s.slot->loc;
    }
    if (e->k == K::Field && (e->n == S_lo || e->n == S_hi) && e->a->k == K::Name) {
        Entity s = lookup(e->a->n, e->line);
        if (s.k == Entity::SLOT && is_pair(s.slot->loc) && !is_structptr(s.slot->ty)) return e->n == S_lo ? lo_of(s.slot->loc) : hi_of(s.slot->loc);
    }
    if (e->k == K::Call && (e->n == S_u8 || e->n == S_i8) && e->args->n == 1) {
        Node* a = (*e->args)[0];
        const Type* t = typeof_(a);
        if (is8(t)) return reg8_of(a);
        if (is16(t)) return reg8_of(field(e->line, a, S_lo));
    }
    return NOLOC;
}

/** The register pair that holds this 16-bit value, if one does */
Loc FnGen::pair_of(const Node* e) {
    if (e->k == K::Call && (e->n == S_u16 || e->n == S_i16 || e->n == S_ptr) && e->args->n == 1 && is16(typeof_((*e->args)[0]))) e = (*e->args)[0];
    if (e->k == K::Name) {
        Entity s = lookup(e->n, e->line);
        if (s.k == Entity::SLOT && (is_pair(s.slot->loc) || is_idx(s.slot->loc))) return s.slot->loc;
    }
    return NOLOC;
}

/** Take something with an address apart: a pointer, a constant offset, and whether the pointer steps on */
std::optional<FnGen::PtrOff> FnGen::ptr_off(const Node* e) {
    if (e->k == K::Deref) return PtrOff{e->a, 0, e->post};
    if (e->k == K::Field) {
        const Type* t = typeof_(e->a);
        if (is_structptr(t)) return PtrOff{e->a, C.field(t->el->name, e->n, *this).first, false};
        auto r = ptr_off(e->a);
        if (!r || r->post) return {};
        r->off += is_struct(t) ? C.field(t->name, e->n, *this).first : e->n == S_hi;
        return r;
    }
    if (e->k == K::Index) {
        Val i = fold(e->b);
        if (!i) return {};
        const Type* t = pointed(e->a);
        if (is_ptr(t)) return PtrOff{e->a, i.trunc() * C.sizeof_(t->el), false};
        auto r = ptr_off(e->a);
        if (r) r->off += i.trunc() * C.sizeof_(t->el), r->post = false;
        return r;
    }
    return {};
}

/** Operand that needs no address computation. Emits nothing. */
std::optional<Mem> FnGen::trivial(const Node* e) {
    if (auto s = static_(e)) return Mem{"(" + *s + ")"};
    auto r = ptr_off(e);
    if (!r) return {};
    Loc p = pair_of(r->p);
    if (p == NOLOC) return {};
    if (is_idx(p)) {
        if (r->post || r->off < -128 || r->off > 126) return {};
        return Mem{cat("(", p, signed_(r->off), ")"), {}, p, false, r->off};
    }
    if (r->off) return {};
    int64_t n = r->post ? C.sizeof_(typeof_(e)) : 0;
    return Mem{cat("(", p, ")"), vector<string>(n, "inc " + nm(p)), p};
}

/** The memory operand of something with an address, which is computed if necessary */
FnGen::Resolved FnGen::mem(Node* e, const vector<Loc>& prefs) {
    if (auto m = trivial(e)) return {*m, {}};
    if (e->k == K::Deref && e->post) {
        if (e->a->k != K::Name) err("p++ inside * needs a plain variable");
        auto l = static_(e->a);
        Hold p = tmp16(prefs);
        gen16(e->a, p);
        Mem m{cat("(", p.l, ")"), vector<string>(C.sizeof_(typeof_(e)), "inc " + nm(p)), p, true};
        m.post.push_back(cat("ld (", l ? *l : "None", "),", p.l));
        return {m, std::move(p)};
    }
    Hold p = tmp16(prefs);
    addr(e, p);
    return {Mem{cat("(", p.l, ")"), {}, p, true}, std::move(p)};
}

/** dst += constant */
void FnGen::addk(Loc dst, int64_t k) {
    k = int16_t(k & 0xffff);
    if (!k) return;
    if (std::abs(k) <= (is_idx(dst) ? 2 : 4)) return times(int(std::abs(k)), (k > 0 ? "inc " : "dec ") + nm(dst));
    if (!is_idx(dst) && !(k & 255)) return em(cat("ld a,", hi_of(dst)), "add a," + fmt(k >> 8 & 255), cat("ld ", hi_of(dst), ",a"));
    if (!is_idx(dst) && k > 0 && k < 256 && !(C.machine->z80n && is_main16(dst)) && (dst != HL || !(free(DE) || free(BC)))) {
        string l = lab();
        em(cat("ld a,", lo_of(dst)), "add a," + fmt(k), cat("ld ", lo_of(dst), ",a"), "jr nc," + l);
        emit("inc " + nm(hi_of(dst)));
        return meet(l);
    }
    addk(dst, fmt(k & 0xFFFF));
}

/** dst += constant, given as text */
void FnGen::addk(Loc dst, const string& k) {
    if (C.machine->z80n && is_main16(dst)) return emit(cat("add ", dst, ",", k));
    if (dst == HL || is_idx(dst)) {
        for (Loc t : {DE, BC})
            if (free(t)) {
                Hold h = holding(t);
                return em(cat("ld ", t, ",", k), cat("add ", dst, ",", t));
            }
        if (is_idx(dst)) {
            for (Loc t : {SDE, SBC}) // the shadow set can hold the constant
                if (free(t) && mode != Mode::ISR) return em(cat("ld ", t, ",", k), cat("add ", dst, ",", t));
            no(nm(dst) + " arithmetic needs de or bc");
        }
    }
    Loc lo = lo_of(dst), hi = hi_of(dst);
    em(cat("ld a,", lo), "add a,low(" + k + ")", cat("ld ", lo, ",a"), cat("ld a,", hi), "adc a,high(" + k + ")", cat("ld ", hi, ",a"));
}

Node* FnGen::scaled(Node* i, int64_t s, int ln) { return s == 1 ? i : bin(ln, Op::MUL, i, num(ln, s)); }

/** Address of e into dst, which the caller has claimed */
void FnGen::addr(Node* e, Loc dst) {
    if (auto s = static_(e)) return emit(cat("ld ", dst, ",", *s));
    if (e->k == K::Deref) return gen16s(e->a, dst);
    if (e->k == K::Field) {
        if (auto r = ptr_off(e)) {
            gen16s(r->p, dst);
            return addk(dst, r->off);
        }
        const Type* t = typeof_(e->a);
        addr(e->a, dst);
        return addk(dst, is_struct(t) ? C.field(t->name, e->n, *this).first : int64_t(e->n == S_hi));
    }
    if (e->k == K::Index) {
        const Type* t = pointed(e->a);
        int64_t s = C.sizeof_(t->el);
        int ln = e->line;
        const Type* it = typeof_(e->b);
        if (is_i8(it)) err("index must be unsigned");
        Node* i = e->b;
        if (is16(it) && i->k == K::Bin && i->op == Op::AND)
            for (Node* q : {i->a, i->b}) {
                Val k = fold(q);
                if (k && k.num() >= 0 && k.num() <= 255) { // a masked index fits in a byte
                    i = ::call(ln, S_u8, {i});
                    it = T_u8;
                    break;
                }
            }
        Node *wide = ::call(ln, S_u16, {i}), *base = e->a;
        if (is_arr(t)) {
            if (layout(e->a) == Layout::SPLIT) err("split tables can only be read as whole words");
            auto b = static_(e->a);
            if (b && !is_idx(dst)) {
                Loc lo = lo_of(dst), hi = hi_of(dst);
                if (is8(it) && s == 1 && layout(e->a) == Layout::ALIGN) {
                    gen8_to(i, lo);
                    return emit(cat("ld ", hi, ",high(", *b, ")"));
                }
                if (is8(it) && t->n * s <= 256) {
                    gen8(scaled(i, s, ln));
                    Entity g;
                    if (e->a->k == K::Name) g = lookup(e->a->n);
                    if (C.in_one_page(g.d, t->n * s)) return em("add a,low(" + *b + ")", cat("ld ", lo, ",a"), cat("ld ", hi, ",high(", *b, ")"));
                    if (C.machine->z80n && is_main16(dst)) return em(cat("ld ", dst, ",", *b), cat("add ", dst, ",a"));
                    return em("add a,low(" + *b + ")", cat("ld ", lo, ",a"), "adc a,high(" + *b + ")", cat("sub ", lo), cat("ld ", hi, ",a"));
                }
                gen16s(scaled(wide, s, ln), dst);
                return addk(dst, *b);
            }
            if (!b) {
                addr(e->a, dst);
                Hold h = holding(dst);
                return add16(dst, scaled(s > 1 ? wide : i, s, ln));
            }
            base = mk(K::Sym, ln);
            base->n = sym(*b);
            base->ty = T_u16;
        }
        return gen16s(bin(ln, Op::ADD, base, scaled(s > 1 ? wide : i, s, ln)), dst);
    }
    if (e->k == K::Name && lookup(e->n).k == Entity::SLOT) no(*e->n + " has to be somewhere its bytes can be reached");
    err("this is not something with an address");
}

// ---------------------------------------------------------------- 8-bit expressions, into A
/** Text of an 8-bit constant, checked for range */
string FnGen::imm8(const Val& v) const {
    int64_t x = v.round();
    if (x < -128 || x > 255) err(cat(x, " does not fit in 8 bits"));
    return fmt(x & 255);
}

/** e as a direct operand of 8-bit arithmetic. Emits nothing. */
std::optional<Operand> FnGen::operand8(const Node* e) {
    if (Val v = fold(e)) return Operand{imm8(v)};
    Loc r = reg8_of(e);
    if (r != NOLOC) return Operand{nm(r)};
    if (e->k == K::Call && (e->n == S_high || e->n == S_low) && e->args->n == 1) {
        auto s = symconst((*e->args)[0]);
        if (!s) err(*e->n + "() needs a fixed address; use .hi and .lo on variables");
        return Operand{*e->n + "(" + *s + ")"};
    }
    if (e->k == K::Call && (e->n == S_u8 || e->n == S_i8) && e->args->n == 1 && is8(typeof_((*e->args)[0]))) return operand8((*e->args)[0]);
    if ((e->k == K::Deref || e->k == K::Field || e->k == K::Index) && is8(typeof_(e))) {
        auto m = trivial(e);
        if (m && m->alu()) return Operand{m->op, m->post};
    }
    return {};
}

/** Can evaluating e change something? If so, the order of evaluation matters. */
bool FnGen::effects(const Node* e) const {
    if (e->k == K::Call && !(e->n == S_u8 || e->n == S_i8 || e->n == S_u16 || e->n == S_i16 || e->n == S_word || e->n == S_ptr || e->n == S_high ||
                             e->n == S_low || e->n == S_abs || e->n == S_distance))
        return true;
    if (e->k == K::Deref && e->post) return true;
    for (const Node* x : {e->a, e->b, e->c, e->d, e->e, e->f})
        if (x && effects(x)) return true;
    if (e->k == K::Call)
        for (const Node* x : *e->args)
            if (effects(x)) return true;
    return false;
}

/** Can one ld move between these operands? Halves of ix and iy exclude h, l and memory; shadows exclude main ones. */
bool FnGen::meets(const string& a, const string& b) {
    auto half = [](const string& x) { return x == "ixl" || x == "ixh" || x == "iyl" || x == "iyh"; };
    auto one = [&](const string& x, const string& y) {
        if (half(x) && (y == "h" || y == "l" || y[0] == '(' || (half(y) && y[1] != x[1]))) return false;
        return !(x.find('\'') != x.npos && ((y.size() == 1 && strchr("bcdehl", y[0])) || y == "(hl)"));
    };
    return one(a, b) && one(b, a);
}

void FnGen::gen8_to(Node* e, Loc r) {
    if (auto o = operand8(e)) {
        if (o->op != nm(r)) {
            if (meets(nm(r), o->op)) emit(cat("ld ", r, ",", o->op));
            else em("ld a," + o->op, cat("ld ", r, ",a"));
        }
        return em(o->post);
    }
    gen8(e);
    emit(cat("ld ", r, ",a"));
}

void FnGen::gen8(Node* e) {
    if (Val v = fold(e)) {
        string s = imm8(v);
        return emit(s == "0" ? "xor a" : "ld a," + s);
    }
    e = join(e);
    const Type* t = typeof_(e);
    if (!is8(t)) err(t ? "need an 8-bit value here, this is " + tname(t) + "; use .lo, .hi or u8(...)" : "this call returns nothing");
    if (auto o = operand8(e)) {
        emit("ld a," + o->op);
        return em(o->post);
    }
    switch (e->k) {
        case K::Name: case K::Deref: case K::Index: case K::Field: {
            if (e->k == K::Field && (e->n == S_lo || e->n == S_hi) && is16(typeof_(e->a)) && !trivial(e) && !ptr_off(e)) {
                Hold p = tmp16();
                gen16(e->a, p);
                return emit(cat("ld a,", e->n == S_lo ? lo_of(p) : hi_of(p)));
            }
            auto m = mem(e);
            emit("ld a," + m->op);
            return em(m->post);
        }
        case K::Un:
            if (e->op == Op::NOT) return boolean(e);
            gen8(e->a);
            return emit(e->op == Op::SUB ? "neg" : "cpl");
        case K::Call: return call8(e);
        case K::Bin: return is_cmp(e->op) || is_logic(e->op) ? boolean(e) : bin8(e);
        default: err(string("cannot evaluate ") + KIND[int(e->k)]);
    }
}

/** Evaluate a condition to 0 or 1 */
void FnGen::boolean(Node* e) {
    string end = lab(), f = lab();
    cond(e, f, false);
    gap();
    em("ld a,1", "jr " + end);
    meet(f);
    emit("xor a");
    place(end);
}

static string by_variable(Op op) {
    return op == Op::MUL ? "* by a variable would hide a loop; call mul(a, b)" : text(op) + " needs a constant power of two";
}

void FnGen::bin8(Node* e) {
    Op op = e->op;
    Node *a = e->a, *b = e->b;
    Val kb = fold(b);
    if (is_comm(op) && fold(a)) {
        std::swap(a, b);
        kb = fold(b);
    }
    if (op == Op::SHL || op == Op::SHR) {
        if (!kb) err("shift count must be a constant (use a table for variable shifts)");
        gen8(a);
        return shift8(op, int(kb.trunc()), is_i8(typeof_(a)));
    }
    if (op == Op::MUL || op == Op::DIV || op == Op::MOD) {
        if (op == Op::MUL && !kb && fold(a)) {
            std::swap(a, b);
            kb = fold(b);
        }
        if (!kb) err(by_variable(op));
        int64_t k = kb.trunc();
        if (op == Op::MUL) {
            gen8(a);
            return mul8(int(k & 255));
        }
        if (!power(k)) err(cat(text(op), " needs a power of two, ", k, " is not"));
        if (is_i8(typeof_(a))) err(text(op) + " works on unsigned values only");
        gen8(a);
        if (op == Op::DIV) return shift8(Op::SHR, log2_(k), false);
        if (k < 256) emit("and " + fmt(k - 1));
        return;
    }
    string alu = alu_op(op);
    if (kb) {
        gen8(a);
        int64_t k = kb.round();
        if (is_bitop(op) && k >= -256 && k < 0) k &= 255; // ~FLAG
        if ((op == Op::ADD || op == Op::SUB) && (k == 1 || k == -1)) emit((k == 1) == (op == Op::ADD) ? "inc a" : "dec a");
        else if (!(k == 0 && op != Op::AND)) emit(alu + imm8(Val::of(k)));
        return;
    }
    if (auto o = operand8(b)) {
        gen8(a);
        emit(alu + o->op);
        return em(o->post);
    }
    if (free(HL) && is8(typeof_(b))) {
        auto s = static_(b);
        if (s && !effects(a)) {
            gen8(a);
            return em("ld hl," + *s, alu + "(hl)");
        }
    }
    if (is_comm(op) && !effects(b))
        if (auto o = operand8(a)) {
            gen8(b);
            emit(alu + o->op);
            return em(o->post);
        }
    if (effects(b) || effects(a)) { // keep the order of the source
        gen8(a);
        Hold t = tmp8();
        emit(cat("ld ", t.l, ",a"));
        gen8(b);
        if (is_comm(op)) emit(alu + nm(t));
        else em("neg", "add a," + nm(t));
        return;
    }
    if (!trivial(b) && (b->k == K::Deref || b->k == K::Index || b->k == K::Field) && free(HL)) {
        auto m = mem(b, {HL});
        gen8(a);
        emit(alu + m->op);
        return em(m->post);
    }
    gen8(b);
    Hold t = tmp8();
    emit(cat("ld ", t.l, ",a"));
    gen8(a);
    emit(alu + nm(t));
}

/** Shift A by a constant, with rotates and a mask where that is faster */
void FnGen::shift8(Op op, int n, bool is_signed) {
    if (n < 0) err("negative shift");
    if (n == 0) return;
    if (n == 4 && !is_signed && C.machine->z80n) return em("swapnib", op == Op::SHL ? "and $F0" : "and $0F");
    if (op == Op::SHL) {
        if (n > 7) emit("xor a");
        else if (n <= 5) times(n, "add a,a");
        else {
            times(8 - n, "rrca");
            emit("and " + fmt(255 << n & 255));
        }
    } else if (is_signed) times(std::min(n, 7), "sra a");
    else if (n > 7) emit("xor a");
    else if (n == 1) emit("srl a");
    else {
        if (n <= 4) times(n, "rrca");
        else times(8 - n, "rlca");
        emit("and " + fmt(255 >> n));
    }
}

/** Multiply A by a constant with shifts and adds */
void FnGen::mul8(int k) {
    if (!k) return emit("xor a");
    if (power(k)) return shift8(Op::SHL, log2_(k), false);
    int steps = 1 + log2_(k); // of 4T
    for (int b = log2_(k); b--;) steps += k >> b & 1;
    if (C.machine->z80n && steps > 5 && free(DE)) return em("ld e,a", "ld d," + fmt(k), "mul d,e", "ld a,e");
    Hold t = tmp8();
    emit(cat("ld ", t.l, ",a"));
    for (int b = log2_(k); b--;) {
        emit("add a,a");
        if (k >> b & 1) emit(cat("add a,", t.l));
    }
}

/** Does a text begin with one of these? */
static bool begins(const string& s, std::initializer_list<const char*> with) {
    return std::any_of(with.begin(), with.end(), [&](const char* w) { return starts(s, w); });
}

/** Built-in functions and calls with an 8-bit result */
void FnGen::call8(Node* e) {
    Sym f = e->n;
    List& args = *e->args;
    if (f == S_u8 || f == S_i8) {
        if (is8(typeof_(args[0]))) return gen8(args[0]);
        K k = args[0]->k;
        if (k == K::Name || k == K::Deref || k == K::Index || k == K::Field) return gen8(field(e->line, args[0], S_lo));
        return lowbyte(args[0]);
    }
    if (f == S_key) return boolean(e);
    if (f == S_distance) {
        for (Node* a : args)
            if (const Type* t = typeof_(a); !is_u8(t) && t != T_num) err("distance() works on two u8 values");
        Node *a = args[0], *b = args[1];
        if (fold(a)) std::swap(a, b);
        if (Val v = fold(b)) {
            gen8(a);
            emit("sub " + imm8(v));
        } else {
            bin8(bin(e->line, Op::SUB, a, b));
            if (!starts(last(), "sub ")) no("distance: the subtraction is not last");
        }
        string l = lab();
        em("jr nc," + l, "neg");
        return place(l);
    }
    if (f == S_abs) {
        if (!is_i8(typeof_(args[0]))) err("abs() of a value that is not a constant needs an i8");
        gen8(args[0]);
        if (!begins(last(), {"and", "or", "xor", "sub", "add a,"})) emit("or a");
        string l = lab();
        em("jp p," + l, "neg");
        return place(l);
    }
    if (f == S_in) {
        if (Val p = fold(args[0])) return em("ld a," + fmt(p.trunc() >> 8), "in a,(" + fmt(p.trunc() & 255) + ")");
        Hold h = tmp16({BC});
        gen16(args[0], BC);
        return emit("in a,(c)");
    }
    call(e);
}

/** Low byte of a 16-bit expression; narrows the arithmetic to 8 bits where the carry cannot matter */
void FnGen::lowbyte(Node* e) {
    e = join(e);
    if (e->k == K::Bin && (is_comm(e->op) || e->op == Op::SUB || ((e->op == Op::MUL || e->op == Op::SHL) && fold(e->b)))) {
        auto low = [&](Node* x) {
            Val v = fold(x);
            return v ? num(e->line, v.trunc() & 255) : ::call(e->line, S_u8, {x});
        };
        auto plain = [&](Node* x) { return fold(x) || !symconst(x); };
        if (!symconst(e) && plain(e->a) && plain(e->b)) {
            if (e->op == Op::SHL && fold(e->b).trunc() > 7) return emit("xor a");
            Node* a = low(e->a);
            return gen8(bin(e->line, e->op, a, e->op != Op::SHL ? low(e->b) : e->b));
        }
    }
    Hold p = tmp16();
    gen16(e, p);
    emit(cat("ld a,", lo_of(p)));
}

// ---------------------------------------------------------------- 16-bit expressions, into a pair
/** Does e read a local that lives in one of these registers? */
bool FnGen::refs(const Node* e, Regs regs) const {
    for (Sym n : names(e).v) {
        const Entity* x = find(n);
        if (x && x->k == Entity::SLOT && regs & mask_of(x->slot->loc)) return true;
    }
    return false;
}

/** Is the only such read the leftmost operand? Then e can be computed in place. */
bool FnGen::leftmost_only(const Node* e, Regs regs) const {
    for (;;) {
        if (!refs(e, regs) || e->k == K::Name) return true;
        if (e->k != K::Bin || !(is_comm(e->op) || e->op == Op::SUB || e->op == Op::SHL || e->op == Op::SHR || e->op == Op::MUL) || refs(e->b, regs)) return false;
        e = e->a;
    }
}

/** word(*p, *p): the byte is read only once, so this can go where p is */
static bool twice(const Node* e) {
    if (e->k != K::Call || e->a || e->n != S_word || e->args->n != 2) return false;
    const Node *a = (*e->args)[0], *b = (*e->args)[1];
    auto plain = [](const Node* x) { return x->k == K::Deref && !x->post && x->a->k == K::Name; };
    return plain(a) && plain(b) && a->a->n == b->a->n;
}

/** gen16, but safe when e reads a variable living in dst */
void FnGen::gen16s(Node* e, Loc dst) {
    Regs r = mask_of(dst);
    if (e->k == K::Bin && is_comm(e->op) && refs(e->b, r) && !refs(e->a, r)) e = bin(e->line, e->op, e->b, e->a);
    if (twice(e) || leftmost_only(e, r)) return gen16(e, dst);
    Hold t = tmp16();
    gen16(e, t);
    move16(dst, t);
}

void FnGen::move16(Loc d, Loc s) {
    if (d == s) return;
    if (is_idx(d) || is_idx(s) || is_shadow(d) != is_shadow(s)) {
        if (instack) no(cat("copying ", s, " to ", d, " needs the stack"));
        return em(cat("push ", s), cat("pop ", d));
    }
    em(cat("ld ", hi_of(d), ",", hi_of(s)), cat("ld ", lo_of(d), ",", lo_of(s)));
}

void FnGen::gen16(Node* e, Loc dst) {
    Hold h = holding(dst);
    gen16_(e, dst);
}

void FnGen::gen16_(Node* e, Loc dst) {
    if (auto s = symconst(e)) return emit(cat("ld ", dst, ",", *s));
    e = join(e);
    const Type* t = typeof_(e);
    K k = e->k;
    if (!t) err("this call returns nothing");
    if (is_struct(t)) err("structs are used field by field or through pointers");
    if (Loc p = pair_of(e); p != NOLOC) return move16(dst, p);
    if (is_idx(dst) || is_shadow(dst)) {
        if (k == K::Call && !e->a && e->n == S_pop) return call16(e, dst);
        // only simple things are done in place; the rest is worked out in the main registers and copied
        if (k == K::Name || k == K::Index || k == K::Field) {
            auto s = static_(e);
            if (s && layout(k == K::Index ? e->a : e) != Layout::SPLIT) return emit(cat("ld ", dst, ",(", *s, ")"));
        }
        if (dst == SHL && k == K::Bin && e->op == Op::ADD && pair_of(e->a) == dst)
            if (Loc p = pair_of(e->b); is_shadow(p) && is_pair(p)) return emit(cat("add ", dst, ",", p));
        if (k == K::Bin && (e->op == Op::ADD || e->op == Op::SUB) && pair_of(e->a) == dst) {
            if (Val v = fold(e->b)) return addk(dst, e->op == Op::ADD ? v.round() : -v.round());
            if (e->op == Op::ADD && (is_idx(dst) || is_u8(typeof_(e->b)))) return add16(dst, e->b);
        }
        Hold p = tmp16();
        gen16_(e, p);
        return move16(dst, p);
    }
    Loc lo = lo_of(dst), hi = hi_of(dst);
    if (is8(t)) {
        if (is_i8(t)) {
            gen8(e);
            return em(cat("ld ", lo, ",a"), "add a,a", "sbc a,a", cat("ld ", hi, ",a"));
        }
        gen8_to(e, lo);
        return emit(cat("ld ", hi, ",0"));
    }
    switch (k) {
        case K::Call: return call16(e, dst);
        case K::Name: case K::Deref: case K::Index: case K::Field: return is_arr(t) ? addr(e, dst) : load16(e, dst);
        case K::Ref: return addr(e->a, dst);
        case K::Un:
            gen16_(e->a, dst);
            if (e->op == Op::INV) return em(cat("ld a,", lo), "cpl", cat("ld ", lo, ",a"), cat("ld a,", hi), "cpl", cat("ld ", hi, ",a"));
            return em("xor a", cat("sub ", lo), cat("ld ", lo, ",a"), "sbc a,a", cat("sub ", hi), cat("ld ", hi, ",a"));
        case K::Bin: return bin16(e, dst);
        default: err(string("cannot evaluate ") + KIND[int(k)]);
    }
}

/** Load a word from memory */
void FnGen::load16(Node* e, Loc dst) {
    Loc lo = lo_of(dst), hi = hi_of(dst);
    if (e->k == K::Index && layout(e->a) == Layout::SPLIT) {
        auto b = static_(e->a);
        if (!is8(typeof_(e->b)) && !fold(e->b)) err("split table index must be 8-bit");
        auto rd = [&](Loc p) {
            gen8_to(e->b, lo_of(p));
            emit(cat("ld ", hi_of(p), ",high(", *b, ")"));
        };
        if (dst == HL) {
            rd(HL);
            em("ld a,(hl)", "inc h", "ld h,(hl)", "ld l,a");
        } else if (free(HL)) {
            Hold h = tmp16({HL});
            rd(HL);
            em(cat("ld ", lo, ",(hl)"), "inc h", cat("ld ", hi, ",(hl)"));
        } else {
            Hold t = tmp8();
            rd(dst);
            em(cat("ld a,(", dst, ")"), cat("ld ", t.l, ",a"), cat("inc ", hi), cat("ld a,(", dst, ")"), cat("ld ", hi, ",a"), cat("ld ", lo, ",", t.l));
        }
        return;
    }
    auto m = trivial(e);
    if (m && m->abs()) return emit(cat("ld ", dst, ",", m->op));
    if (m && is_idx(m->pair)) return em(cat("ld ", lo, ",(", m->pair, signed_(m->off), ")"), cat("ld ", hi, ",(", m->pair, signed_(m->off + 1), ")"));
    if (!m && dst == HL && !(e->k == K::Deref && e->post)) {
        addr(e, HL);
        return em("ld a,(hl)", "inc hl", "ld h,(hl)", "ld l,a");
    }
    vector<Loc> prefs = {HL};
    for (Loc p : {DE, BC})
        if (p != dst) prefs.push_back(p);
    auto x = mem(e, prefs);
    Loc p = x->pair;
    if (p == HL && dst != HL) em(cat("ld ", lo, ",(hl)"), "inc hl", cat("ld ", hi, ",(hl)"));
    else em(cat("ld a,(", p, ")"), cat("ld ", lo, ",a"), cat("inc ", p), cat("ld a,(", p, ")"), cat("ld ", hi, ",a"));
    if (!x->post.empty()) em(vector<string>(x->post.begin() + 1, x->post.end()));
    else if (!x->tmp) emit(cat("dec ", p));
}

/** dst += b; b must not depend on dst */
void FnGen::add16(Loc dst, Node* b) {
    if (auto c = symconst(b)) {
        Val v = fold(b);
        return v ? addk(dst, v.round()) : addk(dst, *c);
    }
    const Type* t = typeof_(b);
    Loc p = pair_of(b);
    if (is_u8(t) && !is_idx(dst)) {
        Loc lo = lo_of(dst), hi = hi_of(dst);
        gen8(b);
        if (C.machine->z80n && is_main16(dst)) return emit(cat("add ", dst, ",a"));
        return em(cat("add a,", lo), cat("ld ", lo, ",a"), cat("adc a,", hi), cat("sub ", lo), cat("ld ", hi, ",a"));
    }
    if (dst == HL || is_idx(dst)) {
        if (is_main16(p)) return emit(cat("add ", dst, ",", p));
        Hold q = tmp16({DE, BC});
        gen16(b, q);
        return emit(cat("add ", dst, ",", q.l));
    }
    Loc lo = lo_of(dst), hi = hi_of(dst);
    auto go = [&](Loc p) { em(cat("ld a,", lo), cat("add a,", lo_of(p)), cat("ld ", lo, ",a"), cat("ld a,", hi), cat("adc a,", hi_of(p)), cat("ld ", hi, ",a")); };
    if (is_main16(p)) return go(p);
    Hold q = tmp16();
    gen16(b, q);
    go(q);
}

void FnGen::bin16(Node* e, Loc dst) {
    Op op = e->op;
    Node *a = e->a, *b = e->b;
    Loc lo = lo_of(dst), hi = hi_of(dst);
    auto ka = symconst(a);
    Val kb = fold(b);
    if (is_comm(op) && ka && !symconst(b)) {
        std::swap(a, b);
        kb = fold(b);
    } else if (op == Op::ADD && is8(typeof_(a)) && !is8(typeof_(b)) && !symconst(b) && !effects(a) && !effects(b)) {
        std::swap(a, b);
        kb = {};
    }
    auto light = [&](Node* x) { return x->k == K::Name || ((x->k == K::Field || x->k == K::Index) && static_(x)); };
    if (is_comm(op) && light(a) && !light(b) && !kb && is16(typeof_(b)) && !effects(b) && !refs(a, mask_of(dst))) std::swap(a, b); // heavier side first
    if (op == Op::SHL || op == Op::SHR) {
        if (!kb) err("shift count must be a constant");
        gen16_(a, dst);
        return shift16(dst, op, int(kb.trunc()), is_i16(typeof_(a)));
    }
    if (op == Op::MUL || op == Op::DIV || op == Op::MOD) {
        if (op == Op::MUL && !kb && fold(a)) {
            std::swap(a, b);
            kb = fold(b);
        }
        if (!kb) err(by_variable(op));
        int64_t k = kb.trunc();
        if (op == Op::MUL) {
            Node* byte = a->k == K::Call && !a->a && a->n == S_u16 && a->args->n == 1 && is_u8(typeof_((*a->args)[0])) ? (*a->args)[0] : is_u8(typeof_(a)) ? a : nullptr;
            if (C.machine->z80n && byte && k > 2 && k < 256 && k != 4 && (dst == DE || free(DE))) {
                gen8_to(byte, E);
                em("ld d," + fmt(k), "mul d,e");
                if (dst == HL) emit("ex de,hl");
                else if (dst != DE) move16(dst, DE);
                return;
            }
            gen16_(a, dst);
            return mul16(dst, int(k & 0xFFFF));
        }
        if (!power(k)) err(cat(text(op), " needs a power of two, ", k, " is not"));
        gen16_(a, dst);
        if (op == Op::DIV) return shift16(dst, Op::SHR, log2_(k), false);
        return logic16(Op::AND, dst, int(k - 1));
    }
    if (op == Op::ADD) {
        if (refs(b, mask_of(dst))) no("operand lives in the destination");
        gen16_(a, dst);
        return add16(dst, b);
    }
    if (op == Op::SUB) {
        auto c = symconst(b);
        gen16_(a, dst);
        if (kb) return addk(dst, -kb.round());
        if (c) return addk(dst, "65536-(" + *c + ")");
        const Type* t = typeof_(b);
        Loc p = pair_of(b);
        if (is_u8(t)) {
            gen8(b);
            emit("neg");
            string l = lab();
            // dst + (256 - b) - 256, with b == 0 handled by the carry
            em("jr z," + l, cat("dec ", hi), cat("add a,", lo), cat("ld ", lo, ",a"));
            string l2 = lab();
            em("jr nc," + l2, cat("inc ", hi));
            meet(l2);
            return meet(l);
        }
        auto go = [&](Loc p) {
            if (dst == HL) em("or a", cat("sbc hl,", p));
            else em(cat("ld a,", lo), cat("sub ", lo_of(p)), cat("ld ", lo, ",a"), cat("ld a,", hi), cat("sbc a,", hi_of(p)), cat("ld ", hi, ",a"));
        };
        if (is_main16(p)) return go(p);
        Hold q = tmp16({DE, BC, HL});
        gen16(b, q);
        return go(q);
    }
    if (kb) {
        gen16_(a, dst);
        return logic16(op, dst, int(kb.trunc() & 0xFFFF));
    }
    gen16_(a, dst);
    string alu = alu_op(op);
    if (is8(typeof_(b))) {
        gen8(b);
        em(alu + nm(lo), cat("ld ", lo, ",a"));
        if (op == Op::AND) emit(cat("ld ", hi, ",0"));
        return;
    }
    auto go = [&](Loc p) { em(cat("ld a,", lo), alu + nm(lo_of(p)), cat("ld ", lo, ",a"), cat("ld a,", hi), alu + nm(hi_of(p)), cat("ld ", hi, ",a")); };
    Loc p = pair_of(b);
    if (is_main16(p)) return go(p);
    Hold q = tmp16();
    gen16(b, q);
    go(q);
}

/** AND, OR or XOR dst with a constant, skipping bytes that do not change */
void FnGen::logic16(Op op, Loc dst, int k) {
    for (auto [r, v] : {std::pair{lo_of(dst), k & 255}, {hi_of(dst), k >> 8}}) {
        if (op == Op::AND && v == 0) emit(cat("ld ", r, ",0"));
        else if (v != (op == Op::AND ? 255 : 0)) em(cat("ld a,", r), alu_op(op) + fmt(v), cat("ld ", r, ",a"));
    }
}

void FnGen::shift16(Loc dst, Op op, int n, bool is_signed) {
    Loc lo = lo_of(dst), hi = hi_of(dst);
    if (n >= 16 && !is_signed) return emit(cat("ld ", dst, ",0"));
    if (C.machine->z80n && free(B) && (n < 8 || is_signed) && (dst == DE || (dst == HL && n > (op == Op::SHL ? 2 : 1)))) { // B places at once
        if (dst == HL) emit("ex de,hl");
        em("ld b," + fmt(std::min(n, 15)), op == Op::SHL ? "bsla de,b" : is_signed ? "bsra de,b" : "bsrl de,b");
        if (dst == HL) emit("ex de,hl");
        return;
    }
    if (op == Op::SHR && is_signed) {
        for (int i = std::min(n, 15); i-- > 0;) em(cat("sra ", hi), cat("rr ", lo));
        return;
    }
    Loc to = op == Op::SHL ? hi : lo, from = op == Op::SHL ? lo : hi;
    if (n >= 8) {
        em(cat("ld ", to, ",", from), cat("ld ", from, ",0"));
        if (n > 8) {
            emit(cat("ld a,", to));
            shift8(op, n - 8, false);
            emit(cat("ld ", to, ",a"));
        }
        return;
    }
    while (n-- > 0)
        if (op == Op::SHR) em(cat("srl ", hi), cat("rr ", lo));
        else if (dst == HL) emit("add hl,hl");
        else em(cat("sla ", lo), cat("rl ", hi));
}

void FnGen::mul16(Loc dst, int k) {
    if (!k) return emit(cat("ld ", dst, ",0"));
    if (power(k)) return shift16(dst, Op::SHL, log2_(k), false);
    vector<Loc> prefs;
    for (Loc p : {DE, BC, HL})
        if (p != dst) prefs.push_back(p);
    Hold t = tmp16(prefs);
    move16(t, dst);
    Loc lo = lo_of(dst), hi = hi_of(dst);
    for (int b = log2_(k); b--;) {
        shift16(dst, Op::SHL, 1, false);
        if (!(k >> b & 1)) continue;
        if (dst == HL) emit(cat("add hl,", t.l));
        else em(cat("ld a,", lo), cat("add a,", lo_of(t)), cat("ld ", lo, ",a"), cat("ld a,", hi), cat("adc a,", hi_of(t)), cat("ld ", hi, ",a"));
    }
}

/** Built-in functions and calls with a 16-bit result */
void FnGen::call16(Node* e, Loc dst) {
    Sym f = e->n;
    List& args = *e->args;
    Loc lo = lo_of(dst), hi = hi_of(dst);
    if (f == S_u16 || f == S_i16 || f == S_ptr) return gen16_(args[0], dst);
    if (f == S_pop) {
        if (!instack) err("pop() only works inside a stack block");
        return emit(cat("pop ", dst));
    }
    if (f == S_word) {
        if (twice(e)) {
            gen8_to(args[0], hi);
            return emit(cat("ld ", lo, ",", hi));
        }
        if (refs(args[1], bit(hi))) no("operand lives in the destination");
        gen8_to(args[0], hi);
        auto o = operand8(args[1]);
        if ((o && o->op == nm(hi)) || (args[0]->k == K::Name && args[1]->k == K::Name && args[0]->n == args[1]->n)) return emit(cat("ld ", lo, ",", hi));
        return gen8_to(args[1], lo);
    }
    static const Sym S_mul = sym("mul");
    if (f == S_mul && C.machine->z80n && args.n == 2) {
        const Decl* d = C.globals.get(f);
        bool away = dst != DE && !free(DE);
        if (d && d->file->path == "prelude.bri" && !(away && (instack || refs(e, mask_of(DE)))) && !(dst == DE && refs(args[1], mask_of(DE)))) {
            for (Node* a : args) fits(a, T_u8, "mul()");
            if (away) emit("push de");
            if (effects(args[1])) {
                gen8(args[0]);
                if (instack) no("the stack is in use");
                emit("push af");
                gen8(args[1]);
                em("ld e,a", "pop af", "ld d,a");
            } else {
                gen8_to(args[0], D);
                Hold h = holding(D);
                gen8_to(args[1], E);
            }
            emit("mul d,e");
            if (dst == HL && !away) emit("ex de,hl");
            else if (dst != DE) move16(dst, DE);
            if (away) emit("pop de");
            return;
        }
    }
    bool back = f == S_back_scr || f == S_back_cell || f == S_back_attr;
    if (back || f == S_scr || f == S_cell || f == S_attr) {
        if (args.n != 2) err(*f + " takes two arguments");
        if (back && bank != 7) err(*f + "() needs the shadow screen mapped: use it inside \"with bank 7 { ... }\"");
        scraddr(back ? sym(f->substr(5)) : f, args[0], args[1], lo, hi);
        if (back) em("ld a,(back_hi)", cat("or ", hi), cat("ld ", hi, ",a"));
        return;
    }
    vector<Held> hold; // dst holds nothing yet
    for (Loc r : {hi, lo})
        if (auto h = bound.get(r)) {
            hold.push_back(*h);
            bound.remove(r);
        }
    call(e, {dst});
    for (auto& h : hold) bound.set(h.r, h.slot, h.why);
}

/** Screen, cell and attribute addresses, with constant parts folded */
void FnGen::scraddr(Sym g, Node* x, Node* y, Loc lo, Loc hi) {
    Val ky = fold(y), kx = fold(x);
    auto column = [&] {
        if (g == S_scr) gen8(bin(x->line, Op::SHR, x, num(x->line, 3)));
        else gen8(x);
    };
    if (ky) {
        int64_t v = ky.trunc(), base = g == S_scr ? scr_addr(0, v) : g == S_cell ? cell_addr(0, v) : attr_addr(0, v);
        emit(cat("ld ", hi, ",", fmt(base >> 8)));
        column();
        if (base & 255) emit("or " + fmt(base & 255));
        return emit(cat("ld ", lo, ",a"));
    }
    Loc r = reg8_of(y);
    if (r == NOLOC) {
        gen8_to(y, lo);
        r = lo;
    }
    string get = cat("ld a,", r), high = cat("ld ", hi, ",a");
    if (g == S_scr && !kx && C.machine->z80n && ((lo == L && free(DE)) || (lo == E && free(HL) && r != D && !refs(x, mask_of(DE))))) {
        emit(cat("ld d,", r)); // the processor knows how the screen is made
        gen8_to(x, E);
        emit("pixelad");
        if (lo == E) emit("ex de,hl");
        return;
    }
    if (g == S_scr) {
        em(get, "rrca", "rrca", "rrca", "and $18", "or $40", high, get, "and 7", cat("or ", hi), high, get, "and $38", "add a,a", "add a,a");
        if (kx) kx = Val::of(kx.trunc() >> 3);
    } else if (g == S_cell) em(get, "and $18", "or $40", high, get, "rrca", "rrca", "rrca", "and $E0");
    else em(get, "rrca", "rrca", "rrca", cat("ld ", lo, ",a"), "and 3", "or $58", high, cat("ld a,", lo), "and $E0");
    if (kx) {
        if (kx.truth()) emit("or " + fmt(kx));
        return emit(cat("ld ", lo, ",a"));
    }
    if (g != S_scr)
        if (auto o = operand8(x)) {
            emit("or " + o->op);
            em(o->post);
            return emit(cat("ld ", lo, ",a"));
        }
    emit(cat("ld ", lo, ",a"));
    column();
    em(cat("or ", lo), cat("ld ", lo, ",a"));
}

// ---------------------------------------------------------------- conditions
static const vector<std::pair<int, vector<string>>> KEYS = {
    {0xFE, {"SHIFT", "Z", "X", "C", "V"}}, {0xFD, {"A", "S", "D", "F", "G"}}, {0xFB, {"Q", "W", "E", "R", "T"}},     {0xF7, {"1", "2", "3", "4", "5"}},
    {0xEF, {"0", "9", "8", "7", "6"}},     {0xDF, {"P", "O", "I", "U", "Y"}}, {0xBF, {"ENTER", "L", "K", "J", "H"}}, {0x7F, {"SPACE", "SYM", "M", "N", "B"}}};

/** Jump to lbl when e is true (or not, if sense is false); fall through otherwise */
void FnGen::cond(Node* e, const string& lbl, bool sense) {
    if (Val v = fold(e)) {
        if (v.truth() == sense) emit("jr " + lbl);
        return;
    }
    if (e->k == K::Un && e->op == Op::NOT) return cond(e->a, lbl, !sense);
    if (e->k == K::Bin && is_logic(e->op)) {
        if ((e->op == Op::LAND) != sense) {
            cond(e->a, lbl, sense);
            return cond(e->b, lbl, sense);
        }
        string s = lab();
        cond(e->a, s, !sense);
        cond(e->b, lbl, sense);
        return meet(s);
    }
    if (e->k == K::Call && e->n == S_key) {
        Node* a = (*e->args)[0];
        string k = a->k == K::Num ? std::to_string(a->v.trunc()) : a->k == K::Name ? *a->n : "", all;
        for (auto& [row, keys] : KEYS)
            for (size_t b = 0; b < keys.size(); b++) {
                if (keys[b] == k) return em("ld a," + fmt(row), "in a,($FE)", "and " + fmt(1 << b), (sense ? "jr z," : "jr nz,") + lbl);
                all += " " + keys[b];
            }
        err("key() takes a key name:" + all);
    }
    if (e->k == K::Call) {
        Decl* g = C.globals.get(e->n);
        if (g && g->k == Decl::FN && g->inl && is8(g->ret)) return inline_(g, e, {NOLOC, &lbl, sense}); // its return can jump by itself
    }
    if (e->k == K::Bin && is_cmp(e->op)) return compare(sense ? e->op : negate(e->op), e->a, e->b, lbl);
    compare(sense ? Op::NE : Op::EQ, e, num(e->line, 0), lbl);
}

/** Jump to lbl if "a op b" holds */
void FnGen::compare(Op op, Node* a, Node* b, const string& lbl) {
    if (fold(a)) {
        std::swap(a, b);
        op = swapped_(op);
    }
    const Type *ta = typeof_(a), *tb = typeof_(b);
    Val kb = fold(b);
    if (is16(ta) || is16(tb) || (kb && (kb.num() < -128 || kb.num() > 255))) return compare16(op, a, b, lbl);
    if (!ta) err("this call returns nothing");
    if ((is_u8(ta) && is_i8(tb)) || (is_i8(ta) && is_u8(tb))) err("comparing signed with unsigned; convert one side with i8() or u8()");
    bool is_signed = is_i8(ta) || is_i8(tb), swapped = false;
    if (is_signed && kb && kb.num() > 127) err(cat(kb, " is out of range for i8"));
    if (!is_signed && kb && kb.num() < 0) err("an unsigned value is never negative");
    if (op == Op::EQ || op == Op::NE) {
        string j = (op == Op::EQ ? "jr z," : "jr nz,") + lbl;
        if (kb && !kb.truth()) {
            if (a->k == K::Bin && a->op == Op::AND) {
                Val m = fold(a->b);
                auto o = operand8(a->a);
                if (m && m.truth() && power(m.trunc()) && o && !fold(a->a) && !is_half(loc_named(o->op))) {
                    emit(cat("bit ", log2_(m.trunc()), ",", o->op));
                    em(o->post);
                    return emit(j);
                }
            }
            gen8(a);
            if (a->k != K::Bin || !begins(last(), {"and", "or", "xor", "sub", "add a,", "inc a", "dec a"})) emit("or a");
            return emit(j);
        }
        cmpops(a, b, 0);
        return emit(j);
    }
    if (kb) {
        int64_t k = kb.round();
        if (op == Op::GT || op == Op::LE) {
            if (k == (is_signed ? 127 : 255)) {
                if (op == Op::LE) emit("jr " + lbl);
                return;
            }
            op = op == Op::GT ? Op::GE : Op::LT;
            k++;
        }
        if (is_signed && !k) {
            gen8(a);
            return em("add a,a", (op == Op::LT ? "jr c," : "jr nc,") + lbl);
        }
        if (!is_signed && !k) {
            if (op == Op::GE) emit("jr " + lbl);
            return;
        }
        b = num(b->line, k);
    } else if (op == Op::GT || op == Op::LE) {
        std::swap(a, b);
        op = swapped_(op);
        swapped = true;
    }
    cmpops(a, b, is_signed ? 128 : 0, swapped);
    emit((op == Op::LT ? "jr c," : "jr nc,") + lbl);
}

/** Set the flags for a - b. bias is 128 for signed values. */
void FnGen::cmpops(Node* a, Node* b, int bias, bool swapped) {
    auto biased = [&](Node* x) {
        gen8(x);
        if (bias) emit("add a,$80");
    };
    if (Val kb = fold(b)) {
        biased(a);
        return emit("cp " + fmt((kb.trunc() + bias) & 255));
    }
    if (!bias) {
        if (auto o = operand8(b)) {
            gen8(a);
            emit("cp " + o->op);
            return em(o->post);
        }
        if (free(HL) && is8(typeof_(b))) {
            auto s = static_(b);
            if (s && !effects(a)) {
                gen8(a);
                return em("ld hl," + *s, "cp (hl)");
            }
        }
        if ((b->k == K::Deref || b->k == K::Index || b->k == K::Field) && !trivial(b) && free(HL) && !effects(b) && !effects(a)) {
            auto m = mem(b, {HL});
            gen8(a);
            return emit("cp (hl)");
        }
    }
    if ((effects(b) || effects(a)) && !swapped) {
        biased(a);
        Hold t = tmp8();
        emit(cat("ld ", t.l, ",a"));
        biased(b);
        Hold u = tmp8();
        return em(cat("ld ", u.l, ",a"), cat("ld a,", t.l), cat("cp ", u.l));
    }
    biased(b);
    Hold t = tmp8();
    emit(cat("ld ", t.l, ",a"));
    biased(a);
    emit(cat("cp ", t.l));
}

/** The same for words */
void FnGen::compare16(Op op, Node* a, Node* b, const string& lbl) {
    const Type *ta = typeof_(a), *tb = typeof_(b);
    Val kb = fold(b);
    bool is_signed = is_i16(ta) || is_i16(tb) || is_i8(ta) || is_i8(tb);
    if (kb && !is_signed && kb.num() < 0) err("an unsigned value is never negative");
    if (kb && (kb.num() < (is_signed ? -32768 : 0) || kb.num() > (is_signed ? 32767 : 65535))) err(cat(kb.trunc(), " is out of range for this comparison"));
    if (!kb && (op == Op::GT || op == Op::LE)) {
        std::swap(a, b);
        op = swapped_(op);
        if (effects(a) || effects(b)) {
            Hold q = pairval(b), p = pairval(a);
            return cmp16(op, nm(lo_of(p)), nm(hi_of(p)), nm(lo_of(q)), nm(hi_of(q)), is_signed, lbl);
        }
    }
    Hold p = pairval(a);
    const string &lo = nm(lo_of(p)), &hi = nm(hi_of(p));
    if (kb) {
        int64_t k = kb.round();
        if (op == Op::GT || op == Op::LE) {
            if (k == (is_signed ? 32767 : 65535)) {
                if (op == Op::LE) emit("jr " + lbl);
                return;
            }
            k++;
            op = op == Op::GT ? Op::GE : Op::LT;
        }
        k &= 0xFFFF;
        if ((op == Op::EQ || op == Op::NE) && !k) return em("ld a," + hi, "or " + lo, (op == Op::EQ ? "jr z," : "jr nz,") + lbl);
        if (is_signed && (op == Op::LT || op == Op::GE) && !k) return em("bit 7," + hi, (op == Op::LT ? "jr nz," : "jr z,") + lbl);
        return cmp16(op, lo, hi, fmt(k & 255), fmt(k >> 8), is_signed, lbl);
    }
    if (auto c = symconst(b)) return cmp16(op, lo, hi, "low(" + *c + ")", "high(" + *c + ")", is_signed, lbl);
    Hold q = pairval(b);
    cmp16(op, lo, hi, nm(lo_of(q)), nm(hi_of(q)), is_signed, lbl);
}

/** A value in a register pair: where it already is, or in a temporary */
FnGen::Hold FnGen::pairval(Node* e) {
    Loc p = pair_of(e);
    if (is_pair(p)) return {this, p, 0};
    Hold t = tmp16();
    gen16(e, t);
    return t;
}

/** Compare bytewise, which leaves both operands intact */
void FnGen::cmp16(Op op, const string& lo, const string& hi, const string& l2, const string& h2, bool is_signed, const string& lbl) {
    if (op == Op::EQ) {
        string s = lab();
        em("ld a," + lo, "cp " + l2, "jr nz," + s, "ld a," + hi, "cp " + h2, "jr z," + lbl);
        return meet(s);
    }
    if (op == Op::NE) return em("ld a," + lo, "cp " + l2, "jr nz," + lbl, "ld a," + hi, "cp " + h2, "jr nz," + lbl);
    em("ld a," + lo, "sub " + l2, "ld a," + hi, "sbc a," + h2);
    if (is_signed) {
        string s = lab();
        em("jp po," + s, "xor $80");
        place(s);
        emit((op == Op::LT ? "jp m," : "jp p,") + lbl); // sign xor overflow
    } else emit((op == Op::LT ? "jr c," : "jr nc,") + lbl);
}

// ---------------------------------------------------------------- calls
/** Saves live registers that the target destroys, loads arguments, and runs body */
void FnGen::invoke(const vector<Arg>& params, const vector<Node*>& args, Regs spoiled, const std::function<void()>& body, const string& what, Decl* callee) {
    if (instack) err(what + " needs the stack, which a stack block has repurposed");
    if (args.size() != params.size()) err(cat(what, " takes ", params.size(), " argument(s), got ", args.size()));
    // an argument that is already in its place is not loaded, so it is only spoiled if the target does it
    for (size_t i = 0; i < args.size(); i++) {
        Slot* s = local(args[i]);
        if (!s || s->loc != params[i].loc) spoiled |= mask_of(params[i].loc);
    }
    vector<Loc> save, late, keep;
    auto has = [](const vector<Loc>& v, Loc l) { return std::find(v.begin(), v.end(), l) != v.end(); };
    for (auto& h : bound.v)
        if (spoiled & bit(h.r) && !(h.slot && dying.has(h.slot->name)) && !has(save, pair_with(h.r))) save.push_back(pair_with(h.r));
    // a pointer stepped by *p++ in an argument must be saved after that step, not before
    vector<Loc> bumped;
    for (Node* a : args)
        walk(a, [&](Node* n) {
            if (n->k == K::Deref && n->post)
                if (Loc q = pair_of(n->a); q != NOLOC) bumped.push_back(q);
        });
    for (Loc p : save) (has(bumped, p) ? late : keep).push_back(p);
    for (Loc p : late)
        for (auto& a : params)
            for (Loc r : regs_of(a.loc))
                if (pair_with(r) == p) no(nm(p) + " is stepped in an argument and also carries one");
    save = keep;
    for (Loc p : save) emit(cat("push ", p));
    vector<std::pair<Arg, Node*>> todo;
    for (size_t i = 0; i < args.size(); i++) todo.emplace_back(params[i], args[i]);
    vector<Loc> mine;
    dying.clear();
    if (std::none_of(args.begin(), args.end(), [&](Node* a) { return effects(a); })) { // hard ones first
        vector<std::pair<Arg, Node*>> easy, hard;
        for (auto& x : todo) (x.second->k == K::Name || symconst(x.second) ? easy : hard).push_back(x);
        todo = hard;
        todo.insert(todo.end(), easy.begin(), easy.end());
    }
    auto again = [&](Node* o) { // does evaluating o call the same function, overwriting arguments already in memory?
        bool found = false;
        walk(o, [&](Node* n) {
            Decl* g = !found && n->k == K::Call ? C.globals.get(n->n) : nullptr;
            if (!g || g->k != Decl::FN) return;
            auto r = C.reach(g);
            found = std::any_of(r.begin(), r.end(), [&](Decl* f) { return f->n == callee->n; });
        });
        return found;
    };
    struct Parked {
        Arg a;
        Loc q;
    };
    vector<Parked> parked;
    while (!todo.empty()) {
        size_t i = 0;
        for (; i < todo.size(); i++) {
            Regs rs = mask_of(todo[i].first.loc);
            bool read = false;
            for (size_t j = 0; j < todo.size() && !read; j++) read = j != i && refs(todo[j].second, rs);
            if (!read) break;
        }
        if (i == todo.size()) no("arguments of " + what + " form a register cycle");
        auto [p, a] = todo[i];
        todo.erase(todo.begin() + i);
        fits(a, p.ty, "argument of " + what);
        if (p.loc == MEM && callee && std::any_of(todo.begin(), todo.end(), [&](auto& x) { return again(x.second); })) {
            Loc q = NOLOC;
            for (Loc l : is8(p.ty) ? vector<Loc>{::C, B, E, D, L, H} : vector<Loc>{DE, BC, HL})
                if (q == NOLOC && free(l)) q = l;
            if (q == NOLOC) no("no register to hold an argument of " + what + " during the nested call");
            claim(q, nullptr, ARGUMENT);
            parked.push_back({p, q});
            if (is8(p.ty)) gen8_to(a, q);
            else gen16(a, q);
            continue;
        }
        if (is8(p.ty)) {
            if (p.loc == MEM) {
                gen8(a);
                emit(cat("ld (", p.label, "),a"));
            } else gen8_to(a, p.loc);
        } else if (p.loc == MEM) store16abs(*p.label, a);
        else gen16s(a, p.loc);
        for (Loc r : regs_of(p.loc))
            if (!bound.get(r)) {
                bound.set(r, nullptr, ARGUMENT);
                mine.push_back(r);
            }
    }
    for (auto& [p, q] : parked) {
        if (is8(p.ty)) em(cat("ld a,", q), cat("ld (", p.label, "),a"));
        else emit(cat("ld (", p.label, "),", q));
        release(q);
    }
    for (Loc r : mine) bound.remove(r);
    for (Loc p : late) emit(cat("push ", p));
    save.insert(save.end(), late.begin(), late.end());
    body();
    clob |= spoiled;
    for (size_t i = save.size(); i--;) emit(cat("pop ", save[i]));
    saved = save;
}

/** Check that e can be stored as type ty */
void FnGen::fits(const Node* e, const Type* ty, const string& what) {
    const Type* t = typeof_(e);
    if (!t) err("this call returns nothing");
    if (is8(ty) && is16(t)) err(what + " is " + tname(ty) + " but this is " + tname(t) + "; use .lo, .hi or u8(...)");
    if (is_ptr(ty) && is8(t)) err(what + " is a pointer, this is " + (is_u8(t) ? "u8" : "i8"));
    if (is_ptr(ty) && is_ptr(t) && !eq(ty, t) && (is_fn(ty) || !(is_u8(ty->el) || is_u8(t->el)))) err(what + " is " + tname(ty) + ", this is " + tname(t));
}

/** 8-bit results arrive in A, 16-bit results are moved to dst before saved registers return */
void FnGen::call(Node* e, const Dst& dst) {
    if (e->a) return call_pointer(e, dst);
    Decl* g = C.globals.get(e->n);
    if (!g || g->k != Decl::FN) err("unknown function " + repr(*e->n));
    if (g->irq) err("interrupt functions cannot be called");
    if (g->bank != Decl::NONE && g->bank != bank)
        err(cat(e->n, "() lives in bank ", g->bank, " but ", bank == UNKNOWN || bank == VARIED ? "an unknown bank" : cat("bank ", bank == NOBANK ? "None" : std::to_string(bank)),
                " is mapped here; call it inside \"with bank ", g->bank, " { ... }\""));
    if (g->inl) return inline_(g, e, dst);
    InstP i = C.instance(g, mode, bank, line);
    auto body = [&] {
        emit("call " + i->label);
        w += i->w;
        this->e += std::min(i->e, 1e9);
        if (i->w == INF && why.empty()) why = *e->n + "() has no upper bound (" + i->why + ")";
        if (is16(g->ret) && dst.loc != HL) move16(dst.loc, HL);
    };
    vector<Arg> params;
    for (auto& s : i->params) params.push_back({s.loc, s.ty, s.label});
    invoke(params, vector<Node*>(e->args->begin(), e->args->end()), i->clob, body, *e->n + "()", g);
    if (is16(g->ret) && std::find(saved.begin(), saved.end(), pair_with(regs_of(dst.loc).r[0])) != saved.end()) no("the result would be overwritten");
}

/** Move arguments from the registers a pointer call brings them in to the places of their locals */
void FnGen::unload(vector<std::pair<Loc, Slot*>> todo) {
    while (!todo.empty()) {
        size_t i = 0;
        for (; i < todo.size(); i++) {
            bool busy = false;
            for (size_t j = 0; j < todo.size(); j++) busy |= j != i && mask_of(todo[i].second->loc) & mask_of(todo[j].first);
            if (!busy) break;
        }
        if (i == todo.size()) no("the arguments change places in a circle");
        auto [r, s] = todo[i];
        todo.erase(todo.begin() + i);
        if (s->loc == r) continue;
        if (is16(s->ty)) {
            if (s->loc == MEM) emit(cat("ld (", s->label, "),", r));
            else move16(s->loc, r);
        } else if (s->loc == MEM) em(cat("ld a,", r), cat("ld (", s->label, "),a"));
        else if (meets(nm(s->loc), nm(r))) emit(cat("ld ", s->loc, ",", r));
        else em(cat("ld a,", r), cat("ld ", s->loc, ",a"));
    }
}

/** Call the function whose address is e->a: one of those that are used as values and have this type.
 *  They all take their arguments in the same registers. What the call destroys and how long it takes is
 *  the worst of them. */
void FnGen::call_pointer(Node* e, const Dst& dst) {
    const Type* t = typeof_(e->a);
    if (!is_fn(t)) err("this is " + tname(t) + ", not a function");
    if (mode == Mode::ISR) err("the interrupt cannot call through a pointer");
    const Type* f = t->el;
    vector<Decl*> every;
    for (Decl* g : C.taken)
        if (eq(C.signature(g), f)) every.push_back(g);
    if (every.empty()) err("no function of the type " + tname(t) + " is ever used as a value, so there is nothing to call");
    Regs spoiled = bit(A) | bit(H) | bit(L);
    double worst = 0;
    string reason;
    for (Decl* g : every) {
        auto [m, b] = C.traits(g);
        if (m && mode != C.usual()) err("this may call " + *g->n + "(), which turns interrupts on again; they are off here");
        if ((g->bank != Decl::NONE && g->bank != bank) || (b && bank != NOBANK && bank != 0 && bank != g->bank))
            err("this may call " + *g->n + "(), which needs another bank than the one that is mapped here");
        InstP i = C.pointed_at(g, line);
        spoiled |= i->clob;
        if (i->w > worst) worst = i->w, reason = *g->n + "() has no upper bound (" + i->why + ")";
    }
    auto body = [&] {
        emit("call call_hl");
        w += worst + 4;
        this->e += std::min(worst, 1e9) + 4;
        if (worst == INF && why.empty()) why = reason;
        if (is16(f->ret) && dst.loc != HL) move16(dst.loc, HL);
    };
    vector<Loc> regs;
    C.convention(f->ps, regs);
    vector<Arg> params;
    for (size_t i = 0; i < regs.size(); i++) params.push_back({regs[i], f->ps[i], nullptr});
    if (e->args->n != int(params.size())) err(cat(tname(t), " takes ", params.size(), " argument(s), got ", e->args->n));
    vector<Node*> args(e->args->begin(), e->args->end());
    params.push_back({HL, t, nullptr});
    args.push_back(e->a);
    invoke(params, args, spoiled, body, "a function pointer");
    if (is16(f->ret) && std::find(saved.begin(), saved.end(), pair_with(regs_of(dst.loc).r[0])) != saved.end()) no("the result would be overwritten");
}

/** Paste the body of an inline function at the call */
void FnGen::inline_(Decl* g, Node* e, const Dst& dst) {
    Inlined& cache = C.inlined[e];
    if (!cache.body) {
        Keep keep;
        cache.body = ::copy(g->body);
        cache.assigned = std::make_unique<Names>(assigned(cache.body));
        cache.rebound = std::make_unique<Names>(rebound(cache.body));
    }
    if (e->args->n != int(g->ps.size())) err(cat(g->n, "() takes ", g->ps.size(), " argument(s), got ", e->args->n));
    dying.clear();
    Scope mine;
    vector<Slot*> live;
    for (size_t i = 0; i < g->ps.size(); i++) {
        Param& p = g->ps[i];
        Node* a = (*e->args)[int(i)];
        const Type* t = C.ty(p.ty);
        Entity x;
        Val c = fold(a);
        if (c && !cache.assigned->has(p.n)) {
            x.k = Entity::INT;
            x.v = wrap(t, Val::of(c.round())).trunc();
            x.ty = t;
        } else {
            x.k = Entity::SLOT;
            Slot* s = local(a);
            if (s && eq(s->ty, t) && (p.reg == NOLOC || p.reg == s->loc) && !cache.rebound->has(p.n)) x.slot = s; // nothing changes it, so the caller's variable serves as it is
            else {
                x.slot = declare(p.n, t, p.reg, {e, int(i)}, a);
                x.slot->written = p.ty;
                live.push_back(x.slot);
            }
        }
        auto same = std::find_if(mine.begin(), mine.end(), [&](auto& y) { return y.first == p.n; });
        if (same == mine.end()) mine.emplace_back(p.n, x);
        else same->second = x;
    }
    vector<Scope> outer = std::move(scopes);
    scopes.clear();
    scopes.push_back(std::move(mine));
    if (!cache.main) {
        List& b = *cache.body;
        Node* tail = b.n && b[b.n - 1]->k == K::Return ? b[b.n - 1] : nullptr;
        walk(cache.body, [&](Node* n) {
            if (n->k == K::Return && n != tail) err(*g->n + "() is inline, so return can only be its last statement");
        });
        cache.main = cache.body;
        if (tail && tail->a) { // the result is worked out inside the block, where the locals of the function still exist
            Keep keep;
            vector<Node*> v(b.begin(), b.end());
            v.back() = unary(K::Give, tail->line, tail->a);
            cache.main = list(v);
        }
    }
    vector<Loop> old_loops = std::move(loops);
    loops.clear();
    Sym old_named = named, old_inner = inner;
    named = nullptr;
    bool busy = false;
    if (!dst.jump)
        for (Loc r : regs_of(dst.loc))
            if (auto h = bound.get(r)) busy |= !h->slot || std::find(live.begin(), live.end(), h->slot) == live.end();
    giving.push_back({g->ret, dst, busy, &cache});
    const SrcFile* caller = file;
    int ln = line;
    file = g->file;
    inner = g->n;
    block(cache.main, live);
    file = caller;
    inner = old_inner;
    line = ln;
    sources->push_back({caller ? caller : C.cur, line, nullptr, nullptr});
    out.push_back({'c', S_empty, nullptr, &sources->back()}); // what follows is the caller's again
    giving.pop_back();
    for (Slot* s : live) kill(s);
    scopes = std::move(outer);
    loops = std::move(old_loops);
    named = old_named;
    sources->back().fn = inner ? inner : fn->n;
    sources->back().locals = visible();
}
