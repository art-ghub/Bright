// The syntax tree, the types, and the parser.
#pragma once
#include "base.h"

// ---- types
struct Node;
struct Type {
    enum K : uint8_t { U8, I8, U16, I16, NUM, BITS, PTR, ARR, FN, STRUCT } k; // NUM: a constant without a type of its own
    const Type* el = nullptr;    // of a pointer or array
    int64_t n = -1;              // elements; -1: count them
    Node* dim = nullptr;         // the size as it is written, until it is resolved
    Sym name = nullptr;          // of a struct, or of the bits in a u8
    vector<const Type*> ps = {}; // of a function
    const Type* ret = nullptr;
    const Type* same = nullptr;  // equal types have the same one here: named bits are equal to u8
};
extern const Type *const T_u8, *const T_i8, *const T_u16, *const T_i16, *const T_num, *const T_u8ptr;
const Type* t_ptr(const Type* el);
const Type* t_arr(int64_t n, const Type* el);
const Type* t_fn(const vector<const Type*>& ps, const Type* ret);
const Type* t_struct(Sym name);
const Type* t_bits(Sym name);

inline bool eq(const Type* a, const Type* b) { return a == b || (a && b && a->same == b->same); }
inline bool is8(const Type* t) { return t && (t->k == Type::U8 || t->k == Type::I8 || t->k == Type::BITS); }
inline bool is_u8(const Type* t) { return t && (t->k == Type::U8 || t->k == Type::BITS); }
inline bool is_i8(const Type* t) { return t && t->k == Type::I8; }
inline bool is_i16(const Type* t) { return t && t->k == Type::I16; }
inline bool is_ptr(const Type* t) { return t && t->k == Type::PTR; }
inline bool is_arr(const Type* t) { return t && t->k == Type::ARR; }
inline bool is_struct(const Type* t) { return t && t->k == Type::STRUCT; }
inline bool is_fn(const Type* t) { return is_ptr(t) && t->el->k == Type::FN; }
inline bool is_structptr(const Type* t) { return is_ptr(t) && is_struct(t->el); }
inline bool is16(const Type* t) { return t && (t->k == Type::U16 || t->k == Type::I16 || t->k == Type::PTR || t->k == Type::ARR); }
string tname(const Type* t); // as it is written in the source
Val wrap(const Type* t, Val v); // constants of a declared type wrap like the hardware would

// ---- nodes
enum class Op : uint8_t { NO, ADD, SUB, MUL, DIV, MOD, AND, OR, XOR, SHL, SHR, EQ, NE, LT, GT, LE, GE, LAND, LOR, NOT, INV };
extern const char* const OP_TEXT[];
inline string text(Op o) { return OP_TEXT[int(o)]; }
inline bool is_cmp(Op o) { return o >= Op::EQ && o <= Op::GE; }
inline bool is_logic(Op o) { return o == Op::LAND || o == Op::LOR; }
inline bool is_comm(Op o) { return o == Op::ADD || o == Op::AND || o == Op::OR || o == Op::XOR; }
inline bool is_bitop(Op o) { return o == Op::AND || o == Op::OR || o == Op::XOR; }

enum class K : uint8_t {
    // expressions
    Num, Str, Name, Call, Index, Field, Un, Bin, Ref, Deref, List, Sym, Lam, Incbin, Range,
    // statements
    Var, LConst, Assign, Expr, If, Match, While, Repeat, Unroll, For, Each, Break, Continue, Return, Give, Critical, Exact,
    WithBank, Stack, Push, Wait, Flip, Out, NextReg, Down, Asm, Draw, Print, Block, Assert, Poison
};
extern const char* const KIND[];

struct After;
/** Statements or arguments */
struct List {
    Node** v = nullptr;
    int n = 0;
    After* after = nullptr; // what the block mentions after each statement, once it is known
    Node** begin() const { return v; }
    Node** end() const { return v + n; }
    Node*& operator[](int i) const { return v[i]; }
};
struct After {
    Names all;
    vector<Names> of;
};

struct Case {
    List* values;
    List* body;
};

struct Node {
    K k;
    Op op = Op::NO;
    Loc reg = NOLOC;       // "in hl"
    bool temp = false;     // lives only as long as one attempt to compile a function
    bool post = false;     // *p++
    bool inc = false;      // x++
    bool cell = false;     // down p in cell
    bool pixel = false;    // print at pixel
    bool bits_done = false;
    int line = 0;
    Sym n = nullptr;       // a name: of a variable, a function, a field, a loop variable, a sprite, a symbol
    Sym to = nullptr;      // of the loop that break or continue is about; of the font of print
    Sym label = nullptr;   // in front of a loop
    Sym s = nullptr;       // text: a string, assembly, a file name, a message; the back buffer of draw and print
    Sym mode = nullptr;    // of draw
    Val v;
    double cost = -1;      // of an asm block with a loop
    // parts, in the order in which they are visited
    Node *a = nullptr, *b = nullptr, *c = nullptr, *d = nullptr, *e = nullptr, *f = nullptr;
    List *args = nullptr, *body = nullptr, *other = nullptr;
    Case* cases = nullptr;
    int ncases = 0;
    const Type* ty = nullptr;
    const Names* names = nullptr; // mentioned below here
};
/*  Which part is what:
    Bin a op b      Un op a       Ref a        Deref a           Index a[b]    Field a.n     Call n(args), or a(args)
    List args       Lam |n| a     Range a..b   Var n: ty = a     LConst n = a  Assign a = b  Expr a
    If a body other       Match a cases other   While a bound b   Repeat a bound b as n      Unroll a as n
    For n in a..b step c  Each n in a           Return a          Give a       WithBank a    Stack a       Exact a       Wait until a
    Push a          Out or NextReg a, b      Down n       Draw n or *a, frame b, at c, d, flip e        Assert a, s
    Print a at b, c colour d digits e font "to" */

/** Memory for nodes. What an attempt makes is forgotten when it is over. */
class Arena {
    vector<std::unique_ptr<char[]>> chunks;
    size_t chunk = 0, pos = 0;
    vector<Names*> sets;

public:
    struct Mark {
        size_t chunk, pos, sets;
    };
    void* get(size_t n);
    Names* names();
    Mark mark() const { return {chunk, pos, sets.size()}; }
    void back(const Mark& m);
};
extern Arena forever, scratch;
extern Arena* arena; // where new nodes go
/** New nodes stay for good while this exists */
struct Keep {
    Arena* old = arena;
    Keep() { arena = &forever; }
    ~Keep() { arena = old; }
};

Node* mk(K k, int line);
Node* num(int line, int64_t v);
Node* num(int line, Val v);
Node* name(int line, Sym n);
Node* bin(int line, Op op, Node* a, Node* b);
Node* unary(K k, int line, Node* a); // Ref, Expr, Give, Push
Node* call(int line, Sym f, std::initializer_list<Node*> args);
Node* call(int line, Sym f, const vector<Node*>& args);
Node* field(int line, Node* a, Sym f);
Node* index(int line, Node* a, Node* i);
Node* assign(int line, Node* l, Op op, Node* r);
List* list(const vector<Node*>& v);
Node* copy(const Node* n); // with everything below it
List* copy(const List* l);

const Names& names(const Node* n); // all identifiers mentioned below a node, used for liveness
Names names(const List* l);

// ---- declarations
struct Param {
    Sym n;
    int line;
    const Type* ty;
    Loc reg;
};
struct Item {
    Sym n;
    int line;
    Node* e;            // its value
    Node* hi = nullptr; // the end of a range of memory
    bool off = false;   // "interrupts off"
};
struct Glyphs { // letters of a font, side by side
    int line;
    string letters;
    vector<string> rows;
};
enum class Layout : uint8_t { NO, ALIGN, SPLIT };

struct Decl {
    enum K : uint8_t { FN, GLOBAL, CONST, SPRITE, FONT, STRUCT, ENUM, BITS, TARGET, RAM, WHEN, IMPORT, MEMORY, ASSERT } k;
    int line = 0;
    Sym n = nullptr;
    const SrcFile* file = nullptr;
    int bank = NONE;
    int banks = 1; // more: every one of so many banks has this at the same address
    static constexpr int NONE = -1;
    // var and table
    const Type* ty = nullptr;
    Node *init = nullptr, *at = nullptr;
    bool ro = false, on_page = false, page = false;
    Layout layout = Layout::NO;
    string label;            // once it is settled
    int64_t addr = -1;       // if it is fixed
    bool has_raw = false;
    vector<uint8_t> raw;     // the bytes themselves
    int whole = 0;           // so many bytes must not cross a page
    // const, assert, when
    Node* e = nullptr;
    Sym in_enum = nullptr;
    Sym text = nullptr;      // of assert and import
    vector<Decl*> yes, no;
    // fn
    vector<Param> ps;
    const Type* ret = nullptr;
    Node* budget = nullptr;
    List* body = nullptr;
    bool irq = false, inl = false;
    signed char needs_mode = -1, needs_bank = -1; // does its code depend on them? -1: not known yet
    vector<const Type*> ps_ty;
    vector<Loc> brought;     // the registers of the arguments in calls through a pointer
    bool taken = false;      // its address is used
    std::unique_ptr<Names> changing;
    // sprite and font
    int w = 0, h = 0, shifts = 1, frames = 1, bw = 0, size = 0, first = 0;
    bool masked = false, mirrored = false, loose = false, proportional = false, narrow = false;
    vector<string> rows;
    vector<Glyphs> groups;
    bool from_file = false;
    vector<uint32_t> has;    // the letters it has
    // struct, enum, bits, memory, target
    vector<std::pair<Sym, const Type*>> fs;
    vector<Item> items;
    vector<std::pair<Sym, int>> bit_at;
    vector<string> targets;
};
inline bool can_have_bank(const Decl* d) {
    return d->k == Decl::GLOBAL || d->k == Decl::SPRITE || d->k == Decl::FONT || d->k == Decl::FN || d->k == Decl::IMPORT || d->k == Decl::WHEN;
}

// ---- walking over the tree
template <class F> void parts(const Node* n, F&& f) { // f(node) for each part, f(list) for each list, in order
    if (n->a) f(n->a);
    if (n->b) f(n->b);
    if (n->c) f(n->c);
    if (n->d) f(n->d);
    if (n->e) f(n->e);
    if (n->f) f(n->f);
    if (n->args) f(n->args);
    for (int i = 0; i < n->ncases; i++) f(n->cases[i].values), f(n->cases[i].body);
    if (n->body) f(n->body);
    if (n->other) f(n->other);
}
using Visit = std::function<void(Node*)>;
void walk(const Type* t, const Visit& f); // the sizes of arrays
void walk(Node* n, const Visit& f);       // the node and all nodes below it
void walk(const List* l, const Visit& f);
/** The same, without the names that stand for locals. own: the locals that are known here. */
void outside(Node* n, const Visit& f, const Names& own);
void outside(const List* l, const Visit& f, Names own);
void outer_nodes(Decl* d, const Visit& f); // of a declaration
Names assigned(const List* body);  // names that a piece of code assigns to
Names rebound(const List* body);   // names whose own value changes; p.x = 1 or p[2] = 1 does not change p
Names loop_names(const List* body);
Names var_names(const List* body);

// ---- the parser
/** With a list for errors, parsing goes on after a mistake and puts every one in it */
vector<Decl*> parse(const string& src, vector<std::pair<int, string>>* errors = nullptr);
Node* parse_expr(const string& src);
