// Finding every error in a program at once, and things that are allowed but look like mistakes.
#include "codegen.h"
#include <algorithm>
#include <set>

constexpr size_t MOST = 20; // errors to report at once

int arguments_of(Sym f) {
    static const std::unordered_map<Sym, int> all = [] {
        std::unordered_map<Sym, int> m;
        for (const char* n : {"u8", "i8", "u16", "i16", "ptr", "key", "in", "high", "low", "len", "sizeof", "sin", "cos", "abs", "round", "int", "ink", "paper"}) m[sym(n)] = 1;
        for (const char* n : {"word", "scr", "cell", "attr", "back_scr", "back_cell", "back_attr", "min", "max", "pow", "distance"}) m[sym(n)] = 2;
        for (const char* n : {"fill", "copy"}) m[sym(n)] = 3;
        m[sym("pop")] = 0;
        return m;
    }();
    auto i = all.find(f);
    return i == all.end() ? -1 : i->second;
}

/** Everything that a declaration contains */
static void walk_decl(const Decl* d, const Visit& f) {
    walk(d->ty, f);
    for (Node* n : {d->init, d->at, d->e, d->budget}) walk(n, f);
    for (auto& p : d->ps) walk(p.ty, f);
    walk(d->ret, f);
    walk(d->body, f);
    for (auto& x : d->fs) walk(x.second, f);
    for (auto& x : d->items) walk(x.e, f), walk(x.hi, f);
    for (Decl* x : d->yes) walk_decl(x, f);
    for (Decl* x : d->no) walk_decl(x, f);
}

// ---- errors
/** Run a step for a declaration. An error is noted, and the work goes on. */
void Compiler::attempting(int line, const SrcFile* file, const std::function<void()>& f) {
    if (file) cur = file;
    try {
        f();
    } catch (CompileError& e) {
        errors.push_back({cur, e.line ? e.line : line, e.msg});
        consting.clear();
    }
}

/** Calls of built-in functions; the others are checked when they are compiled */
void Compiler::count_arguments() {
    auto look = [&](Decl* g) {
        walk_decl(g, [&](Node* x) {
            int want = x->k == K::Call && !globals.get(x->n) ? arguments_of(x->n) : -1;
            if (want >= 0 && x->args->n != want)
                errors.push_back({g->file, x->line, cat(x->n, "() takes ", want ? std::to_string(want) : "no", " argument", want == 1 ? "" : "s", ", got ", x->args->n)});
        });
    };
    for (Decl* g : globals.all()) look(g);
    for (Decl* g : asserts) look(g);
}

/** Put them in the order of the source, file after file */
static void in_order(vector<Found>& v) {
    std::map<string, size_t> order;
    for (auto& f : v) order.try_emplace(f.file->path, order.size());
    std::stable_sort(v.begin(), v.end(), [&](const Found& a, const Found& b) {
        size_t x = order[a.file->path], y = order[b.file->path];
        return x != y ? x < y : a.line < b.line;
    });
}

/** Throw what has been found so far: one error for each line */
void Compiler::stop_if_errors() {
    if (errors.empty()) return;
    std::set<std::pair<string, int>> lines;
    std::set<string> unknown;
    vector<Found> found;
    for (auto& f : errors) {
        bool again = starts(f.msg, "unknown"); // an unknown name is reported where it is first used
        if (lines.count({f.file->path, f.line}) || (again && unknown.count(f.msg))) continue;
        lines.insert({f.file->path, f.line});
        if (again) unknown.insert(f.msg);
        found.push_back(f);
    }
    in_order(found);
    CompileError e{found[0].line, found[0].msg};
    if (found.size() > MOST) found.resize(MOST);
    e.all = found;
    cur = found[0].file;
    throw e;
}

/** Compile everything once without looking for good registers, to find all errors in functions.
 *  After an error the statement is taken out and everything is tried again. What this changes is put back. */
void Compiler::check() {
    Dict keep = globals;
    checking = true;
    for (int n = 0; n < 500; n++) {
        reset(keep);
        try {
            start();
            break;
        } catch (CompileError& e) {
            if (!e.follows) {
                // each call of an inline function has its own copy of a mistake in it
                bool known = std::any_of(errors.begin(), errors.end(), [&](Found& f) { return f.file == cur && f.line == e.line && f.msg == e.msg; });
                if (!known) errors.push_back({cur, e.line, e.msg});
                if (errors.size() > 3 * MOST) break;
            }
            if (!e.where) break;
            take_out(e);
        }
    }
    checking = false;
    stop_if_errors();
    reset(keep);
    inlined.clear();
}

/** Forget what compiling functions left behind */
void Compiler::reset(const Dict& keep) {
    globals = keep;
    insts.clear();
    active.clear();
    order.clear();
    strings.clear();
    string_at.clear();
    memlabels.clear();
    memlabels_used.clear();
    isr_writes.clear();
    isr_flips = false;
    for (Decl* g : globals.all()) g->needs_mode = g->needs_bank = -1;
}

/** Remove a statement, so that the rest can be checked without errors that only follow from this one */
void Compiler::take_out(CompileError& e) {
    Keep keep;
    List& ss = *e.where;
    Node* s = ss[e.at];
    ss.after = nullptr;
    if (starts(e.msg, "unreachable")) ss.n = e.at;
    else if (s->k == K::Var || s->k == K::LConst) {
        ss[e.at] = mk(K::Poison, s->line);
        ss[e.at]->n = s->n;
    } else if (s->k == K::Return && s->a && s->a->k != K::Num) s->a = num(s->line, 0);
    else if ((s->k == K::If || s->k == K::While) && s->a->k != K::Call)
        // the condition is wrong: put one there that is right and not constant, and go on with the body
        s->a = call(s->line, S_in, {num(s->line, 254)});
    else {
        ss[e.at] = mk(K::Block, s->line);
        ss[e.at]->body = list({});
    }
}

void Compiler::check_assert(int line, const Node* e, Sym m, FnGen* gen) {
    Val v = fold(e, gen);
    if (!v) throw CompileError{line, "assert needs a condition that is known at compile time"};
    if (v.truth()) return;
    string text = m && !m->empty() ? *m : "assert failed";
    if (e->k == K::Bin && is_cmp(e->op)) text += cat(" (", fold(e->a, gen), " ", ::text(e->op), " ", fold(e->b, gen), ")");
    throw CompileError{line, text};
}

// ---- warnings
struct Mention {
    Sym n;
    bool written; // it is only the target of "="
};
struct Mentions {
    std::unordered_set<Sym> used, read; // mentioned, and mentioned other than as the target of "="

    using Tree = std::function<void(const Visit&)>;
    static vector<Mention> of(const Tree& tree) {
        std::unordered_set<const Node*> targets;
        vector<Mention> r;
        tree([&](Node* x) {
            if (x->k == K::Assign && x->a->k == K::Name) targets.insert(x->a);
            switch (x->k) {
                case K::Name: r.push_back({x->n, targets.count(x) > 0}); break;
                case K::Call: case K::Down: r.push_back({x->n, false}); break;
                case K::Draw:
                    if (x->n) r.push_back({x->n, false});
                    if (starts(*x->s, ">")) r.push_back({sym(x->s->substr(1)), false});
                    break;
                case K::Print:
                    if (x->to) r.push_back({x->to, false});
                    break;
                case K::Asm:
                    for (size_t i = 0; (i = x->s->find('{', i)) != string::npos;) {
                        i++;
                        while (i < x->s->size() && isspace((unsigned char)(*x->s)[i])) i++;
                        size_t b = i;
                        while (i < x->s->size() && is_word((*x->s)[i])) i++;
                        if (i > b) r.push_back({sym(string_view(*x->s).substr(b, i - b)), false});
                    }
                    break;
                default: break;
            }
        });
        return r;
    }
    void note(const Tree& tree, const Names& but = {}) {
        for (auto& m : of(tree))
            if (!but.has(m.n)) {
                used.insert(m.n);
                if (!m.written) read.insert(m.n);
            }
    }
};

/** Look for names that are never used and for cases that a match forgets */
void Compiler::warn() {
    Mentions m;
    vector<Decl*> gs, pictures;
    for (Decl* g : globals.all())
        if (g->file && g->file->path != "prelude.bri") {
            gs.push_back(g);
            if (g->k == Decl::SPRITE || g->k == Decl::FONT) pictures.push_back(g);
        }
    for (Decl* g : gs)
        if (g->k == Decl::FN) warn_locals(g, m), warn_matches(g);
        else m.note([&](const Visit& f) { walk_decl(g, f); });
    // what the other machines or settings use is not a mistake
    Mentions::Tree left_out = [&](const Visit& f) {
        for (Decl* d : skipped) walk_decl(d, f);
    };
    m.note(left_out);
    m.note([&](const Visit& f) {
        for (Decl* d : asserts) walk_decl(d, f);
        if (memory) walk_decl(memory, f);
    });
    std::unordered_set<Decl*> called;
    for (Decl* g : gs)
        if (g->k == Decl::FN && (g->irq || g->n == S_main || g->taken))
            for (Decl* f : reach(g)) called.insert(f);
    std::unordered_set<Sym> spared;
    for (auto& x : Mentions::of(left_out)) spared.insert(x.n);
    for (Decl* g : gs) {
        if (starts(*g->n, "_") || std::any_of(pictures.begin(), pictures.end(), [&](Decl* p) { return g != p && g->line == p->line && g->file == p->file; }))
            continue; // the data of a sprite or font
        auto add = [&](const string& msg) { warnings.push_back({g->file, g->line, msg}); };
        if (g->k == Decl::FN) {
            if (!called.count(g) && g->n != S_main && !g->irq && !spared.count(g->n)) add(*g->n + "() is never called, so it is not checked either");
        } else if (g->k == Decl::GLOBAL || g->k == Decl::SPRITE || g->k == Decl::FONT) {
            string what = g->k == Decl::SPRITE ? "sprite " : g->k == Decl::FONT ? "font " : g->ro ? "table " : "";
            if (!m.used.count(g->n)) add(what + *g->n + " is never used");
            else if (!m.read.count(g->n) && !g->at) add(*g->n + " gets a value but is never read");
        }
    }
    in_order(warnings);
}

/** Locals and parameters of one function */
void Compiler::warn_locals(Decl* f, Mentions& m) {
    struct Mine {
        Sym n;
        string what;
        int line;
    };
    vector<Mine> mine;
    Names all;
    auto add = [&](Sym n, const string& what, int line) {
        if (all.has(n)) return;
        all.add(n);
        mine.push_back({n, what, line});
    };
    for (auto& p : f->ps) add(p.n, "parameter ", p.line);
    walk(f->body, [&](Node* x) {
        if (x->k == K::Var || x->k == K::LConst) add(x->n, "", x->line);
    });
    all.add(loop_names(f->body));
    Mentions::Tree body = [&](const Visit& v) { walk(f->body, v); };
    m.note(body, all);
    if (f->budget) m.note([&](const Visit& v) { walk(f->budget, v); });
    auto every = Mentions::of(body);
    for (auto& x : mine) {
        if (starts(*x.n, "_")) continue;
        bool used = false, read = false;
        for (auto& y : every)
            if (y.n == x.n) used = true, read |= !y.written;
        if (!used) warnings.push_back({f->file, x.line, x.what + *x.n + " is never used"});
        else if (!read) warnings.push_back({f->file, x.line, x.what + *x.n + " gets a value but is never read"});
    }
}

/** A match on names of one enum should have them all, or an else */
void Compiler::warn_matches(Decl* f) {
    std::unordered_map<Sym, Sym> member;
    for (Decl* e : enums.all())
        for (auto& i : e->items) member[i.n] = e->n;
    auto value = [&](Sym n) { return fold(name(f->line, n), nullptr).trunc(); };
    walk(f->body, [&](Node* x) {
        if (x->k != K::Match || x->other) return;
        vector<Node*> ends;
        for (int i = 0; i < x->ncases; i++)
            for (Node* v : *x->cases[i].values) {
                if (v->k == K::Range) ends.push_back(v->a), ends.push_back(v->b);
                else ends.push_back(v);
            }
        Sym e = nullptr;
        for (Node* v : ends) {
            auto o = v->k == K::Name ? member.find(v->n) : member.end();
            if (o == member.end() || (e && e != o->second)) return;
            e = o->second;
        }
        if (!e) return;
        std::set<int64_t> have;
        for (int i = 0; i < x->ncases; i++)
            for (Node* v : *x->cases[i].values)
                if (v->k == K::Name) have.insert(value(v->n));
                else
                    for (int64_t k = value(v->a->n); k <= value(v->b->n); k++) have.insert(k);
        vector<string> left;
        for (auto& i : enums.get(e)->items)
            if (!have.count(value(i.n))) left.push_back(*i.n);
        if (left.empty()) return;
        string more = left.size() > 5 ? cat(" and ", left.size() - 4, " more") : "";
        if (!more.empty()) left.resize(4);
        warnings.push_back({f->file, x->line, "match does not handle " + join(left, ", ") + more + " of enum " + *e + "; add the cases, or else { } if that is meant"});
    });
}
