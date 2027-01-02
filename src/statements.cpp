// The code generator: locals and statements.
#include "codegen.h"
#include <algorithm>

static const char* alu_op(Op o) { return o == Op::ADD ? "add a," : o == Op::SUB ? "sub " : o == Op::AND ? "and " : o == Op::OR ? "or " : o == Op::XOR ? "xor " : nullptr; }
static bool leaves(const Node* s) { return s->k == K::Return || s->k == K::Break || s->k == K::Continue; }

// ---------------------------------------------------------------- locals
/** Create a local; init is evaluated before the name becomes visible */
Slot* FnGen::declare(Sym n, const Type* ty, Loc reg, Key key, Node* init) {
    if (ty == T_num) ty = T_u8;
    bool arr = is_arr(ty) || is_struct(ty);
    Loc loc = arr ? MEM : reg != NOLOC ? reg : place_of(places, key);
    if (loc != MEM && ((is8(ty) && !is_reg8(loc)) || (is16(ty) && !is_pair(loc) && !is_idx(loc)))) err(*n + " is " + tname(ty) + ", which does not fit in " + nm(loc));
    if (std::none_of(slots->begin(), slots->end(), [&](auto& s) { return s.first == key; })) slots->push_back({key, {n, ty, reg != NOLOC || arr}});
    pool.push_back({n, ty, loc, key});
    Slot* s = &pool.back();
    if (loc == MEM) {
        s->label = C.memlabel(label, key, n);
        memslots.emplace_back(s->label, C.sizeof_(ty));
    } else {
        if ((loc == IY || loc == IYH || loc == IYL) && !C.iy_free) err("iy belongs to the ROM interrupt handler; it is free only in programs with an interrupt fn");
        claim(loc, s, nullptr);
    }
    if (!init) return s;
    if (arr) err("initialise local arrays and structs element by element, or make them global");
    fits(init, ty, *n);
    if (is8(ty)) {
        if (loc == MEM) {
            gen8(init);
            emit(cat("ld (", s->label, "),a"));
        } else gen8_to(init, loc);
    } else if (loc == MEM) store16abs(*s->label, init);
    else gen16s(init, loc);
    return s;
}

/** A local is no longer needed: release its registers */
void FnGen::kill(Slot* s) {
    for (Loc r : regs_of(s->loc))
        if (auto h = bound.get(r); h && h->slot == s) bound.remove(r);
}

void FnGen::store16abs(const string& l, Node* e) {
    Loc p = pair_of(e);
    if (p != NOLOC) return emit(cat("ld (", l, "),", p));
    Hold q = tmp16();
    gen16(e, q);
    emit(cat("ld (", l, "),", q.l));
}

void FnGen::set(Sym n, const Entity& x) {
    for (auto& y : scopes.back())
        if (y.first == n) {
            y.second = x;
            return;
        }
    scopes.back().emplace_back(n, x);
}
void FnGen::set(Sym n, Slot* s) {
    Entity x;
    x.k = Entity::SLOT;
    x.slot = s;
    set(n, x);
}
void FnGen::set(Sym n, int64_t v) {
    Entity x;
    x.k = Entity::INT;
    x.v = v;
    set(n, x);
}

// ---------------------------------------------------------------- statements
/** Generate statements. Locals are released after the last statement that mentions them. */
void FnGen::block(List* ss, const vector<Slot*>& inherit) {
    scopes.emplace_back();
    if (!ss->after) {
        After* a = new After;
        a->of.resize(ss->n);
        for (int i = ss->n; i--;) {
            a->of[i] = a->all;
            a->all.add(names((*ss)[i]));
        }
        ss->after = a;
    }
    After& after = *ss->after;
    vector<Slot*> mine;
    for (Slot* s : inherit)
        if (after.all.has(s->name)) mine.push_back(s);
        else kill(s);
    bool dead = false;
    vector<Slot*> pass_on;
    vector<std::pair<Sym, Slot*>> before;
    for (int i = 0; i < ss->n; i++) {
        Node* s = (*ss)[i];
        line = s->line;
        if (dead) {
            CompileError x{s->line, "unreachable: this follows return, break or continue"};
            x.placed = true;
            x.where = ss;
            x.at = i;
            throw x;
        }
        comment(s->line);
        dying.clear();
        const Names& later = after.of[i];
        if (s->k == K::Expr || s->k == K::Var || s->k == K::Assign || s->k == K::Return || s->k == K::Draw || s->k == K::Print) {
            for (Slot* x : mine)
                if (!later.has(x->name)) dying.add(x->name);
            // the function ends here: what the rest of this block does not mention is not needed any more
            if ((*ss)[ss->n - 1]->k == K::Return && giving.empty())
                for (auto& h : bound.v)
                    if (h.slot && !later.has(h.slot->name)) dying.add(h.slot->name);
        }
        pass_on.clear();
        for (Slot* x : mine)
            if (!later.has(x->name)) pass_on.push_back(x);
        before.clear();
        for (auto& x : scopes.back()) before.emplace_back(x.first, x.second.slot);
        named = s->label;
        try {
            if (!C.bitsets.items().empty()) name_bits(s);
            statement(s, pass_on);
        } catch (CompileError& x) {
            if (!x.placed) { // the innermost statement is to blame
                x.placed = true;
                x.where = ss;
                x.at = i;
                if (!x.line) x.line = s->line;
            }
            throw;
        }
        for (auto& x : scopes.back()) {
            if (x.second.k != Entity::SLOT) continue;
            bool known = std::any_of(before.begin(), before.end(), [&](auto& y) { return y.first == x.first && y.second == x.second.slot; });
            if (!known) mine.push_back(x.second.slot);
        }
        size_t left = 0;
        for (Slot* x : mine)
            if (later.has(x->name)) mine[left++] = x;
            else kill(x);
        mine.resize(left);
        dead = leaves(s);
    }
    for (Slot* x : mine) kill(x);
    scopes.pop_back();
    dying.clear();
}

/** Copy the source line into the listing */
void FnGen::comment(int ln) {
    const SrcFile* f = file ? file : C.cur;
    Sym t = C.srcline(ln, f);
    if (!t) return;
    sources->push_back({f, ln, inner ? inner : fn->n, visible()});
    out.push_back({'c', t, nullptr, &sources->back()});
}

/** The locals that can be named here, for the debugger */
std::shared_ptr<const vector<Local>> FnGen::visible() const {
    static const auto none = std::make_shared<const vector<Local>>();
    if (!C.opt.debug) return none;
    auto r = std::make_shared<vector<Local>>();
    for (auto& scope : scopes)
        for (auto& [n, x] : scope) {
            Local l{n, x.ty, Local::NUMBER};
            if (x.k == Entity::SLOT) {
                Slot* s = x.slot;
                l.ty = s->written ? s->written : s->ty;
                l.loc = s->loc;
                l.text = s->label;
                l.where = s->loc == MEM ? Local::MEMORY : Local::REGISTER;
                for (Loc q : regs_of(s->loc))
                    if (auto h = bound.get(q); !h || h->slot != s) l.where = Local::GONE;
            } else if (x.k == Entity::FIXED) {
                l.where = Local::ADDRESS;
                l.text = x.text;
            } else if (x.k == Entity::INT) {
                l.v = x.v;
                if (!l.ty) l.ty = x.v >= 0 && x.v < 256 ? T_u8 : T_u16;
            } else continue;
            auto same = std::find_if(r->begin(), r->end(), [&](auto& y) { return y.name == n; });
            if (same == r->end()) r->push_back(l);
            else *same = l;
        }
    return r;
}

/** Locals that die here need no saving only when the call is the whole right-hand side */
void FnGen::directcall(const Node* e) {
    if (!(e && e->k == K::Call && (e->a || C.globals.get(e->n)))) dying.clear();
}

void FnGen::statement(Node* s, const vector<Slot*>& inh) {
    switch (s->k) {
        case K::Block: return block(s->body, inh);
        case K::Var: return s_var(s);
        case K::LConst: {
            int64_t v = number(s->a);
            Entity x;
            x.k = Entity::INT;
            x.v = v;
            x.address = is_ptr(pointed(s->a));
            return set(s->n, x);
        }
        case K::Poison: {
            Entity x;
            x.k = Entity::POISON;
            return set(s->n, x);
        }
        case K::Assert: return C.check_assert(s->line, s->a, s->s, this);
        case K::Expr: return s_expr(s);
        case K::Assign: return s_assign(s);
        case K::If: return s_if(s);
        case K::Match: return s_match(s);
        case K::While: return s_while(s);
        case K::Repeat: return s_repeat(s);
        case K::Unroll:
            for (int64_t i = 0, n = number(s->a, "unroll count"); i < n; i++) {
                scopes.emplace_back();
                if (s->n) set(s->n, i);
                block(s->body);
                scopes.pop_back();
                line = s->line;
            }
            return;
        case K::For: return s_for(s);
        case K::Each: return s_each(s);
        case K::Break: case K::Continue: gap(); return emit("jr " + leaving(s->k == K::Continue, s->to));
        case K::Return: return s_return(s);
        case K::Give: return s_give(s);
        case K::Critical: return masked([&] { block(s->body, inh); });
        case K::WithBank: return s_withbank(s, inh);
        case K::Flip: return s_flip();
        case K::Stack: return s_stack(s, inh);
        case K::Push: return s_push(s);
        case K::Exact: return s_exact(s, inh);
        case K::Wait:
            if (s->a) return s_until(s);
            if (mode != Mode::MAIN) err("wait frame with interrupts off would hang forever");
            emit("halt");
            w = INF;
            if (why.empty()) why = cat("line ", line, ": wait frame");
            return;
        case K::Out: return s_out(s);
        case K::NextReg: return s_nextreg(s);
        case K::Down: return s_down(s);
        case K::Asm: return s_asm(s);
        case K::Draw: return s_draw(s);
        case K::Print: return s_print(s);
        default: err(string("cannot use ") + KIND[int(s->k)] + " here");
    }
}

/** A note for timing.cpp */
void FnGen::mark(const string& what) {
    if (!C.timed) return;
    sources->push_back({file ? file : C.cur, line, nullptr, nullptr});
    out.push_back({'c', sym(MARK + what), nullptr, &sources->back()});
}

/** exact N { }: the time is measured, and waiting added, when the instructions are final */
void FnGen::s_exact(Node* s, const vector<Slot*>& inh) {
    int64_t n = number(s->a, "the time of an exact block");
    if (n < 1) err("an exact block takes at least 1T");
    int ln = s->line;
    mark("begin");
    exacting++, depth++;
    Cost c = measured([&] { block(s->body, inh); });
    exacting--, depth--;
    line = ln;
    mark(cat("end ", n));
    w += double(n);
    e += c.second; // the search still looks for the quickest code, which leaves the most room
}

/** wait until N: go on N T-states after the interrupt that ended "wait frame" */
void FnGen::s_until(Node* s) {
    int64_t n = number(s->a, "the time to wait until");
    if (exacting) err("\"wait until\" has no place inside an exact block");
    if (n < 1 || n >= C.machine->frame) err(cat("a frame of the ", C.machine->name, " has ", C.machine->frame, " T-states"));
    mark(cat("until ", n));
    w = INF;
    if (why.empty()) why = cat("line ", line, ": wait until");
}

/** Names that the function assigns to after their declaration */
const Names& FnGen::changing() {
    auto& known = giving.empty() ? fn->changing : giving.back().cache->changing;
    if (!known) known = std::make_unique<Names>(rebound(giving.empty() ? fn->body : giving.back().cache->main));
    return *known;
}

void FnGen::s_var(Node* s) {
    directcall(s->a);
    const Type* ty = s->ty ? C.ty(s->ty) : typeof_(s->a);
    if (ty == T_num) {
        double v = fold(s->a).num();
        ty = v >= -128 && v <= 255 ? T_u8 : T_u16;
    }
    if (is_arr(ty) && s->a) ty = t_ptr(ty->el);
    for (auto& x : scopes.back())
        if (x.first == s->n) err(repr(*s->n) + " is already declared in this block");
    if (s->a && s->reg == NOLOC && !changing().has(s->n)) {
        Entity x;
        x.ty = ty;
        Val v = fold(s->a);
        if (v && (is8(ty) || ty == T_u16 || ty == T_i16)) {
            fits(s->a, ty, *s->n);
            if (is8(ty)) imm8(v);
            else symconst(s->a);
            x.k = Entity::INT;
            x.v = wrap(ty, Val::of(v.round())).trunc();
            return set(s->n, x);
        }
        if (is_ptr(ty))
            if (auto t = symconst(s->a)) {
                fits(s->a, ty, *s->n);
                x.k = Entity::FIXED;
                x.text = sym(*t);
                return set(s->n, x);
            }
    }
    if (!ty) err("this call returns nothing");
    Slot* l = declare(s->n, ty, s->reg, {s}, s->a);
    l->written = s->ty;
    set(s->n, l);
}

void FnGen::s_expr(Node* s) {
    Node* e = s->a;
    Sym f = e->n;
    if (f == S_fill) return fill(e);
    if (f == S_copy) return copy(e);
    typeof_(e);
    if (f == S_scr || f == S_cell || f == S_attr || f == S_key || f == S_word || f == S_u8 || f == S_u16 || f == S_i8 || f == S_i16 || f == S_ptr) err("this statement has no effect");
    if (f == S_pop) {
        Hold p = tmp16({HL, DE, BC});
        return call16(e, p);
    }
    if (f == S_in) return gen8(e);
    call(e);
}

void FnGen::fill(Node* e) {
    List& a = *e->args;
    if (a.n != 3) err("fill(address, count, value)");
    Val k = fold(a[1]);
    if (k && k.num() < 2) err("fill needs a count of at least 2");
    auto body = [&] {
        em("ld (hl),e", "ld d,h", "ld e,l", "inc de");
        if (!k) emit("dec bc");
        ldir(k ? Val::of(k.trunc() - 1) : k);
    };
    invoke({{HL, T_u8ptr, nullptr}, {BC, T_u16, nullptr}, {E, T_u8, nullptr}}, {a[0], k ? num(e->line, k.trunc() - 1) : a[1], a[2]}, ALL_MAIN, body, "fill()");
}

void FnGen::copy(Node* e) {
    List& a = *e->args;
    if (a.n != 3) err("copy(to, from, count)");
    Val k = fold(a[2]);
    bool few = k && k.num() <= 4; // so many bytes go one by one
    auto body = [&] {
        if (few) times(int(k.trunc()), "ldi");
        else ldir(k);
    };
    vector<Arg> ps = {{DE, T_u8ptr, nullptr}, {HL, T_u8ptr, nullptr}, {BC, T_u16, nullptr}};
    vector<Node*> args(a.begin(), a.end());
    if (few) ps.pop_back(), args.pop_back();
    invoke(ps, args, ALL_MAIN, body, "copy()");
}

void FnGen::ldir(const Val& k) {
    if (k && k.truth()) mark(cat("ldir ", k.trunc()));
    emit("ldir", 0);
    bool known = k && k.truth();
    w += known ? 21 * double(k.trunc()) : INF;
    e += 21 * double(known ? k.trunc() : 100);
    if (!known && why.empty()) why = cat("line ", line, ": block length is not constant");
}

/** Reject read-modify-write of a variable the interrupt also writes */
void FnGen::guard(const Node* l, const Node* r, Op op) {
    while (l->k == K::Field || l->k == K::Index) l = l->a;
    if (l->k != K::Name) return;
    Entity g = lookup(l->n);
    if (g.k != Entity::DECL || g.d->k != Decl::GLOBAL) return;
    if (g.d->ro) err(repr(*l->n) + " is a table (read only); use var");
    if (mode == Mode::ISR) C.isr_writes.try_emplace(g.d->n, line);
    else if (mode == Mode::MAIN && (op != Op::NO || (r && names(r).has(g.d->n))))
        if (auto i = C.isr_writes.find(g.d->n); i != C.isr_writes.end())
            err(cat(repr(*g.d->n), " is also written by the interrupt (line ", i->second,
                    "); an interrupt between this read and write would lose an update. Wrap it in \"critical { ... }\""));
}

void FnGen::s_assign(Node* s) {
    Node *l = s->a, *r = s->b;
    Op op = s->op;
    if (l->k == K::Name && l->n == S_sp && instack && op == Op::NO && !find(l->n) && !C.globals.get(l->n)) return point_stack(r);
    if (l->k == K::Field) {
        const Type* t = typeof_(l->a);
        if (t && t->k == Type::BITS) return assign_bit(l, op, r);
    }
    if (l->k != K::Name && l->k != K::Deref && l->k != K::Index && l->k != K::Field) err("cannot assign to this");
    if (l->k == K::Name) {
        Entity x = lookup(l->n);
        if (x.k != Entity::SLOT && x.k != Entity::DECL) err(repr(*l->n) + " is a constant");
    }
    guard(l, r, op);
    const Type* t = typeof_(l);
    if (s->inc && is_ptr(t)) r = num(s->line, C.sizeof_(t->el));
    directcall(op == Op::NO ? r : nullptr);
    if (l->k != K::Name) dying.remove(names(l)); // the address is worked out after the call
    if (is_arr(t) || is_struct(t)) err("cannot assign a whole " + tname(t) + "; use copy()");
    if ((op == Op::SHL || op == Op::SHR) && !fold(r)) err("shift count must be a constant (use a table for variable shifts)");
    if ((op == Op::ADD || op == Op::SUB) && is_ptr(t))
        if (const Type* x = typeof_(r); is8(x)) r = ::call(s->line, is_i8(x) ? S_i16 : S_u16, {r});
    fits(r, t, "the left side");
    if (is8(t)) assign8(l, op, r);
    else assign16(l, op, r, t);
}

/** o.flags.solid = ...: one bit of a byte with named bits */
void FnGen::assign_bit(Node* l, Op op, Node* r) {
    int m = C.bit_mask(typeof_(l->a)->name, l->n, this);
    Val k = fold(r);
    auto change = [&](Op op, int mask) {
        Node* s = assign(l->line, l->a, op, num(l->line, mask));
        s_assign(s);
    };
    if (op == Op::XOR && k.is(1)) return change(Op::XOR, m);
    if (op != Op::NO) err("a bit can be set with = and turned over with ^= 1");
    if (k) {
        if (!k.is(0) && !k.is(1)) err("a bit is 0 or 1");
        return k.truth() ? change(Op::OR, m) : change(Op::AND, 255 - m);
    }
    if (effects(l->a)) err("work out the address in a statement of its own first");
    fits(r, T_u8, "a bit");
    string other = lab(), end = lab();
    dying.clear();
    cond(r, other, false);
    Cost was{w, e};
    change(Op::OR, m);
    emit("jr " + end);
    Cost first{w, e};
    w = was.first, e = was.second;
    place(other);
    change(Op::AND, 255 - m);
    w = std::max(w, first.first);
    e = (e + first.second) / 2;
    place(end);
}

/** Write tests of named bits, like o.flags.solid, as (o.flags & mask) != 0 in this statement */
void FnGen::name_bits(Node* s) {
    if (s->bits_done) return;
    Keep keep;
    const Node* left = s->k == K::Assign ? s->a : nullptr;
    std::function<void(Node*)> go = [&](Node* n) {
        for (Node* x : {n->a, n->b, n->c, n->d, n->e, n->f})
            if (x) go(x);
        if (n->args)
            for (Node* x : *n->args) go(x);
        if (n->k != K::Field || n == left || (n->a->k == K::Name && C.bitsets.get(n->a->n))) return;
        const Type* t = typeof_(n->a);
        if (!t || t->k != Type::BITS) return;
        Node* a = n->a;
        Node* test = bin(n->line, Op::AND, a, num(n->line, C.bit_mask(t->name, n->n, this)));
        *n = *bin(a->line, Op::NE, test, num(a->line, 0));
    };
    for (Node* x : {s->a, s->b, s->c, s->d, s->e, s->f})
        if (x) go(x);
    s->bits_done = true;
}

/** Assignment to an 8-bit place */
void FnGen::assign8(Node* l, Op op, Node* r) {
    Node* full = op != Op::NO ? bin(l->line, op, l, r) : r;
    Loc reg = reg8_of(l);
    Val k = fold(r);
    if (is_bitop(op) && k && k.num() >= -256 && k.num() < 0) {
        k = Val::of(k.trunc() & 255);
        r = num(l->line, k); // ~FLAG
    }
    string one; // the instruction for changing a single bit
    if (k && (op == Op::OR || op == Op::AND)) {
        int64_t b = op == Op::OR ? k.trunc() : 255 - k.trunc();
        if (b > 0 && b < 256 && !(b & (b - 1))) one = cat(op == Op::OR ? "set " : "res ", std::countr_zero(uint64_t(b)), ",");
    }
    if (reg != NOLOC && !is_half(reg)) {
        if (!one.empty()) return emit(one + nm(reg));
        if ((op == Op::SHL || op == Op::SHR) && (k.is(1) || k.is(2))) return times(int(k.trunc()), cat(op == Op::SHL ? "sla " : is_i8(typeof_(l)) ? "sra " : "srl ", reg));
    }
    if (reg != NOLOC) {
        if ((op == Op::ADD || op == Op::SUB) && k) {
            int d = int8_t(op == Op::ADD ? k.trunc() : -k.trunc());
            if (std::abs(d) <= 3) return times(std::abs(d), (d > 0 ? "inc " : "dec ") + nm(reg));
        }
        if (op != Op::NO) {
            gen8(full);
            return emit(cat("ld ", reg, ",a"));
        }
        if (l->k == K::Name && r->k == K::Call && !names(r).has(l->n)) dying.add(l->n);
        return gen8_to(r, reg);
    }
    if (op == Op::NO && l->k == K::Deref && r->k == K::Deref && l->post && r->post) {
        // *d++ = *s++ is one instruction when bc can be spoiled
        Loc to = pair_of(l->a), from = pair_of(r->a);
        if (to == DE && from == HL && free(BC)) return emit("ldi");
        if (to == SDE && from == SHL && free(SBC)) {
            exx();
            emit("ldi");
            exx();
            clob |= ALL_SHADOWS;
            return;
        }
    }
    auto m = trivial(l);
    if (op == Op::NO) {
        auto o = operand8(r);
        auto direct = [&](const Mem& m) { return m.alu() && o && o->op[0] != '(' && meets(m.op, o->op); };
        if (m) {
            if (direct(*m)) emit(cat("ld ", m->op, ",", o->op));
            else {
                gen8(r);
                emit("ld " + m->op + ",a");
            }
            return em(m->post);
        }
        if (effects(r)) { // right side first, then the address
            gen8(r);
            Hold t = tmp8();
            emit(cat("ld ", t.l, ",a"));
            auto x = mem(l);
            if (x->alu()) emit(cat("ld ", x->op, ",", t.l));
            else em(cat("ld a,", t.l), "ld " + x->op + ",a");
            return em(x->post);
        }
        auto x = mem(l);
        if (direct(*x)) emit(cat("ld ", x->op, ",", o->op));
        else {
            gen8(r);
            emit("ld " + x->op + ",a");
        }
        return em(x->post);
    }
    const char* alu = alu_op(op);
    if (!m && alu && effects(r)) {
        gen8(r);
        Hold t = tmp8();
        emit(cat("ld ", t.l, ",a"));
        auto x = mem(l);
        em("ld a," + x->op, cat(alu, t.l), "ld " + x->op + ",a");
        return em(x->post);
    }
    bool inc = (op == Op::ADD || op == Op::SUB) && (k.is(1) || k.is(-1));
    string step = k.is(1) == (op == Op::ADD) ? "inc " : "dec ";
    if (m && m->abs() && (inc || !one.empty()) && free(HL)) return em("ld hl," + m->op.substr(1, m->op.size() - 2), (inc ? step : one) + "(hl)");
    auto x = mem(l);
    if ((inc || !one.empty()) && x->alu()) {
        emit((inc ? step : one) + x->op);
        return em(x->post);
    }
    bool is_signed = is_i8(typeof_(l));
    auto rmw = [&](auto f) {
        emit("ld a," + x->op);
        f();
        emit("ld " + x->op + ",a");
        em(x->post);
    };
    if (op == Op::SHL || op == Op::SHR) return rmw([&] { shift8(op, int(k.trunc()), is_signed); });
    if (!alu) err(text(op) + "= is not available");
    if (auto o = operand8(r))
        return rmw([&] {
            emit(alu + o->op);
            em(o->post);
        });
    gen8(r);
    if (is_comm(op) && x->alu()) {
        em(alu + x->op, "ld " + x->op + ",a");
        return em(x->post);
    }
    Hold t = tmp8();
    emit(cat("ld ", t.l, ",a"));
    rmw([&] { emit(cat(alu, t.l)); });
}

/** Assignment to a 16-bit place */
void FnGen::assign16(Node* l, Op op, Node* r, const Type*) {
    Node* full = op != Op::NO ? bin(l->line, op, l, r) : r;
    Loc p = pair_of(l);
    if (p != NOLOC) {
        if (op == Op::NO && r->k == K::Call && !names(r).has(l->n)) dying.add(l->n);
        return gen16s(full, p);
    }
    auto st = static_(l);
    if (alu_op(op) && (!st || effects(r))) return rmw16(l, op, r);
    if (st) return store16abs(*st, full);
    std::optional<string> k;
    if (op == Op::NO) k = symconst(r);
    auto m = trivial(l);
    if (m && is_idx(m->pair)) {
        string lo = cat("ld (", m->pair, signed_(m->off), "),"), hi = cat("ld (", m->pair, signed_(m->off + 1), "),");
        if (k) return em(lo + "low(" + *k + ")", hi + "high(" + *k + ")");
        Hold q = pairval(full);
        return em(lo + nm(lo_of(q)), hi + nm(hi_of(q)));
    }
    auto fin = [&](const Mem& m) {
        if (!m.post.empty()) em(vector<string>(m.post.begin() + 1, m.post.end()));
        else if (!m.tmp) emit(cat("dec ", m.pair));
    };
    if (k && (!m || m->pair == HL)) {
        auto x = mem(l, {HL});
        em("ld (hl),low(" + *k + ")", "inc hl", "ld (hl),high(" + *k + ")");
        return fin(*x);
    }
    auto store = [&](Loc q) {
        auto x = mem(l);
        if (x->pair == HL) em(cat("ld (hl),", lo_of(q)), "inc hl", cat("ld (hl),", hi_of(q)));
        else em(cat("ld a,", lo_of(q)), cat("ld (", x->pair, "),a"), cat("inc ", x->pair), cat("ld a,", hi_of(q)), cat("ld (", x->pair, "),a"));
        fin(*x);
    };
    Loc q = pair_of(full);
    if (is_main16(q)) return store(q);
    Hold t = tmp16({DE, BC, HL});
    gen16(full, t);
    store(t);
}

/** Right side first, then update the word in place, low byte then high byte */
void FnGen::rmw16(Node* l, Op op, Node* r) {
    string alu = alu_op(op), hiop = op == Op::ADD ? "adc a," : op == Op::SUB ? "sbc a," : alu;
    auto go = [&](const string& x, const string& y) {
        auto m = mem(l);
        if (m->pair == NOLOC) {
            Hold h = tmp16();
            string p = cat("(", h.l, ")");
            return em(cat("ld ", h.l, ",", m->op.substr(1, m->op.size() - 2)), "ld a," + p, alu + x, "ld " + p + ",a", cat("inc ", h.l), "ld a," + p, hiop + y, "ld " + p + ",a");
        }
        bool idx = is_idx(m->pair);
        string a = idx ? m->op : cat("(", m->pair, ")"), b = idx ? cat("(", m->pair, signed_(m->off + 1), ")") : a;
        em("ld a," + a, alu + x, "ld " + a + ",a");
        if (!idx) emit(cat("inc ", m->pair));
        em("ld a," + b, hiop + y, "ld " + b + ",a");
        if (idx) return;
        if (!m->post.empty()) em(vector<string>(m->post.begin() + 1, m->post.end()));
        else if (!m->tmp) emit(cat("dec ", m->pair));
    };
    if (auto c = symconst(r)) return go("low(" + *c + ")", "high(" + *c + ")");
    Loc q = pair_of(r);
    if (is_main16(q)) return go(nm(lo_of(q)), nm(hi_of(q)));
    Hold t = tmp16({DE, BC, HL});
    gen16(r, t);
    go(nm(lo_of(t)), nm(hi_of(t)));
}

void FnGen::s_if(Node* s) {
    List *t = s->body, *f = s->other && s->other->n ? s->other : nullptr;
    if (Val c = fold(s->a)) {
        List* b = c.truth() ? t : f;
        if (b && b->n) block(b);
        return;
    }
    string els = lab(), end = lab();
    static List nothing;
    if (exacting && !f) f = &nothing; // both ways need a place to wait
    if (!exacting && t->n && ((*t)[0]->k == K::Break || (*t)[0]->k == K::Continue)) { // one jump does it
        Node* b = (*t)[0];
        line = b->line;
        cond(s->a, leaving(b->k == K::Continue, b->to), true);
        if (t->n > 1) {
            CompileError x{(*t)[1]->line, "unreachable: this follows return, break or continue"};
            x.placed = true;
            x.where = t;
            x.at = 1;
            throw x;
        }
        if (f) block(f);
        return;
    }
    cond(s->a, els, false);
    Bound keep = bound;
    Cost a = measured([&] { block(t); }), b{0, 0};
    bound = keep;
    if (f) {
        if (!(t->n && leaves((*t)[t->n - 1]))) {
            gap();
            raw("jr " + end);
            a.first += 12;
            a.second += 12;
        }
        b = measured([&] {
            meet(els);
            block(f);
        });
        meet(end);
    } else place(els);
    bound = keep;
    w += std::max(a.first, b.first);
    e += (a.second + b.second) / 2;
}

/** The sum of numbers, without losing what rounding drops */
static double sum(const vector<double>& v) {
    double s = 0, c = 0;
    for (double x : v) {
        double t = s + x;
        c += std::fabs(s) >= std::fabs(x) ? (s - t) + x : (x - t) + s;
        s = t;
    }
    return std::isfinite(c) ? s + c : s;
}

void FnGen::s_match(Node* s) {
    vector<std::pair<int, string>> seen; // in the order of the source
    auto find = [&](int k) {
        for (auto& x : seen)
            if (x.first == k) return &x.second;
        return static_cast<string*>(nullptr);
    };
    bool ranges = false;
    vector<string> labs;
    string els = lab(), end = lab();
    if (!is8(typeof_(s->a))) err("match works on 8-bit values");
    for (int i = 0; i < s->ncases; i++) {
        labs.push_back(lab());
        for (Node* v : *s->cases[i].values) {
            int64_t k, last;
            if (v->k == K::Range) {
                k = number(v->a, "a match case");
                last = number(v->b, "a match case");
                if (k < -128 || last < k || last > 255) err(cat("the range ", k, "..", last, " is not in order"));
                ranges = true;
            } else k = last = number(v, "a match case");
            for (; k <= last; k++) {
                if (find(int(k & 255))) err(cat("case ", k, " appears twice"));
                seen.emplace_back(int(k & 255), labs.back());
            }
        }
    }
    if (seen.empty()) err("match needs at least one case");
    gen8(s->a);
    auto sorted = seen;
    std::sort(sorted.begin(), sorted.end());
    int lo = sorted[0].first, hi = sorted.back().first, span = hi - lo + 1, n = int(seen.size());
    struct Run {
        int first, last;
        string label;
    };
    vector<Run> runs;
    if (ranges)
        for (auto& [k, l] : sorted) {
            if (!runs.empty() && runs.back().last == k - 1 && runs.back().label == l) runs.back().last = k;
            else runs.push_back({k, k, l});
        }
    if (!exacting && n >= 8 && (!ranges || runs.size() >= 6) && span <= 2 * n + 4 && span <= 128 && free(HL)) {
        string t = lab();
        if (lo) emit("sub " + fmt(lo));
        em("cp " + fmt(span), "jr nc," + els, "add a,a", "add a,low(" + t + ")", "ld l,a", "adc a,high(" + t + ")", "sub l", "ld h,a", "ld a,(hl)", "inc hl", "ld h,(hl)", "ld l,a", "jp (hl)");
        place(t);
        string words = "dw ";
        for (int k = lo; k <= hi; k++) words += (k > lo ? "," : "") + (find(k) ? *find(k) : els);
        out.push_back(Data(words));
    } else if (ranges) {
        int at = 0; // what is smaller has been dealt with
        for (auto& [k, last, l] : runs) {
            if (k == last) {
                em(k ? "cp " + fmt(k) : "or a", "jr z," + l);
                at += k == at;
                continue;
            }
            if (k > at) em("cp " + fmt(k), "jr c," + els);
            at = last + 1;
            if (at < 256) em("cp " + fmt(at), "jr c," + l);
            else gap(), emit("jr " + l);
        }
        if (at < 256) gap(), emit("jr " + els);
    } else {
        int less = 0; // so much has been taken off A
        for (auto& [k, l] : seen)
            if (k == less + 1) {
                em("dec a", "jr z," + l);
                less = k;
            } else em(k != less ? "cp " + fmt((k - less) & 255) : "or a", "jr z," + l);
        gap();
        emit("jr " + els);
    }
    Bound keep = bound;
    double worst = 0;
    vector<double> costs;
    static List nothing;
    for (int i = 0; i <= s->ncases; i++) {
        bool last = i == s->ncases;
        List* b = !last ? s->cases[i].body : s->other ? s->other : &nothing;
        meet(last ? els : labs[i]);
        bound = keep;
        Cost c = measured([&] { block(b); });
        if (!last && !(b->n && leaves((*b)[b->n - 1]))) {
            gap();
            raw("jr " + end);
            c.first += 12;
            c.second += 12;
        }
        worst = std::max(worst, c.first);
        costs.push_back(c.second);
    }
    meet(end);
    bound = keep;
    w += worst;
    e += sum(costs) / double(costs.size());
}

/** body and extra run n times; n is INF when unknown */
void FnGen::loop(const std::function<void()>& body, const std::function<void()>& extra, double n, double est, const string& brk, const string& cont) {
    loops.push_back({brk, cont, depth, named});
    named = nullptr;
    Cost c = measured([&] {
        body();
        extra();
    });
    loops.pop_back();
    w += n != INF ? c.first * n : INF;
    e += c.second * est;
    if (n == INF && why.empty()) why = cat("line ", line, ": loop without a constant count; add \"bound N\"");
}

void FnGen::s_while(Node* s) {
    Val c = fold(s->a);
    string top = lab(), test = lab(), end = lab();
    double n = s->b ? double(number(s->b, "bound")) : INF;
    bool forever = c && c.truth();
    if (!forever) emit("jr " + test);
    place(top);
    loop([&] { block(s->body); },
         [&] {
             line = s->line;
             if (forever) return emit("jr " + top);
             place(test);
             cond(s->a, top, true);
         },
         n, n != INF ? n : 10, end, forever ? top : test);
    place(end);
}

void FnGen::s_repeat(Node* s) {
    Val k = fold(s->a);
    int ln = s->line;
    bool big = k ? k.num() > 256 : is16(typeof_(s->a));
    if (k && (k.num() < 1 || k.num() > 65536)) err("repeat needs a count from 1 to 65536");
    Node* init = k ? num(ln, k.trunc() & (big ? 0xFFFF : 255)) : s->a;
    scopes.emplace_back();
    Slot* c = declare(s->n ? s->n : S_counter, big ? T_u16 : T_u8, s->reg, {s}, init);
    if (s->n) set(s->n, c);
    string top = lab(), cont = lab(), end = lab();
    place(top);
    if (k) mark(cat("loop ", k.trunc()));
    size_t begin = out.size();
    auto extra = [&] {
        line = ln;
        meet(cont);
        Loc l = c->loc;
        if (!big) {
            if (l == B) {
                int size = 0;
                for (size_t i = begin; i < out.size(); i++)
                    if (out[i].k == 'i') size += out[i].in->size;
                if (size < 124) emit("djnz " + top);
                else em("dec b", "jp nz," + top);
            } else if (l != MEM) em(cat("dec ", l), "jr nz," + top);
            else if (free(HL)) em(cat("ld hl,", c->label), "dec (hl)", "jr nz," + top);
            else em(cat("ld a,(", c->label, ")"), "dec a", cat("ld (", c->label, "),a"), "jr nz," + top);
        } else if (is_pair(l)) em(cat("dec ", l), cat("ld a,", hi_of(l)), cat("or ", lo_of(l)), "jr nz," + top);
        else if (l == MEM) {
            Hold p = tmp16();
            em(cat("ld ", p.l, ",(", c->label, ")"), cat("dec ", p.l), cat("ld (", c->label, "),", p.l), cat("ld a,", hi_of(p)), cat("or ", lo_of(p)), "jr nz," + top);
        } else no("ix cannot count");
    };
    double n = k ? k.num() : s->b ? double(number(s->b, "bound")) : big ? INF : 256;
    loop([&] { block(s->body); }, extra, n, k && k.truth() ? k.num() : 20, end, cont);
    place(end);
    kill(c);
    scopes.pop_back();
}

void FnGen::s_for(Node* s) {
    Val a = fold(s->a), b = fold(s->b);
    int64_t st = s->c ? number(s->c, "step") : 1;
    int ln = s->line;
    if (st < 1) err("step must be positive; count down with \"repeat n as i\"");
    bool big = is16(typeof_(s->a)) || is16(typeof_(s->b)) || (b && b.num() > 256) || (a && a.num() > 255);
    const Type* ty = big ? T_u16 : T_u8;
    string top = lab(), test = lab(), cont = lab(), end = lab();
    scopes.emplace_back();
    Slot* c = declare(s->n, ty, NOLOC, {s}, s->a);
    set(s->n, c);
    Node *v = name(ln, s->n), *go;
    double n = big ? INF : 256;
    if (a && b) {
        n = std::max(0.0, std::ceil((b.num() - a.num()) / double(st)));
        if (n == 0) err("this range is empty");
        int64_t stop = a.trunc() + int64_t(n) * st, all = big ? 65536 : 256;
        if (stop > all) err(cat("the counter would wrap past ", all));
        go = bin(ln, Op::NE, v, num(ln, stop & (all - 1)));
    } else {
        if (st > 1) err("step needs constant range ends");
        go = bin(ln, Op::LT, v, s->b);
        emit("jr " + test);
    }
    place(top);
    if (a && b) mark(cat("loop ", int64_t(n)));
    auto extra = [&] {
        line = ln;
        meet(cont);
        if (big) assign16(v, Op::ADD, num(ln, st), T_u16);
        else assign8(v, Op::ADD, num(ln, st));
        place(test);
        cond(go, top, true);
    };
    loop([&] { block(s->body); }, extra, n, n != INF ? n : 20, end, cont);
    place(end);
    kill(c);
    scopes.pop_back();
}

void FnGen::s_each(Node* s) {
    const Type* t = typeof_(s->a);
    int ln = s->line;
    if (!is_arr(t)) err("for ... in needs a range (a..b) or an array");
    if (layout(s->a) == Layout::SPLIT) err("cannot walk a split table");
    if (t->n > 256) err("for over an array handles up to 256 elements");
    scopes.emplace_back();
    Slot* p = declare(s->n, t_ptr(t->el), NOLOC, {s}, unary(K::Ref, ln, s->a));
    Slot* c = declare(S_counter, T_u8, NOLOC, {s, 0}, num(ln, t->n & 255));
    set(s->n, p);
    string top = lab(), cont = lab(), end = lab();
    place(top);
    mark(cat("loop ", t->n));
    Node* v = name(ln, s->n);
    auto extra = [&] {
        line = ln;
        meet(cont);
        assign16(v, Op::ADD, num(ln, C.sizeof_(t->el)), p->ty);
        if (c->loc == B) {
            emit("djnz " + top); // the assembler makes dec and jp of it if that is too far
            w += 1;
        } else if (c->loc != MEM) em(cat("dec ", c->loc), "jr nz," + top);
        else em(cat("ld a,(", c->label, ")"), "dec a", cat("ld (", c->label, "),a"), "jr nz," + top);
    };
    loop([&] { block(s->body); }, extra, double(t->n), double(t->n), end, cont);
    place(end);
    kill(p);
    kill(c);
    scopes.pop_back();
}

/** The label that a break or a continue jumps to */
string FnGen::leaving(bool cont, Sym to) {
    string word = cont ? "continue" : "break";
    if (loops.empty()) err(word + " outside a loop");
    const Loop* l = &loops.back();
    if (to) {
        l = nullptr;
        for (auto& x : loops)
            if (x.label == to) l = &x;
        if (!l) err("there is no loop with the label " + repr(*to) + " around this " + word);
    }
    if (l->depth != depth) err(word + " would leave a critical, bank, stack or exact block without undoing it");
    return cont ? l->cont : l->brk;
}

void FnGen::s_return(Node* s) {
    if (depth) err("return would leave a critical, bank, stack or exact block without undoing it");
    if (!s->a != !fn->ret) err(*fn->n + " returns " + tname(fn->ret));
    directcall(s->a);
    if (s->a) {
        fits(s->a, fn->ret, "the return value");
        if (is8(fn->ret)) gen8(s->a);
        else {
            vector<Held> hold;
            for (Loc r : {H, L})
                if (auto h = bound.get(r)) {
                    hold.push_back(*h);
                    bound.remove(r);
                }
            auto back = [&] {
                for (auto& h : hold) bound.set(h.r, h.slot, h.why);
            };
            if (!hold.empty() && !leftmost_only(s->a, mask_of(HL))) {
                back();
                Hold t = tmp16({DE, BC});
                gen16(s->a, t);
                move16(HL, t);
            } else gen16(s->a, HL);
            back();
        }
    }
    emit(fn->irq ? "jr " + label + "_x" : "ret");
}

/** The return of an inline function: leave the result where the call wants it */
void FnGen::s_give(Node* s) {
    Giving g = giving.back();
    if (!g.ret) err("this inline function returns nothing");
    fits(s->a, g.ret, "the return value");
    if (g.dst.jump) return cond(s->a, *g.dst.jump, g.dst.sense);
    if (is8(g.ret)) return gen8(s->a);
    if (g.busy) no(nm(g.dst.loc) + " is busy");
    gen16s(s->a, g.dst.loc);
}

/** Run body with interrupts off; a no-op where they already are */
void FnGen::masked(const std::function<void()>& body) {
    Mode old = mode;
    depth++;
    if (old == Mode::MAIN) {
        emit("di");
        mode = Mode::CRIT;
    }
    body();
    if (old == Mode::MAIN) emit("ei");
    mode = old;
    depth--;
}

/** Write A to the paging port */
void FnGen::pageout(const char* port) {
    if (free(BC)) return em(cat("ld bc,", port), "out (c),a");
    if (instack) no("paging needs bc");
    em("push bc", cat("ld bc,", port), "out (c),a", "pop bc");
}

/** Map bank n instead of old. UNKNOWN is the bank that was mapped before an interrupt.
 *  An interrupt in the middle restores a mixture of the two banks. That does no harm: nothing
 *  uses the bank until the last write, and every write is repeated after such an interrupt. */
void FnGen::setbank(int n, int old) {
    const Machine& m = *C.machine;
    if (m.z80n) {
        if (n == old && n >= 0) return;
        emit(n == UNKNOWN ? "ld a,(bank_mapped)" : "ld a," + fmt(n));
        if (n != UNKNOWN && mode != Mode::ISR) emit("ld (bank_mapped),a");
        return em("add a,a", "nextreg $56,a", "inc a", "nextreg $57,a"); // two pages of 8K
    }
    for (size_t i = 0; i < m.ports.size(); i++) {
        if (!m.pages(i) || (n != UNKNOWN && old != UNKNOWN && old != VARIED && m.port_value(i, n) == m.port_value(i, old))) continue;
        string copy = "(" + m.port_copy(i) + ")";
        if (n == UNKNOWN) emit("ld a," + copy);
        else {
            emit("ld a," + fmt(m.port_value(i, n)));
            if (mode != Mode::ISR) emit("ld " + copy + ",a");
        }
        pageout(("$" + hex(m.ports[i].address)).c_str());
    }
    if (m.whole) return;
    emit("ld a,(port_7ffd)");
    if (n != UNKNOWN) {
        emit("and " + fmt(m.port_keep()));
        if (int bits = m.port_bits(n)) emit("or " + fmt(bits));
    }
    if (mode != Mode::ISR) emit("ld (port_7ffd),a"); // shadow first, so an interrupt in between restores correctly
    pageout();
}

static string bank_now(Mode mode) { return mode == Mode::ISR ? "(bank_now_isr)" : "(bank_now)"; }

/** Map the bank whose number is in bank_now. The same order of writes as in setbank, for the same reason. */
void FnGen::mapbank() {
    const Machine& m = *C.machine;
    if (m.z80n) {
        emit("ld a," + bank_now(mode));
        if (mode != Mode::ISR) emit("ld (bank_mapped),a");
        return em("add a,a", "nextreg $56,a", "inc a", "nextreg $57,a");
    }
    bool keep = !free(BC);
    if (keep) emit("push bc");
    string now = "ld a," + bank_now(mode);
    // the bits for one port: those that move by the same distance go together
    auto gather = [&](int from, bool low) {
        std::map<int, int> moves; // how far to rotate left -> the bits of the number
        if (low) moves[0] = 7;
        for (size_t i = 0; i < m.bits.size(); i++)
            if (m.bits[i] >= from && m.bits[i] < from + 8) moves[(m.bits[i] - from - int(i) - 3) & 7] |= 8 << i;
        bool first = true;
        for (auto& [left, mask] : moves) {
            if (!first) emit("ld c,a");
            em(now, "and " + fmt(mask));
            for (int i = 0; i < (left <= 4 ? left : 8 - left); i++) emit(left <= 4 ? "rlca" : "rrca");
            if (!first) emit("or c");
            first = false;
        }
    };
    auto send = [&](const string& copy, int port) {
        if (mode != Mode::ISR) emit("ld (" + copy + "),a");
        em("ld bc,$" + hex(port), "out (c),a");
    };
    for (size_t i = 0; i < m.ports.size(); i++) {
        if (!m.pages(i)) continue;
        if (m.whole) {
            emit(now);
            send(m.port_copy(i), m.ports[i].address);
            if (keep) emit("pop bc");
            return;
        }
        gather(8 * int(i) + 8, false);
        if (m.ports[i].base) emit("or " + fmt(m.ports[i].base));
        send(m.port_copy(i), m.ports[i].address);
    }
    gather(0, true);
    em("ld c,a", "ld a,(port_7ffd)", "and " + fmt(m.port_keep()), "or c");
    send("port_7ffd", 0x7FFD);
    if (keep) emit("pop bc");
}

void FnGen::s_withbank(Node* s, const vector<Slot*>& inh) {
    if (!C.machine->banks()) err("banks need \"target 128\" or a bigger machine");
    Val known = fold(s->a);
    int n = known ? int(known.round()) : VARIED;
    if (known && (n < 0 || n >= C.machine->banks())) err(cat("the ", C.machine->name, " has banks 0 to ", C.machine->banks() - 1));
    if (fn->bank != Decl::NONE && n != fn->bank)
        err(cat(fn->n, "() runs from bank ", fn->bank, "; mapping ", known ? cat("bank ", n) : "another bank", " would remove the code being executed. Move the function out of the bank block"));
    if (instack) err("switch banks outside the stack block");
    int old = bank;
    if (old == n && known) {
        depth++;
        block(s->body, inh);
        depth--;
        return;
    }
    auto safe = [&](const std::function<void()>& f) {
        if (C.isr_flips && mode == Mode::MAIN) masked(f);
        else f();
    };
    string saved; // where the number of the bank before is, if that is not a constant either
    if (old == VARIED) {
        Sym l = C.memlabel(label, {s}, sym("bank"));
        memslots.emplace_back(l, 1);
        saved = "(" + *l + ")";
        em("ld a," + bank_now(mode), "ld " + saved + ",a");
    }
    if (!known) {
        fits(s->a, T_u8, "the bank number");
        gen8(s->a);
        emit("ld " + bank_now(mode) + ",a");
    }
    depth++;
    safe([&] { known ? setbank(n, old) : mapbank(); });
    bank = n;
    block(s->body, inh);
    bank = old;
    line = s->line;
    if (old == VARIED) em("ld a," + saved, "ld " + bank_now(mode) + ",a");
    safe([&] { old == VARIED ? mapbank() : setbank(old, n); });
    depth--;
}

void FnGen::s_flip() {
    if (!C.machine->banks()) err("flip needs \"target 128\" or a bigger machine");
    auto go = [&] {
        em("ld a,(port_7ffd)", "xor 8", "ld (port_7ffd),a");
        if (C.machine->z80n) em("add a,a", "add a,a", "add a,a", "and $40", "nextreg $69,a");
        else if (C.machine->whole) { // $7FFD would change the bank too. This one is the number of the bank that is shown: 5 or 7
            em("rrca", "rrca", "and 2", "or 5");
            pageout("$01AF");
        } else pageout();
        em("ld a,(back_hi)", "xor $80", "ld (back_hi),a");
    };
    if (C.isr_flips && mode == Mode::MAIN) masked(go);
    else go();
}

void FnGen::s_stack(Node* s, const vector<Slot*>& inh) {
    if (instack) err("stack blocks do not nest");
    Sym l = C.memlabel(label, {s}, sym("sp"));
    memslots.emplace_back(l, 2);
    string save = cat("ld (", l, "),sp");
    masked([&] {
        point_stack(s->a, save);
        instack = true;
        block(s->body, inh);
        instack = false;
        emit(cat("ld sp,(", l, ")"));
    });
}

/** ld sp,address */
void FnGen::point_stack(Node* e, const string& save) {
    auto go = [&](const string& i) {
        if (!save.empty()) emit(save);
        emit(i);
    };
    if (auto k = symconst(e)) return go("ld sp," + *k);
    Loc p = pair_of(e);
    if (p == HL || is_idx(p)) return go(cat("ld sp,", p));
    Hold h = tmp16({HL});
    gen16(e, HL);
    go("ld sp,hl");
}

void FnGen::s_push(Node* s) {
    if (!instack) err("push only works inside a stack block");
    Loc p = pair_of(s->a);
    if (p != NOLOC) return emit(cat("push ", p));
    Hold h = tmp16();
    gen16(s->a, h);
    emit(cat("push ", h.l));
}

/** nextreg R, V: write a register of the ZX Spectrum Next */
void FnGen::s_nextreg(Node* s) {
    if (!C.machine->z80n) err("nextreg needs \"target next\"");
    int64_t reg = number(s->a, "the register");
    if (reg < 0 || reg > 255) err("registers have numbers from 0 to 255");
    if (reg == 0x56 || reg == 0x57) err("use \"with bank\" to map memory; a raw write would desynchronise what the program knows");
    if (Val v = fold(s->b)) return emit("nextreg " + fmt(reg) + "," + imm8(v));
    fits(s->b, T_u8, "the value");
    gen8(s->b);
    emit("nextreg " + fmt(reg) + ",a");
}

void FnGen::s_out(Node* s) {
    directcall(nullptr);
    Val p = fold(s->a);
    if (p && p.num() < 256) {
        gen8(s->b);
        return emit("out (" + fmt(p) + "),a");
    }
    bool paging = p && p.trunc() == 0x7FFD;
    for (size_t i = 0; p && i < C.machine->ports.size(); i++) paging |= C.machine->pages(i) && p.trunc() == C.machine->ports[i].address;
    if (paging)
        err("use \"with bank\" or \"flip\" to page; a raw write would desynchronise the port copy");
    if (p) {
        bool busy = !free(BC);
        if (busy && instack) no("out needs bc");
        gen8(s->b);
        if (busy) emit("push bc");
        em("ld bc," + fmt(p), "out (c),a");
        if (busy) emit("pop bc");
        return;
    }
    Hold h = tmp16({BC});
    gen16(s->a, BC);
    gen8(s->b);
    emit("out (c),a");
}

/** One pixel line down on the screen */
void FnGen::s_down(Node* s) {
    Node* x = name(s->line, s->n);
    Loc p = pair_of(x);
    if (!is16(typeof_(x))) err("down needs a screen pointer");
    if (is_idx(p)) no("down needs bc, de or hl");
    auto go = [&](Loc p) {
        Loc lo = lo_of(p), hi = hi_of(p);
        if (C.machine->z80n && !s->cell && p == HL) return emit("pixeldn");
        if (C.machine->z80n && !s->cell && p == DE) return em("ex de,hl", "pixeldn", "ex de,hl");
        emit(cat("inc ", hi));
        if (s->cell) return;
        string l = lab();
        em(cat("ld a,", hi), "and 7");
        emit("jr nz," + l, 7);
        double e0 = e;
        em(cat("ld a,", lo), "add a,$20", cat("ld ", lo, ",a"));
        emit("jr c," + l, 7);
        em(cat("ld a,", hi), "sub 8", cat("ld ", hi, ",a"));
        place(l);
        e = e0 + (e - e0) / 8 + 4;
    };
    if (p != NOLOC) return go(p);
    auto l = static_(x);
    Hold h = tmp16();
    emit(cat("ld ", h.l, ",(", *l, ")"));
    go(h);
    emit(cat("ld (", *l, "),", h.l));
}

/** Put values in the place of names: f gives the text for a word, or nothing to leave it */
static string words(const string& t, const std::function<const string*(string_view)>& f) {
    string o;
    size_t at = 0;
    each_word(t, [&](string_view w, size_t i) {
        const string* s = f(w);
        if (!s) return;
        o.append(t, at, i - at);
        o += *s;
        at = i + w.size();
    });
    return o + t.substr(at);
}

void FnGen::s_asm(Node* s) {
    dying.clear();
    vector<string> lines;
    for (auto& raw : split(*s->s, '\n'))
        for (auto& part : split(raw.substr(0, raw.find(';')), '|')) {
            string t = strip(part), o;
            for (size_t i = 0; i < t.size(); i++) // a quote now only means a shadow register
                if (t[i] == '\'' && i + 2 < t.size() && t[i + 2] == '\'' && !(i + 3 < t.size() && is_word(t[i + 3]))) o += std::to_string(uint8_t(t[i + 1])), i += 2;
                else o += t[i];
            if (!o.empty()) lines.push_back(o);
        }
    auto label_of = [](const string& t) { // the length of a label in front, or 0
        size_t i = 0;
        while (i < t.size() && is_word(t[i])) i++;
        return i && i < t.size() && t[i] == ':' ? i : 0;
    };
    vector<std::pair<string, string>> lab;
    for (auto& t : lines)
        if (size_t n = label_of(t)) lab.emplace_back(t.substr(0, n), cat(label, "_", t.substr(0, n), "_", nl));
    nl++;
    auto value = [&](const string& n) -> string {
        Sym id = sym(n);
        Entity g = lookup(id);
        if (g.k == Entity::SLOT) return g.slot->loc != MEM ? nm(g.slot->loc) : "(" + *g.slot->label + ")";
        if (g.k == Entity::INT) return std::to_string(g.v);
        if (g.k == Entity::FIXED) return *g.text;
        if (g.d->k == Decl::GLOBAL) {
            touch(g.d);
            return g.d->label;
        }
        if (g.d->k == Decl::CONST) return std::to_string(number(name(s->line, id)));
        if (g.d->k == Decl::FN) {
            InstP i = C.instance(g.d, mode, bank, line);
            clob |= i->clob;
            return i->label;
        }
        err("cannot use " + repr(n) + " in asm");
    };
    Regs hit = 0;
    bool backward = false;
    std::unordered_set<string> seen;
    for (string t : lines) {
        if (size_t n = label_of(t)) {
            string l = t.substr(0, n);
            for (auto i = lab.rbegin(); i != lab.rend(); ++i)
                if (i->first == l) {
                    place(i->second);
                    break;
                }
            seen.insert(l);
            t = strip(t.substr(n + 1));
        }
        if (t.empty()) continue;
        for (size_t i = 0; (i = t.find('{', i)) != t.npos;) {
            size_t j = i + 1;
            while (j < t.size() && is_word(t[j])) j++;
            if (j == i + 1 || j == t.size() || t[j] != '}') {
                i++;
                continue;
            }
            string v = value(t.substr(i + 1, j - i - 1));
            t.replace(i, j + 1 - i, v);
            i += v.size();
        }
        t = words(t, [&](string_view w) -> const string* {
            for (auto i = lab.rbegin(); i != lab.rend(); ++i)
                if (i->first == w) {
                    backward |= seen.count(i->first) > 0;
                    return &i->second;
                }
            return nullptr;
        });
        string c; // one space between words, none at commas
        for (char ch : t) {
            bool gap = isspace((unsigned char)ch);
            if (gap && !c.empty() && (c.back() == ' ' || c.back() == ',')) continue;
            if (ch == ',')
                while (!c.empty() && c.back() == ' ') c.pop_back();
            c += gap ? ' ' : ch;
        }
        size_t sp = c.find(' ');
        t = lower(c.substr(0, sp)) + (sp == c.npos ? "" : c.substr(sp));
        try {
            if (ins(t)->next && !C.machine->z80n) err("asm: only the ZX Spectrum Next has " + repr(t) + "; put it inside \"when MACHINE == NEXT\"");
            emit(t);
        } catch (OperandError&) {
            for (auto& m : memslots)
                if (t.find(*m.first) != t.npos) no("asm: " + repr(t) + " needs its local in a register");
            err("asm: cannot encode " + repr(t), s->line);
        }
        Regs r = writes(t);
        hit |= r;
        if (starts(t, "call")) clob |= r;
        for (const char* x : {"ldir", "lddr", "ldpirx", "cpir", "cpdr", "otir", "inir", "halt"}) backward |= starts(t, x);
    }
    if (backward && s->cost >= 0) {
        w += s->cost;
        e += s->cost;
    } else if (backward) {
        w = INF;
        if (why.empty()) why = cat("line ", s->line, ": asm block contains a loop");
    }
    for (auto& h : bound.v)
        if (hit & bit(h.r) && !(h.slot && names(s).has(h.slot->name))) no(cat("asm changes ", h.r, ", which holds ", h.name()));
}

void FnGen::s_draw(Node* s) {
    Decl* g = s->n ? C.globals.get(s->n) : nullptr;
    if (s->a || (g && g->k == Decl::SPRITE && g->loose)) {
        if (*s->mode != "mask" || !starts(*s->s, ">")) err("a loose sprite is drawn with: mask to BUFFER");
        if (s->b) err("a loose sprite has a single frame");
        Node* flip = s->e ? s->e : C.flips_used() ? num(s->line, 0) : nullptr;
        Sym f = C.loosefn(sym(s->s->substr(1)), flip, *this);
        Node* at = s->a ? s->a : name(s->line, sym(*s->n + "_data"));
        if (s->a)
            if (const Type* t = typeof_(at); !eq(t, T_u8ptr)) err("draw * needs a u8* to a loose sprite, this is " + tname(t));
        vector<Node*> args = {at, s->c, s->d};
        if (flip) args.push_back(flip);
        return call(::call(s->line, f, args));
    }
    if (!g || g->k != Decl::SPRITE) err(repr(*s->n) + " is not a sprite");
    if (s->e) err(*s->n + " is not loose, so it cannot be flipped here; use the mirrored option");
    Sym f = C.drawfn(g, s->mode, *s->s, *this);
    vector<Node*> args = {s->c, s->d};
    if (g->frames > 1) args.push_back(s->b ? s->b : num(s->line, 0));
    else if (s->b) err(*s->n + " has a single frame");
    call(::call(s->line, f, args));
}

void FnGen::s_print(Node* s) {
    int ln = s->line;
    const Type* t = typeof_(s->a);
    bool is_str = s->a->k == K::Str, text = is_str || is_ptr(t);
    Sym f = text ? S_print_str : S_print_num;
    Val v;
    if (!text) v = fold(s->a);
    Node* what = s->a;
    bool is_signed = is_i8(t) || is_i16(t) || (v && v.num() < 0);
    if (is_signed && v) what = num(ln, v.trunc() & 65535);
    vector<Node*> at = {::call(ln, sym(*s->s + "cell"), {s->b, s->c})};
    Decl* g = nullptr;
    if (s->to) {
        g = C.globals.get(s->to);
        if (!g || g->k != Decl::FONT) err(repr(*s->to) + " is not a font");
        touch(g);
        vector<uint32_t> need = letters(is_str ? *s->a->s : text ? "" : is_signed ? "0123456789 -" : "0123456789");
        std::sort(need.begin(), need.end());
        string missing;
        uint32_t before = 0;
        for (uint32_t c : need) {
            if (c != before && !(c == ' ' && !g->proportional) && std::find(g->has.begin(), g->has.end(), c) == g->has.end()) missing += utf8(c);
            before = c;
        }
        if (!missing.empty()) err("font " + *g->n + " has no " + repr(missing));
        if (!g->narrow) {
            if (s->pixel) at = {::call(ln, sym(*s->s + "scr"), {s->b, s->c})};
        } else if (s->pixel) at = {s->b, s->c};
        else at = {bin(ln, Op::SHL, s->b, num(ln, 3)), bin(ln, Op::SHL, s->c, num(ln, 3))};
    }
    if (s->e) {
        if (text) err("digits is for numbers, not for text");
        int64_t n = number(s->e, "the number of digits");
        if (n < 1 || n > 5) err("a number has 1 to 5 digits");
        at.push_back(num(ln, 5 - n)); // how many to leave out
    }
    if (s->d) at.push_back(s->d);
    if (s->to || s->e || s->d || is_signed) f = C.fontfn(g, f, s, is_signed);
    at.insert(at.begin(), what);
    call(::call(ln, f, at));
}
