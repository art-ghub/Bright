// Blocks that take an exact time: "exact N { }" and "wait until N".
//
// The code generator leaves marks between the instructions. They are comments that begin with MARK:
//   begin, end N     an exact block
//   until N          the same, but it began when "wait frame" returned
//   loop N           after the label of a loop that runs N times
//   ldir N           the next ldir copies N bytes
//   free             after a label where A and the flags are free: a jump to it can be put off
//   gap              A and the flags are free here, so waiting can be put in this place
// Nothing below changes what the program does or which registers it uses. It runs after the peephole
// optimizer, so the instructions are the final ones, and adds waiting: where branches meet, so that they
// take the same time, and at the end of the block.
#include "codegen.h"
#include <algorithm>
#include <optional>

static bool is_mark(const Line& l, const char* what) { return l.k == 'c' && (*l.t)[0] == MARK && starts(string_view(*l.t).substr(1), what); }
static int64_t number_of(const Line& l) { return atoll(l.t->c_str() + l.t->rfind(' ')); }

/** Waiting for 1, 2, 3, 5 or 6 T-states would take registers or flags that may be in use. If instructions begin
 *  at even T-states only, there are no odd times. */
static bool can_wait(const Machine& m, int64_t n) { return n == 0 || n == 4 || (m.even ? n >= 8 && n % 2 == 0 : n >= 7); }

/** Instructions that take n T-states and change only A and the flags */
static Lines waiting(const Machine& m, int64_t n, int& labels) {
    Lines out;
    auto add = [&](const string& s) { out.push_back(I(s)); };
    int once = m.time(7) + m.time(7) - 12; // ld a,k; dec a; jr nz takes 16k + 2, or + 4
    while (n > 34) {
        int64_t k = std::min<int64_t>((n - once) / 16, 256);
        while (!can_wait(m, n - 16 * k - once)) k--;
        string l = cat("wait_", ++labels);
        add("ld a," + fmt(k & 255));
        out.push_back(Lab(l));
        out.push_back(Note(cat(MARK, "loop ", k)));
        add("dec a");
        add("jr nz," + l);
        n -= 16 * k + once;
    }
    while (n >= 12 && can_wait(m, n - 12)) {
        string l = cat("wait_", ++labels);
        add("jr " + l);
        out.push_back(Lab(l));
        n -= 12;
    }
    while (n) {
        if (n == 10) {
            string l = cat("wait_", ++labels);
            add("jp " + l);
            out.push_back(Lab(l));
            break;
        }
        if (m.even) { // 4, 8 and 14 are left
            if (n % 4) add("ld a,r"), n -= 10;
            else add("nop"), n -= 4;
        } else if (n == 9 || n == 13) add("ld a,r"), n -= 9;
        else if (n % 4 >= 2) add("ld a,0"), n -= 7;
        else if (n % 4 == 1) add("ld a,r"), n -= 9;
        else add("nop"), n -= 4;
    }
    return out;
}

namespace {
/** Follows every way through some lines */
struct Walk {
    const Machine& m;
    const Lines& ls;
    int from, to;
    bool whole; // a whole function, up to its ret
    const std::function<int64_t(const string&)>& called; // how long a function takes, with its ret
    struct Way {
        int64_t t;
        int gap; // where waiting can be added on this way, or -1
        int at;  // the jump
    };
    struct Head {
        int64_t t;
        int at;
    };
    std::unordered_map<Sym, vector<Way>> ways;
    std::unordered_map<Sym, Head> heads;
    vector<std::pair<int, int64_t>> add; // where to wait, and how long
    vector<int> open;                    // jumps with a condition that need a place to wait

    /** The source line that an instruction comes from */
    const Src* source(int i) const {
        for (; i >= 0; i--)
            if (ls[i].k == 'c' && ls[i].src) return ls[i].src;
        return nullptr;
    }
    [[noreturn]] void err(int i, const string& m) const {
        CompileError e{0, m};
        if (auto s = source(i)) e.line = s->line;
        throw e;
    }
    /** All ways that meet at line i have to take the same time */
    int64_t meet(int i, const vector<Way>& all) {
        int64_t most = 0, least = INT64_MAX;
        for (auto& w : all) most = std::max(most, w.t), least = std::min(least, w.t);
        for (int64_t more = 0; more <= 10; more++) {
            bool good = std::all_of(all.begin(), all.end(), [&](const Way& w) { return can_wait(m, most + more - w.t) && (w.gap >= 0 || w.t == most + more); });
            if (!good) continue;
            for (auto& w : all)
                if (w.t != most + more) add.emplace_back(w.gap, most + more - w.t);
            return most + more;
        }
        bool open_here = false;
        for (int j = i + 1; j < to && ls[j].k != 'i'; j++) open_here |= is_mark(ls[j], "free");
        if (open_here)
            for (auto& w : all)
                if (w.gap < 0 && w.at != i) open.push_back(w.at);
        if (open.empty()) err(i, cat("this takes from ", least, "T to ", most, "T, and there is no place inside the expression to even that out. Use a table, or an if"));
        return most;
    }
    int64_t run() {
        int64_t t = 0;
        bool alive = true;
        int gap = -1; // the last place to wait that lies on this way alone
        int64_t bytes = -1;
        for (int i = from; i < to; i++) {
            const Line& l = ls[i];
            if (l.k == 'c') {
                if (is_mark(l, "gap") || is_mark(l, "free") || is_mark(l, "end") || is_mark(l, "until")) gap = i;
                if (is_mark(l, "ldir")) bytes = number_of(l);
                continue;
            }
            if (l.k == 'l') {
                auto w = ways.find(l.t);
                vector<Way> all;
                if (w != ways.end()) all = w->second, ways.erase(w);
                if (alive) all.push_back({t, gap, i});
                gap = -1;
                if (all.empty()) {
                    heads[l.t] = {-1, i}; // only reached from below
                    continue;
                }
                t = meet(i, all);
                alive = true;
                heads[l.t] = {t, i};
                continue;
            }
            if (l.k != 'i') err(i, "there is no time for data in the middle of code");
            if (!alive) continue;
            const string& s = l.in->text;
            bool jr = starts(s, "jr "), jp = starts(s, "jp "), djnz = starts(s, "djnz ");
            if (whole && s == "ret") {
                if (!ways.empty()) err(i, "it returns from different places");
                return t + m.time(10);
            }
            if (starts(s, "call ")) {
                if (s.find(',') != s.npos) err(i, repr(s) + " has no place in code that takes an exact time");
                try {
                    t += m.time(17) + called(s.substr(5));
                } catch (CompileError& e) {
                    err(i, "the function that is called here does not always take the same time: " + e.msg + ". Put its body in \"exact N { }\"");
                }
                continue;
            }
            if (starts(s, "ret") || starts(s, "rst") || s == "halt" || s == "jp (hl)" || starts(s, "jp (")) err(i, repr(s) + " has no place in code that takes an exact time");
            if (starts(s, "ldir") && bytes > 0) {
                t += m.time(21) * (bytes - 1) + 16;
                bytes = -1;
                continue;
            }
            for (const char* x : {"ldir", "lddr", "ldpirx", "cpir", "cpdr", "otir", "otdr", "inir", "indr"})
                if (starts(s, x)) err(i, repr(s) + " runs for a time that is not known here");
            if (!jr && !jp && !djnz) {
                t += m.time(l.in->t);
                continue;
            }
            size_t comma = s.find(',');
            bool always = comma == s.npos && !djnz;
            Sym target = sym(s.substr(comma != s.npos ? comma + 1 : s.find(' ') + 1));
            int64_t yes = m.time(jp ? 10 : djnz ? 13 : 12), no = m.time(jp ? 10 : djnz ? 8 : 7);
            auto h = heads.find(target);
            if (h != heads.end()) { // back to the top of a loop
                int64_t n = -1;
                for (int j = h->second.at + 1; j < i && ls[j].k == 'c' && n < 0; j++)
                    if (is_mark(ls[j], "loop")) n = number_of(ls[j]);
                if (n < 0 || always || h->second.t < 0) err(i, "a loop whose number of turns is not a constant takes a time that is not known here");
                for (auto& [to, ws] : ways)
                    for (auto& w : ws)
                        if (w.at > h->second.at) err(w.at, "this loop can end early, so it does not always take the same time");
                t += (n - 1) * (t + yes - h->second.t) + no;
            } else {
                ways[target].push_back({t + yes, always ? gap : -1, i});
                alive = !always;
                t += no;
            }
            gap = -1;
        }
        if (!ways.empty()) err(ways.begin()->second[0].at, "this leaves code that takes an exact time before its end");
        if (whole || !alive) err(to - 1, "the end of this code is never reached");
        return t;
    }
};
} // namespace

/** Replace short jumps that are too far by long ones, which take another time. True if there were any. */
static bool lengthen(Lines& ls, int from, int& to) {
    std::unordered_map<Sym, int> at;
    vector<int> pc;
    int now = 0;
    for (int i = from; i < to; i++) {
        pc.push_back(now);
        if (ls[i].k == 'l') at[ls[i].t] = now;
        else if (ls[i].k == 'i') now += ls[i].in->size;
    }
    for (int i = from; i < to; i++) {
        if (ls[i].k != 'i' || ls[i].in->code.empty() || ls[i].in->code.back().k != 'r') continue;
        string s = ls[i].in->text;
        bool djnz = starts(s, "djnz ");
        auto t = at.find(sym(s.substr(s.find(',') != s.npos ? s.find(',') + 1 : s.find(' ') + 1)));
        if (t == at.end()) continue; // it leaves the block, which is an error of its own
        int d = t->second - pc[i - from] - 2;
        if (d >= -128 && d <= 127) continue;
        if (djnz) {
            ls[i] = I("jp nz," + s.substr(5));
            ls.insert(ls.begin() + i, I("dec b"));
            to++;
        } else ls[i] = I("jp" + s.substr(2));
        return true;
    }
    return false;
}

/** Turn "jr z,there" into "jr nz,on; jr there; on:", which has a place to wait before the jump */
static void open_up(Lines& ls, int i, int& labels) {
    static const std::map<string, string> other = {{"z", "nz"}, {"nz", "z"}, {"c", "nc"}, {"nc", "c"}, {"m", "p"}, {"p", "m"}, {"pe", "po"}, {"po", "pe"}};
    const string s = ls[i].in->text;
    size_t comma = s.find(',');
    string on = cat("wait_", ++labels);
    Lines more = {Note(string(1, MARK) + "gap"), I(s.substr(0, 3) + s.substr(comma + 1)), Lab(on)};
    ls[i] = I(s.substr(0, 3) + other.at(s.substr(3, comma - 3)) + "," + on);
    ls.insert(ls.begin() + i + 1, more.begin(), more.end());
}

/** The time from one line to another, once all ways between them take the same time */
static int64_t even_out(const Machine& m, Lines& ls, int from, int& to, bool whole, const std::function<int64_t(const string&)>& called, int& labels) {
    for (;;) {
        Walk w{m, ls, from, to, whole, called, {}, {}, {}, {}};
        int64_t t = w.run();
        if (!w.open.empty()) {
            std::sort(w.open.begin(), w.open.end(), std::greater<int>());
            for (int i : w.open) open_up(ls, i, labels), to += 3;
            continue;
        }
        if (w.add.empty()) {
            if (lengthen(ls, from, to)) continue;
            return t;
        }
        std::stable_sort(w.add.begin(), w.add.end(), [](auto& a, auto& b) { return a.first > b.first; });
        for (auto& [at, n] : w.add) {
            Lines more = waiting(m, n, labels);
            more.push_back(Note(string(1, MARK) + "gap")); // a jump may get longer later, and need more
            ls.insert(ls.begin() + at + 1, more.begin(), more.end());
            to += int(more.size());
        }
    }
}

/** Make the marked blocks of a function take their time */
void Compiler::keep_time(Inst& f) {
    if (f.kept) return;
    f.kept = true;
    Lines& ls = f.final;
    std::function<int64_t(const string&)> called = [&](const string& label) {
        for (auto& i : order)
            if (i->label == label) {
                const SrcFile* here = cur;
                keep_time(*i);
                cur = here;
                int to = int(i->final.size());
                return even_out(*machine, i->final, 0, to, true, called, waits);
            }
        throw CompileError{0, label + " is not a function"};
    };
    auto fail = [&](const Line& l, const string& m) {
        cur = l.src->file;
        throw CompileError{l.src->line, m};
    };
    vector<int> open;
    for (int i = 0; i < int(ls.size()); i++) {
        const Line l = ls[i];
        bool until = is_mark(l, "until");
        if (is_mark(l, "begin")) open.push_back(i);
        if (!until && !is_mark(l, "end")) continue;
        int from;
        int64_t before = 0, want = number_of(l);
        if (until) {
            for (from = i; from >= 0 && !(ls[from].k == 'i' && ls[from].in->text == "halt"); from--) {}
            if (from < 0) fail(l, "\"wait until\" counts from the interrupt, so there has to be a \"wait frame\" before it in the same function");
            if (!irq) fail(l, "\"wait until\" needs an interrupt fn: the time that the ROM takes for its own is not known");
            if (irq_time < 0) fail(l, "\"wait until\" has no place in the interrupt");
            before = irq_time;
            std::unordered_set<Sym> inside;
            for (int j = from; j < i; j++)
                if (ls[j].k == 'l') inside.insert(ls[j].t);
            for (int j = 0; j < int(ls.size()); j++)
                if (ls[j].k == 'i' && (j < from || j > i))
                    each_word(ls[j].in->text, [&](string_view w, size_t) {
                        if (inside.count(sym(string(w)))) fail(l, "there are several ways to this place, so the time since the interrupt is not known. Put it right after \"wait frame\", not in another loop");
                    });
        } else {
            from = open.back();
            open.pop_back();
        }
        int to = i;
        int64_t t;
        try {
            t = before + even_out(*machine, ls, from + 1, to, false, called, waits);
        } catch (CompileError& e) {
            cur = l.src->file;
            if (!e.line) e.line = l.src->line;
            throw;
        }
        if (!can_wait(*machine, want - t)) {
            string m = until ? cat("it is already ", t, "T after the interrupt here") : cat("this block takes ", t, "T");
            if (t > want) fail(l, cat(m, ", ", t - want, "T more than ", want));
            fail(l, cat(m, ". ", want - t, "T are too few to wait: that needs 4, or ", machine->even ? "an even time from 8 up" : "7 and more"));
        }
        Lines more = waiting(*machine, want - t, waits);
        string note = until ? cat("wait until ", want, "T: ", want - t, "T") : cat("exact ", want, "T: ", t, "T, and ", want - t, "T of waiting");
        ls.insert(ls.begin() + to, more.begin(), more.end());
        ls.insert(ls.begin() + to, Note(note));
        i = to + 1 + int(more.size()); // at the mark, which stays as a gap for a block around this one
        Walk w{*machine, ls, from + 1, i, false, called, {}, {}, {}, {}};
        if (before + w.run() != want) fail(l, "internal error: the time of this block came out wrong");
    }
}

/** Everything that has to do with exact times, once the instructions are final */
void Compiler::keep_times(const vector<InstP>& line) {
    if (!timed) return;
    irq_time = -1;
    if (irq) keep_time(*irq);
    bool asked = false;
    for (auto& i : line)
        for (auto& l : i->final) {
            asked |= is_mark(l, "until");
            i->timed |= is_mark(l, "until") || is_mark(l, "begin");
        }
    if (irq && asked) {
        int to = int(irq->final.size());
        cur = irq->f->file;
        try {
            irq_time = machine->time(19) + 10 + even_out(*machine, irq->final, 0, to, true, [](const string&) -> int64_t { throw CompileError{0, "it calls a function"}; }, waits); // accepting it, and the jump
        } catch (CompileError& e) {
            if (!e.line) e.line = irq->f->line;
            e.msg = "\"wait until\" needs an interrupt fn that always takes the same time. " + e.msg + ". Or put its body in \"exact N { }\"";
            throw e;
        }
    }
    for (auto& i : line)
        if (i != irq) keep_time(*i);
    for (auto& i : line)
        i->final.erase(std::remove_if(i->final.begin(), i->final.end(), [](const Line& l) { return is_mark(l, ""); }), i->final.end());
}
