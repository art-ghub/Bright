// Lexer and parser.
#include "ast.h"
#include <algorithm>

namespace {

struct Token {
    char k; // i(dentifier), n(umber), s(tring), o(perator), l(ine end), e(nd), a(ssembly)
    Sym t;
    int line;
    Val v = {};
};

const std::unordered_set<string_view> DECLARATIONS = {"target", "ram", "when",  "memory", "import", "const", "enum",      "bits",   "var", "table",
                                                      "struct", "sprite", "font",   "bank",   "interrupt", "inline", "fn",  "assert"};

bool digit(char c) { return c >= '0' && c <= '9'; }
bool hexdigit(char c) { return digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

Val number(string_view t) {
    string s = replace(string(t), "_", "");
    if (s[0] == '$') return Val::of(strtoll(s.c_str() + 1, nullptr, 16));
    if (s.find('.') != s.npos) return Val::real(strtod(s.c_str(), nullptr));
    if (starts(s, "0x")) return Val::of(strtoll(s.c_str() + 2, nullptr, 16));
    if (starts(s, "0b")) return Val::of(strtoll(s.c_str() + 2, nullptr, 2));
    return Val::of(strtoll(s.c_str(), nullptr, 10));
}

/** The token at a place in the source: its kind (w for a space, 0 if there is none) and length */
char scan(string_view s, size_t p, size_t& n) {
    char c = s[p];
    auto at = [&](size_t i) { return p + i < s.size() ? s[p + i] : '\0'; };
    n = 0;
    if (c == ' ' || c == '\t' || c == '\r') {
        while (at(n) == ' ' || at(n) == '\t' || at(n) == '\r') n++;
        return 'w';
    }
    if (c == '/' && at(1) == '/') {
        size_t e = s.find('\n', p);
        n = (e == s.npos ? s.size() : e) - p;
        return 'w';
    }
    if (c == '\n') return n = 1, 'l';
    if (c == '"') {
        size_t e = s.find_first_of("\"\n", p + 1);
        if (e != s.npos && s[e] == '"') return n = e + 1 - p, 's';
        return 0;
    }
    if (c == '\'') {
        size_t e = p + 2;
        while (e < s.size() && (s[e] & 0xC0) == 0x80) e++; // one letter, however many bytes
        if (e < s.size() && s[e] == '\'' && at(1) != '\'' && at(1) != '\n') return n = e + 1 - p, 'c';
        return 0;
    }
    if (c == '$' && (hexdigit(at(1)) || at(1) == '_')) {
        for (n = 1; hexdigit(at(n)) || at(n) == '_';) n++;
        return 'n';
    }
    if (c == '0' && at(1) == 'x' && (hexdigit(at(2)) || at(2) == '_')) {
        for (n = 2; hexdigit(at(n)) || at(n) == '_';) n++;
        return 'n';
    }
    if (c == '0' && at(1) == 'b' && (at(2) == '0' || at(2) == '1' || at(2) == '_')) {
        for (n = 2; at(n) == '0' || at(n) == '1' || at(n) == '_';) n++;
        return 'n';
    }
    if (digit(c)) {
        while (digit(at(n)) || at(n) == '_') n++;
        if (at(n) == '.' && digit(at(n + 1)))
            for (n++; digit(at(n));) n++;
        return 'n';
    }
    if (is_word(c) && !(c & 0x80)) {
        while (is_word(at(n))) n++;
        return 'i';
    }
    for (const char* o : {"..", "++", "<<=", ">>=", "<<", ">>", "->", "==", "!=", "<=", ">=", "&&", "||", "-=", "+=", "&=", "|=", "^="})
        if (starts(s.substr(p), o)) return n = strlen(o), 'o';
    if (strchr("-+*/%&|^~!<>=(){}[],.:;@", c)) return n = 1, 'o';
    return 0;
}

const vector<vector<Op>> LEVELS = {{Op::LOR}, {Op::LAND}, {Op::EQ, Op::NE, Op::LT, Op::GT, Op::LE, Op::GE}, {Op::OR}, {Op::XOR}, {Op::AND},
                                   {Op::SHL, Op::SHR}, {Op::ADD, Op::SUB}, {Op::MUL, Op::DIV, Op::MOD}};

class Parser {
    vector<std::pair<int, string>>* errors;
    std::unordered_set<int> fresh; // lines where a declaration starts
    vector<Token> t;
    int i = 0;

    void lex(const string& src) {
        size_t pos = 0;
        int line = 1, depth = 0;
        auto add = [&](char k, string_view s) { t.push_back({k, sym(s), line}); };
        while (pos < src.size()) {
            size_t n;
            char k = scan(src, pos, n);
            if (!k) {
                size_t e = pos + 1;
                while (e < src.size() && (src[e] & 0xC0) == 0x80) e++;
                string m = "unexpected character " + repr(string_view(src).substr(pos, e - pos));
                if (!errors) throw CompileError{line, m};
                errors->emplace_back(line, m);
                pos = e;
                continue;
            }
            string_view s = string_view(src).substr(pos, n);
            char next = pos + n < src.size() ? src[pos + n] : ' ';
            if (k == 'i' && DECLARATIONS.count(s) && (pos == 0 || src[pos - 1] == '\n') && (next == ' ' || next == '\t')) {
                fresh.insert(line);
                depth = 0;
                if (!t.empty() && t.back().k != 'l') t.push_back({'l', sym("\n"), t.back().line});
            }
            pos += n;
            if (k == 'w') continue;
            if (k == 'l') {
                if (!depth && !t.empty() && t.back().k != 'l') {
                    const string& l = *t.back().t;
                    if (t.back().k != 'o' || l == ")" || l == "]" || l == "}" || l == "++") add('l', "\n");
                }
                line++;
                continue;
            }
            if (k == 'i' && s == "asm") {
                size_t b = src.find('{', pos);
                if (b == src.npos) throw CompileError{line, "unterminated asm block"};
                size_t e = b + 1;
                for (int d = 1; d; e++) {
                    if (e >= src.size()) throw CompileError{line, "unterminated asm block"};
                    d += (src[e] == '{') - (src[e] == '}');
                }
                string_view body = string_view(src).substr(b + 1, e - b - 2);
                add('a', body);
                line += int(std::count(body.begin(), body.end(), '\n'));
                pos = e;
                continue;
            }
            if (k == 'n') t.push_back({'n', sym(s), line, number(s)});
            else if (k == 's') add('s', s.substr(1, s.size() - 2));
            else if (k == 'c') t.push_back({'n', sym(s), line, Val::of(letters(s.substr(1, s.size() - 2))[0])});
            else {
                if (s == "(" || s == "[") depth++;
                if (s == ")" || s == "]") depth = std::max(0, depth - 1);
                if (s == ";") add('l', "\n");
                else add(k, s);
            }
        }
        add('l', "\n");
        add('e', "");
    }

    const Token& tok() const { return t[i]; }
    int line() const { return t[i].line; }
    bool starting(bool inside = false) const {
        const string& s = *tok().t;
        if (inside && (s == "var" || s == "const" || s == "assert")) return false;
        return tok().k == 'i' && fresh.count(line()) && (i == 0 || t[i - 1].line < line());
    }
    string found() const {
        switch (tok().k) {
            case 'l': return "the end of the line";
            case 'e': return "the end of the file";
            case 'n': return tok().v.text();
            default: return repr(*tok().t);
        }
    }
    [[noreturn]] void err(const string& m) const { throw CompileError{line(), m}; }
    bool at(string_view v) const { return (tok().k == 'i' || tok().k == 'o') && *tok().t == v; }
    bool accept(string_view v) {
        if (!at(v)) return false;
        i++;
        return true;
    }
    void expect(string_view v) {
        if (!accept(v)) err("expected " + repr(v) + ", found " + found());
    }
    Sym ident() {
        if (tok().k != 'i') err("expected a name, found " + found());
        return t[i++].t;
    }
    int number_(const string& what) {
        if (tok().k != 'n' || tok().v.k != 'i') err(what + " must be a whole number, found " + found());
        return int(t[i++].v.i);
    }
    Sym text(const string& what) {
        if (tok().k != 's') err(what);
        return t[i++].t;
    }
    void nls() {
        while (tok().k == 'l') i++;
    }
    void endl() {
        if (at("}")) return;
        if (tok().k != 'l' && tok().k != 'e') err("unexpected " + found());
        nls();
    }

    // ---- types
    static const Type* basic(Sym n) {
        return n == S_u8 || n == S_bool ? T_u8 : n == S_i8 ? T_i8 : n == S_u16 ? T_u16 : n == S_i16 ? T_i16 : t_struct(n);
    }
    const Type* type() {
        if (at("[") || at("*")) err("* and [size] come after the type: u16*, u8[20], u16*[20]");
        Sym n = ident();
        const Type* y = *n == "fn" ? fn_type() : basic(n);
        for (;;) {
            int ln = line();
            if (accept("*")) {
                y = pointer(y);
                // the lexer joins lines after an operator, but here the star ends the declaration
                if (line() > ln && tok().k != 'l' && tok().k != 'e' && !at(")")) t.insert(t.begin() + i, Token{'l', sym("\n"), ln});
            } else if (at("[")) {
                vector<Node*> dims;
                while (accept("[")) {
                    dims.push_back(accept("_") ? nullptr : expr());
                    expect("]");
                }
                for (size_t d = dims.size(); d--;) {
                    Type* a = new Type{Type::ARR, y};
                    a->dim = dims[d];
                    y = a->same = a;
                }
            } else return y;
        }
    }
    static bool settled(const Type* y) {
        if (!y) return true;
        if (y->k == Type::ARR) return false;
        for (auto p : y->ps)
            if (!settled(p)) return false;
        return settled(y->el) && settled(y->ret);
    }
    static const Type* pointer(const Type* y) {
        if (settled(y)) return t_ptr(y);
        Type* p = new Type{Type::PTR, y};
        return p->same = p;
    }
    const Type* fn_type() {
        expect("(");
        vector<const Type*> ps;
        while (!accept(")")) {
            if (tok().k == 'i' && t[i + 1].k == 'o' && *t[i + 1].t == ":") i += 2; // a name, for the reader
            ps.push_back(type());
            if (!accept(",")) {
                expect(")");
                break;
            }
        }
        const Type* ret = nullptr;
        if (accept("->")) {
            ret = basic(ident());
            while (accept("*")) ret = t_ptr(ret);
        }
        Type* f = new Type{Type::FN};
        f->ps = ps;
        f->ret = ret;
        f->same = f;
        return pointer(settled(f) ? t_fn(ps, ret) : f);
    }

    // ---- expressions
    Node* expr(size_t level = 0) {
        if (level == LEVELS.size()) return prefix();
        Node* a = expr(level + 1);
        for (;;) {
            Op op = Op::NO;
            if (tok().k == 'o')
                for (Op o : LEVELS[level])
                    if (*tok().t == OP_TEXT[int(o)]) op = o;
            if (op == Op::NO) return a;
            int ln = line();
            i++;
            a = bin(ln, op, a, expr(level + 1));
        }
    }
    Node* prefix() {
        int ln = line();
        for (auto [s, op] : {std::pair{"-", Op::SUB}, {"~", Op::INV}, {"!", Op::NOT}})
            if (accept(s)) {
                Node* n = unary(K::Un, ln, prefix());
                n->op = op;
                return n;
            }
        if (accept("&")) return unary(K::Ref, ln, prefix());
        if (accept("*")) {
            Node* n = unary(K::Deref, ln, prefix());
            n->post = accept("++");
            return n;
        }
        return postfix();
    }
    vector<Node*> until(string_view close) {
        vector<Node*> v;
        while (!accept(close)) {
            v.push_back(expr());
            if (!accept(",")) {
                expect(close);
                break;
            }
        }
        return v;
    }
    Node* postfix() {
        int ln = line();
        Node* e;
        if (tok().k == 'n') e = num(ln, t[i++].v);
        else if (tok().k == 's') {
            e = mk(K::Str, ln);
            e->s = t[i++].t;
        } else if (accept("(")) {
            e = expr();
            expect(")");
        } else if (accept("[")) {
            e = mk(K::List, ln);
            e->args = list(until("]"));
            return e;
        } else if (tok().k == 'i') e = name(ln, t[i++].t);
        else err("expected an expression, found " + found());
        for (;;) {
            ln = line();
            if (accept("(")) {
                vector<Node*> args = until(")");
                Node* c = call(ln, e->k == K::Name ? e->n : S_empty, args);
                if (e->k != K::Name) c->a = e; // through a pointer
                e = c;
            } else if (accept("[")) {
                Node* x = expr();
                expect("]");
                e = index(ln, e, x);
            } else if (accept(".")) e = field(ln, e, ident());
            else return e;
        }
    }

    // ---- declarations
    Decl* make(Decl::K k, int ln, int bank = Decl::NONE) {
        Decl* d = new Decl();
        d->k = k;
        d->line = ln;
        d->bank = bank;
        return d;
    }
    vector<Item> items() {
        vector<Item> v;
        while (!accept("}")) {
            int il = line();
            Sym n = ident();
            v.push_back({n, il, accept("=") ? expr() : nullptr});
            if (!accept(",") && tok().k != 'l' && !at("}")) err("expected ',' or '}', found " + found());
            nls();
        }
        return v;
    }
    vector<Decl*> decl(int bank) {
        int ln = line();
        string w = *ident();
        if (w == "target") {
            Decl* d = make(Decl::TARGET, ln);
            do {
                d->targets.push_back(tok().k == 'n' ? tok().v.text() : *tok().t);
                i++;
            } while (accept(","));
            return {d};
        }
        if (w == "ram") { // in K
            Decl* d = make(Decl::RAM, ln);
            do {
                if (tok().k != 'n' || tok().v.num() < 16 || tok().v.num() > 4096) err("ram takes sizes in K, from 48 to 4096, like \"ram 128, 512\"");
                d->targets.push_back(tok().v.text());
                i++;
            } while (accept(","));
            return {d};
        }
        if (w == "when") {
            Decl* d = make(Decl::WHEN, ln, bank);
            d->e = expr();
            d->yes = decls(bank);
            if (accept("else")) d->no = at("when") ? decl(bank) : decls(bank);
            return {d};
        }
        if (w == "org") err("org is now part of the memory block: memory { program $8000 }");
        if (w == "memory") {
            Decl* d = make(Decl::MEMORY, ln);
            expect("{");
            nls();
            while (!accept("}")) {
                Item m{nullptr, line(), nullptr};
                m.n = ident();
                if (*m.n == "interrupts" && accept("off")) m.off = true;
                else {
                    m.e = expr();
                    if (accept("..")) m.hi = expr();
                }
                d->items.push_back(m);
                endl();
            }
            return {d};
        }
        if (w == "import") {
            Decl* d = make(Decl::IMPORT, ln, bank);
            d->text = text("import needs a file name string");
            return {d};
        }
        if (w == "const") {
            Decl* d = make(Decl::CONST, ln);
            d->n = ident();
            expect("=");
            d->e = expr();
            return {d};
        }
        if (w == "assert") {
            Decl* d = make(Decl::ASSERT, ln);
            assert_(d->e, d->text);
            return {d};
        }
        if (w == "enum" || w == "bits") {
            Decl* d = make(w == "enum" ? Decl::ENUM : Decl::BITS, ln);
            d->n = ident();
            expect("{");
            nls();
            d->items = items();
            if (w == "enum" && d->items.empty()) throw CompileError{ln, "enum " + *d->n + " has no names in it"};
            return {d};
        }
        if (w == "var" || w == "table") {
            Decl* d = make(Decl::GLOBAL, ln, bank);
            d->n = ident();
            expect(":");
            d->ty = type();
            if (w == "var") {
                if (accept("at")) {
                    d->at = expr();
                    d->on_page = accept("aligned");
                    if (at("=")) err("a var placed with \"at\" is not part of the program file, so it cannot have an initial value");
                }
                if (accept("=")) d->init = expr();
                return {d};
            }
            d->ro = true;
            if (accept("aligned")) d->layout = Layout::ALIGN;
            else if (accept("split")) d->layout = Layout::SPLIT;
            expect("=");
            if (accept("|")) {
                Node* l = mk(K::Lam, ln);
                l->n = ident();
                expect("|");
                l->a = expr();
                d->init = l;
            } else if (accept("incbin")) {
                d->init = mk(K::Incbin, ln);
                d->init->s = t[i++].t;
            } else d->init = expr();
            return {d};
        }
        if (w == "struct") {
            Decl* d = make(Decl::STRUCT, ln);
            d->n = ident();
            expect("{");
            nls();
            while (!accept("}")) {
                Sym f = ident();
                expect(":");
                d->fs.emplace_back(f, type());
                accept(",");
                nls();
            }
            return {d};
        }
        if (w == "sprite") {
            Decl* d = make(Decl::SPRITE, ln, bank);
            d->n = ident();
            d->w = number_("the width");
            expect(at("by") ? "by" : ",");
            d->h = number_("the height");
            while (!accept("{")) {
                string o = *ident();
                if (o == "masked") d->masked = true;
                else if (o == "mirrored") d->mirrored = true;
                else if (o == "loose") d->loose = true;
                else if (o == "shifts") d->shifts = number_("the number of shifts");
                else if (o == "frames") d->frames = number_("the number of frames");
                else err("unknown sprite option " + repr(o));
            }
            nls();
            while (!accept("}")) {
                d->rows.push_back(*text("sprite rows are strings"));
                nls();
            }
            return {d};
        }
        if (w == "font") return {font(ln, bank)};
        if (w == "bank") {
            int n = number_("the bank"), end = n + 1;
            bool range = accept("..");
            if (range && (end = number_("the end of the banks")) <= n) err("this range of banks is empty; the second number is the first bank after it");
            expect("{");
            nls();
            if (bank != Decl::NONE) err("banks do not nest");
            vector<Decl*> ds;
            while (!accept("}")) {
                for (Decl* d : decl(n)) {
                    ds.push_back(d);
                    if (!range) continue;
                    d->banks = end - n;
                    bool file = d->init && d->init->k == K::Incbin;
                    if (d->k != Decl::GLOBAL || d->at || !(file || (!d->init && !d->ro)))
                        throw CompileError{d->line, "a range of banks can only have \"var\" without a value, and \"table\" with incbin"};
                }
                endl();
            }
            return ds;
        }
        bool irq = w == "interrupt", inl = w == "inline";
        if (irq || inl) w = *ident();
        if (w != "fn") throw CompileError{ln, "unknown declaration " + repr(w)};
        Decl* d = make(Decl::FN, ln, bank);
        d->irq = irq;
        d->inl = inl;
        d->n = ident();
        expect("(");
        while (!accept(")")) {
            Param p{nullptr, line(), nullptr, NOLOC};
            p.n = ident();
            expect(":");
            p.ty = type();
            p.reg = reg();
            d->ps.push_back(p);
            accept(",");
        }
        if (accept("->")) d->ret = type();
        if (accept("budget")) d->budget = expr();
        d->body = block();
        return {d};
    }
    vector<Decl*> decls(int bank) {
        vector<Decl*> ds;
        expect("{");
        nls();
        while (!accept("}")) {
            for (Decl* d : decl(bank)) ds.push_back(d);
            endl();
        }
        return ds;
    }
    Decl* font(int ln, int bank) {
        Decl* f = make(Decl::FONT, ln, bank);
        f->n = ident();
        f->w = number_("the width");
        expect("by");
        f->h = number_("the height");
        f->proportional = accept("proportional");
        if (accept("incbin")) {
            f->from_file = true;
            f->text = text("incbin needs a file name string");
            return f;
        }
        expect("{");
        nls();
        while (!accept("}")) {
            Glyphs g{line(), {}, {}};
            for (int k = 0; k <= f->h; k++) {
                const string& s = *text(cat("a font is a string of letters, then ", f->h, " rows that draw them side by side"));
                if (k) g.rows.push_back(s);
                else g.letters = s;
                nls();
            }
            f->groups.push_back(g);
        }
        return f;
    }
    Loc reg() {
        if (!accept("in")) return NOLOC;
        bool shadow = accept("shadow");
        Sym r = ident();
        Loc l = loc_named(*r);
        if (shadow && !is_main8(l) && !is_main16(l)) err("there is no shadow " + *r + "; the shadow registers are b c d e h l bc de hl");
        if (l == NOLOC || l == A || is_shadow(l))
            err(repr(*r) + " is not a register you can bind (b c d e h l bc de hl ix iy ixh ixl iyh iyl, shadow ..., or mem)");
        return shadow ? loc_named(*r + "'") : l;
    }

    // ---- statements
    List* block() {
        int opened = line();
        expect("{");
        nls();
        vector<Node*> ss;
        while (!accept("}")) {
            if (tok().k == 'e' || starting(true)) err(cat("missing '}': the block that starts in line ", opened, " does not end"));
            int begin = i;
            try {
                ss.push_back(stmt());
                endl();
            } catch (CompileError& e) {
                if (!errors || tok().k == 'e' || starting(true)) throw;
                errors->emplace_back(e.line, e.msg);
                skip(begin);
            }
        }
        return list(ss);
    }
    void skip(int begin) { // after a mistake, go to the end of the statement that started at token "begin"
        int depth = 0, j = begin;
        for (; t[j].k != 'e'; j++) {
            const string& v = *t[j].t;
            if (j > begin && t[j].k == 'i' && v != "var" && v != "const" && v != "assert" && fresh.count(t[j].line) && t[j - 1].line < t[j].line) break;
            if (t[j].k == 'o' && v == "}") {
                if (!depth && j >= i) break;
                depth--;
            }
            depth += t[j].k == 'o' && v == "{";
            if (j >= i && depth <= 0 && t[j].k == 'l') break;
        }
        i = j;
        nls();
    }
    void assert_(Node*& e, Sym& m) {
        e = expr();
        if (accept(",")) m = text("the message of an assert is a string");
    }
    Node* stmt() {
        int ln = line();
        if (tok().k == 'a') {
            Node* n = mk(K::Asm, ln);
            n->s = t[i++].t;
            return n;
        }
        if (at("{")) {
            Node* n = mk(K::Block, ln);
            n->body = block();
            return n;
        }
        if (tok().k == 'i') {
            const string &w = *tok().t, &x = *t[i + 1].t;
            bool op = t[i + 1].k == 'o';
            if (op && x == ":") {
                Sym label = tok().t;
                i += 2;
                nls();
                Node* s = stmt();
                if (s->k != K::While && s->k != K::Repeat && s->k != K::For && s->k != K::Each)
                    throw CompileError{ln, "the label " + repr(*label) + " must stand before loop, while, repeat or for"};
                s->label = label;
                return s;
            }
            static const std::unordered_set<string_view> after = {"=", ".", "[", "(", "+=", "-=", "&=", "|=", "^=", "<<=", ">>=", "++"},
                                                         call = {"if", "while", "match", "return", "print", "border", "unroll", "repeat", "push", "out", "stack", "assert", "exact"};
            bool plain = op && after.count(x);
            if (!plain || (x == "(" && call.count(w)))
                if (Node* n = keyword(w, ln)) return n;
        }
        Node* e = expr();
        for (auto [s, op] : {std::pair{"=", Op::NO}, {"+=", Op::ADD}, {"-=", Op::SUB}, {"&=", Op::AND}, {"|=", Op::OR}, {"^=", Op::XOR}, {"<<=", Op::SHL}, {">>=", Op::SHR}})
            if (accept(s)) return assign(ln, e, op, expr());
        if (accept("++")) {
            Node* n = assign(ln, e, Op::ADD, num(ln, 1));
            n->inc = true;
            return n;
        }
        if (e->k != K::Call) throw CompileError{ln, "this expression does nothing; expected a statement"};
        return unary(K::Expr, ln, e);
    }
    /** A statement that begins with a word of the language, or nullptr */
    Node* keyword(const string& w, int ln) {
        auto make = [&](K k) {
            i++;
            return mk(k, ln);
        };
        if (w == "var") {
            Node* n = make(K::Var);
            n->n = ident();
            if (accept(":")) n->ty = type();
            n->reg = reg();
            if (accept("=")) n->a = expr();
            if (!n->ty && !n->a) err("a local needs a type or an initial value");
            return n;
        }
        if (w == "const") {
            Node* n = make(K::LConst);
            n->n = ident();
            expect("=");
            n->a = expr();
            return n;
        }
        if (w == "assert") {
            Node* n = make(K::Assert);
            assert_(n->a, n->s);
            return n;
        }
        if (w == "if") return i++, if_(ln);
        if (w == "match") return i++, match(ln);
        if (w == "while") {
            Node* n = make(K::While);
            n->a = expr();
            if (accept("bound")) n->b = expr();
            n->body = block();
            return n;
        }
        if (w == "loop") {
            Node* n = make(K::While);
            n->a = num(ln, 1);
            n->body = block();
            return n;
        }
        if (w == "repeat" || w == "unroll") {
            Node* n = make(w == "repeat" ? K::Repeat : K::Unroll);
            n->a = expr();
            if (n->k == K::Repeat && accept("bound")) n->b = expr();
            if (accept("as")) n->n = ident();
            if (n->k == K::Repeat) n->reg = reg();
            n->body = block();
            return n;
        }
        if (w == "for") {
            Node* n = make(K::Each);
            n->n = ident();
            expect("in");
            n->a = expr();
            if (accept("..")) {
                n->k = K::For;
                n->b = expr();
                if (accept("step")) n->c = expr();
            }
            n->body = block();
            return n;
        }
        if (w == "break" || w == "continue") {
            Node* n = make(w == "break" ? K::Break : K::Continue);
            if (tok().k == 'i') n->to = t[i++].t;
            return n;
        }
        if (w == "return") {
            Node* n = make(K::Return);
            if (tok().k != 'l' && !at("}")) n->a = expr();
            return n;
        }
        if (w == "critical") {
            Node* n = make(K::Critical);
            n->body = block();
            return n;
        }
        if (w == "with") {
            Node* n = make(K::WithBank);
            expect("bank");
            n->a = expr();
            n->body = block();
            return n;
        }
        if (w == "stack") {
            Node* n = make(K::Stack);
            n->a = expr();
            n->body = block();
            return n;
        }
        if (w == "exact") {
            Node* n = make(K::Exact);
            n->a = expr();
            n->body = block();
            return n;
        }
        if (w == "push") {
            Node* n = make(K::Push);
            n->a = expr();
            return n;
        }
        if (w == "wait") {
            Node* n = make(K::Wait);
            if (accept("until")) n->a = expr();
            else expect("frame");
            return n;
        }
        if (w == "flip") return make(K::Flip);
        if (w == "border") {
            Node* n = make(K::Out);
            n->a = num(ln, 254);
            n->b = expr();
            return n;
        }
        if (w == "out") {
            Node* n = make(K::Out);
            n->a = expr();
            expect(",");
            n->b = expr();
            return n;
        }
        if (w == "nextreg") {
            Node* n = make(K::NextReg);
            n->a = expr();
            expect(",");
            n->b = expr();
            return n;
        }
        if (w == "down") {
            Node* n = make(K::Down);
            n->n = ident();
            if (accept("in")) {
                expect("cell");
                n->cell = true;
            }
            return n;
        }
        if (w == "draw") return i++, draw(ln);
        if (w == "print") return i++, print(ln);
        return nullptr;
    }
    Node* if_(int ln) {
        Node* n = mk(K::If, ln);
        n->a = expr();
        n->body = block();
        int j = i;
        nls();
        if (accept("else")) {
            int l2 = line();
            n->other = accept("if") ? list({if_(l2)}) : block();
        } else i = j;
        return n;
    }
    Node* match(int ln) {
        Node* n = mk(K::Match, ln);
        n->a = expr();
        expect("{");
        nls();
        vector<Case> cs;
        while (!accept("}")) {
            if (n->other) err("else must be the last case");
            if (accept("else")) n->other = block();
            else {
                vector<Node*> vs;
                do {
                    Node* e = expr();
                    if (accept("..")) {
                        Node* r = mk(K::Range, e->line);
                        r->a = e;
                        r->b = expr();
                        e = r;
                    }
                    vs.push_back(e);
                } while (accept(","));
                List* l = list(vs);
                cs.push_back({l, block()});
            }
            nls();
        }
        n->ncases = int(cs.size());
        n->cases = static_cast<Case*>(arena->get(sizeof(Case) * cs.size() + 1));
        std::copy(cs.begin(), cs.end(), n->cases);
        return n;
    }
    string back(bool buffer = false) {
        if (accept("to")) {
            if (accept("back")) return "back_";
            if (buffer) return ">" + *ident();
            err("expected \"to back\"");
        }
        return "";
    }
    Node* draw(int ln) {
        Node* n = mk(K::Draw, ln);
        if (accept("*")) n->a = postfix(); // a loose sprite, by its address
        else n->n = ident();
        if (n->n && accept("[")) {
            n->b = expr();
            expect("]");
        }
        expect("at");
        n->c = expr();
        expect(",");
        n->d = expr();
        n->mode = tok().k == 'n' ? sym(tok().v.text()) : tok().t;
        i++;
        const string& m = *n->mode;
        if (m != "set" && m != "or" && m != "xor" && m != "mask" && m != "erase") err("draw mode must be set, or, xor, mask or erase");
        n->s = sym(back(true));
        if (accept("flip")) n->e = expr();
        return n;
    }
    Node* print(int ln) {
        Node* n = mk(K::Print, ln);
        n->a = expr();
        expect("at");
        n->pixel = at("pixel") && (t[i + 1].k == 'i' || t[i + 1].k == 'n');
        if (n->pixel) i++;
        n->b = expr();
        expect(",");
        n->c = expr();
        n->s = S_empty;
        // the options come in any order, each at most once
        while (tok().k == 'i') {
            Sym w = tok().t;
            bool to = *w == "to", font = *w == "font", colour = *w == "colour", digits = *w == "digits";
            if (!to && !font && !colour && !digits && *w != "back") err("print has no option " + repr(*w) + "; there are font, colour, digits and to back");
            if (((to || *w == "back") && !n->s->empty()) || (font && n->to) || (colour && n->d) || (digits && n->e)) err(repr(*w) + " is there twice");
            if (to) n->s = sym(back());
            else {
                i++;
                if (font) n->to = ident();
                else if (colour) n->d = expr();
                else if (digits) n->e = expr();
                else n->s = sym("back_"), expr();
            }
        }
        if (n->pixel && !n->to) err("\"at pixel\" needs a font of your own: print ... at pixel x, y font NAME");
        return n;
    }

public:
    Parser(const string& src, vector<std::pair<int, string>>* errors) : errors(errors) { lex(src); }
    vector<Decl*> module() {
        vector<Decl*> ds;
        nls();
        while (tok().k != 'e') {
            int begin = i;
            try {
                auto more = decl(Decl::NONE);
                ds.insert(ds.end(), more.begin(), more.end());
                endl();
            } catch (CompileError& e) {
                if (!errors) throw;
                errors->emplace_back(e.line, e.msg);
                i = std::max(i, begin + 1);
                while (tok().k != 'e' && !starting()) i++;
            }
        }
        return ds;
    }
    Node* expression() { return expr(); }
};

} // namespace

vector<Decl*> parse(const string& src, vector<std::pair<int, string>>* errors) {
    Keep keep;
    return Parser(src, errors).module();
}

Node* parse_expr(const string& src) {
    Keep keep;
    return Parser(src, nullptr).expression();
}
