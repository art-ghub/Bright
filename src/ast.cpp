#include "ast.h"

// ---- types
static const Type* basic(Type::K k) {
    Type* t = new Type{k};
    return t->same = t;
}
const Type *const T_u8 = basic(Type::U8), *const T_i8 = basic(Type::I8), *const T_u16 = basic(Type::U16), *const T_i16 = basic(Type::I16),
           *const T_num = basic(Type::NUM), *const T_u8ptr = t_ptr(T_u8);

const Type* t_ptr(const Type* el) {
    static std::unordered_map<const Type*, const Type*> all;
    const Type*& t = all[el];
    if (!t) {
        Type* x = new Type{Type::PTR, el};
        x->same = el->same == el ? x : t_ptr(el->same); // rehashing keeps t valid: references to elements are stable
        all[el] = x;
        return x;
    }
    return t;
}

const Type* t_arr(int64_t n, const Type* el) {
    static std::map<std::pair<int64_t, const Type*>, const Type*> all;
    auto i = all.find({n, el});
    if (i != all.end()) return i->second;
    Type* x = new Type{Type::ARR, el, n};
    x->same = el->same == el ? x : t_arr(n, el->same);
    return all[{n, el}] = x;
}

const Type* t_fn(const vector<const Type*>& ps, const Type* ret) {
    static std::map<std::pair<vector<const Type*>, const Type*>, const Type*> all;
    auto i = all.find({ps, ret});
    if (i != all.end()) return i->second;
    Type* x = new Type{Type::FN};
    x->ps = ps;
    x->ret = ret;
    vector<const Type*> same;
    for (auto p : ps) same.push_back(p->same);
    const Type* r = ret ? ret->same : nullptr;
    x->same = same == ps && r == ret ? x : t_fn(same, r);
    return all[{ps, ret}] = x;
}

static const Type* named(Type::K k, Sym name) {
    static std::map<std::pair<int, Sym>, const Type*> all;
    const Type*& t = all[{k, name}];
    if (!t) {
        Type* x = new Type{k};
        x->name = name;
        x->same = k == Type::BITS ? T_u8 : x;
        t = x;
    }
    return t;
}
const Type* t_struct(Sym name) { return named(Type::STRUCT, name); }
const Type* t_bits(Sym name) { return named(Type::BITS, name); }

string tname(const Type* t) {
    if (!t) return "nothing";
    switch (t->k) {
        case Type::U8: return "u8";
        case Type::I8: return "i8";
        case Type::U16: return "u16";
        case Type::I16: return "i16";
        case Type::NUM: return "num";
        case Type::BITS: case Type::STRUCT: return *t->name;
        case Type::PTR: return is_fn(t) ? tname(t->el) : tname(t->el) + "*";
        case Type::FN: {
            string s = "fn(";
            for (size_t i = 0; i < t->ps.size(); i++) s += (i ? ", " : "") + tname(t->ps[i]);
            return s + ")" + (t->ret ? " -> " + tname(t->ret) : "");
        }
        case Type::ARR: {
            string dims;
            for (; is_arr(t); t = t->el) dims += t->dim ? "[...]" : cat("[", t->n, "]");
            return tname(t) + dims;
        }
    }
    return "";
}

Val wrap(const Type* t, Val v) {
    if (!t || t->k == Type::NUM || !v || !v.whole()) return v;
    int n = is8(t) ? 8 : 16;
    int64_t x = v.trunc() & ((1 << n) - 1);
    return Val::of(((t->k == Type::I8 || t->k == Type::I16) && x >> (n - 1)) ? x - (1 << n) : x);
}

// ---- nodes
const char* const OP_TEXT[] = {"", "+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>", "==", "!=", "<", ">", "<=", ">=", "&&", "||", "!", "~"};
const char* const KIND[] = {"Num",   "Str",    "Name",   "Call",   "Index", "Field",  "Un",     "Bin",      "Ref",    "Deref", "List",
                            "Sym",   "Lam",    "Incbin", "Range",  "Var",   "LConst", "Assign", "Expr",     "If",     "Match", "While",
                            "Repeat", "Unroll", "For",    "Each",   "Break", "Continue", "Return", "Give",   "Critical", "Exact", "WithBank", "Stack",
                            "Push",  "Wait",   "Flip",   "Out",    "NextReg", "Down",  "Asm",    "Draw",   "Print",    "Block",  "Assert", "Poison"};

Arena forever, scratch;
Arena* arena = &forever;
constexpr size_t CHUNK = 1 << 20;

void* Arena::get(size_t n) {
    n = (n + 15) & ~size_t(15);
    if (chunks.empty()) chunks.emplace_back(new char[CHUNK]);
    if (n > CHUNK) { // a very long list: on its own, for good
        chunks.insert(chunks.begin() + chunk, std::unique_ptr<char[]>(new char[n]));
        return chunks[chunk++].get();
    }
    if (pos + n > CHUNK) {
        if (++chunk == chunks.size()) chunks.emplace_back(new char[CHUNK]);
        pos = 0;
    }
    void* p = chunks[chunk].get() + pos;
    pos += n;
    return p;
}

Names* Arena::names() {
    sets.push_back(new Names);
    return sets.back();
}

void Arena::back(const Mark& m) {
    chunk = m.chunk;
    pos = m.pos;
    for (size_t i = m.sets; i < sets.size(); i++) delete sets[i];
    sets.resize(m.sets);
}

Node* mk(K k, int line) {
    static_assert(std::is_trivially_destructible_v<Node>);
    Node* n = new (arena->get(sizeof(Node))) Node();
    n->k = k;
    n->line = line;
    n->temp = arena == &scratch;
    return n;
}
Node* num(int line, Val v) {
    Node* n = mk(K::Num, line);
    n->v = v;
    return n;
}
Node* num(int line, int64_t v) { return num(line, Val::of(v)); }
Node* name(int line, Sym s) {
    Node* n = mk(K::Name, line);
    n->n = s;
    return n;
}
Node* bin(int line, Op op, Node* a, Node* b) {
    Node* n = mk(K::Bin, line);
    n->op = op, n->a = a, n->b = b;
    return n;
}
Node* unary(K k, int line, Node* a) {
    Node* n = mk(k, line);
    n->a = a;
    return n;
}
List* list(const vector<Node*>& v) {
    List* l = new (arena->get(sizeof(List))) List;
    l->n = int(v.size());
    l->v = static_cast<Node**>(arena->get(sizeof(Node*) * v.size() + 1));
    std::copy(v.begin(), v.end(), l->v);
    return l;
}
Node* call(int line, Sym f, const vector<Node*>& args) {
    Node* n = mk(K::Call, line);
    n->n = f;
    n->args = list(args);
    return n;
}
Node* call(int line, Sym f, std::initializer_list<Node*> args) { return call(line, f, vector<Node*>(args)); }
Node* field(int line, Node* a, Sym f) {
    Node* n = unary(K::Field, line, a);
    n->n = f;
    return n;
}
Node* index(int line, Node* a, Node* i) {
    Node* n = unary(K::Index, line, a);
    n->b = i;
    return n;
}
Node* assign(int line, Node* l, Op op, Node* r) {
    Node* n = unary(K::Assign, line, l);
    n->op = op, n->b = r;
    return n;
}

List* copy(const List* l) {
    if (!l) return nullptr;
    vector<Node*> v;
    for (Node* n : *l) v.push_back(copy(n));
    return list(v);
}

Node* copy(const Node* n) {
    if (!n) return nullptr;
    Node* c = new (arena->get(sizeof(Node))) Node(*n);
    c->temp = arena == &scratch;
    c->names = nullptr;
    c->a = copy(n->a), c->b = copy(n->b), c->c = copy(n->c), c->d = copy(n->d), c->e = copy(n->e), c->f = copy(n->f);
    c->args = copy(n->args), c->body = copy(n->body), c->other = copy(n->other);
    if (n->cases) {
        c->cases = static_cast<Case*>(arena->get(sizeof(Case) * n->ncases));
        for (int i = 0; i < n->ncases; i++) c->cases[i] = {copy(n->cases[i].values), copy(n->cases[i].body)};
    }
    return c;
}

// ---- walking
const Names& names(const Node* n) {
    if (n->names) return *n->names;
    Names* r = (n->temp ? scratch : forever).names();
    if (n->k == K::Asm)
        for (size_t i = 0; (i = n->s->find('{', i)) != string::npos;) {
            size_t b = ++i;
            while (i < n->s->size() && is_word((*n->s)[i])) i++;
            if (i > b) r->add(sym(string_view(*n->s).substr(b, i - b)));
        }
    if (n->k == K::Name || n->k == K::Down) r->add(n->n);
    struct {
        Names* r;
        void operator()(const Node* x) { r->add(names(x)); }
        void operator()(const List* l) {
            for (Node* x : *l) r->add(names(x));
        }
    } go{r};
    parts(n, go);
    const_cast<Node*>(n)->names = r;
    return *r;
}

Names names(const List* l) {
    Names r;
    for (Node* x : *l) r.add(names(x));
    return r;
}

void walk(const Type* t, const Visit& f) {
    if (!t) return;
    if (t->dim) walk(t->dim, f);
    walk(t->el, f);
    for (auto p : t->ps) walk(p, f);
    walk(t->ret, f);
}

struct Walk {
    const Visit& f;
    void operator()(Node* n) { walk(n, f); }
    void operator()(const List* l) { walk(l, f); }
};
void walk(Node* n, const Visit& f) {
    if (!n) return;
    f(n);
    if (n->k == K::Var) walk(n->ty, f);
    parts(n, Walk{f});
}
void walk(const List* l, const Visit& f) {
    if (l)
        for (Node* n : *l) walk(n, f);
}

static bool is_loop(const Node* n) { return n->k == K::For || n->k == K::Each || n->k == K::Repeat || n->k == K::Unroll; }

void outside(Node* n, const Visit& f, const Names& own) {
    if (!n || (n->k == K::Name && own.has(n->n))) return;
    f(n);
    if (n->k == K::Var) walk(n->ty, [&](Node* x) {
        if (x->k != K::Name || !own.has(x->n)) f(x);
    });
    struct {
        const Visit& f;
        const Names& own;
        const Node* n;
        void operator()(Node* x) { outside(x, f, own); }
        void operator()(const List* l) {
            if (l == n->body && is_loop(n) && n->n) {
                Names more = own;
                more.add(n->n);
                outside(l, f, more);
            } else outside(l, f, own);
        }
    } go{f, own, n};
    parts(n, go);
}
void outside(const List* l, const Visit& f, Names own) {
    if (!l) return;
    for (Node* n : *l) {
        outside(n, f, own);
        if (n->k == K::Var || n->k == K::LConst) own.add(n->n); // known from the next statement of the block on
    }
}

void outer_nodes(Decl* d, const Visit& f) {
    if (d->k == Decl::FN) {
        Names own;
        for (auto& p : d->ps) own.add(p.n);
        outside(d->body, f, own);
        return;
    }
    outside(d->init, f, {});
    outside(d->e, f, {});
}

static void changes(const Node* n, Names& r, bool own_value) {
    if (n->k == K::Assign) {
        const Node* l = n->a;
        if (own_value) {
            if (l->k == K::Field && (l->n == S_lo || l->n == S_hi)) l = l->a;
        } else
            while (l->k == K::Field || l->k == K::Index) l = l->a;
        if (l->k == K::Name) r.add(l->n);
    }
    if (n->k == K::Deref && n->post && n->a->k == K::Name) r.add(n->a->n);
    if (n->k == K::Down) r.add(n->n);
    if (n->k == K::Asm) r.add(names(n));
}
Names assigned(const List* body) {
    Names r;
    walk(body, [&](Node* n) { changes(n, r, false); });
    return r;
}
Names rebound(const List* body) {
    Names r;
    walk(body, [&](Node* n) { changes(n, r, true); });
    return r;
}
Names loop_names(const List* body) {
    Names r;
    walk(body, [&](Node* n) {
        if (is_loop(n) && n->n) r.add(n->n);
    });
    return r;
}
Names var_names(const List* body) {
    Names r;
    walk(body, [&](Node* n) {
        if (n->k == K::Var || n->k == K::LConst) r.add(n->n);
    });
    return r;
}
