// Sprites and fonts: from drawings to bytes, and the routines that draw them, written in Bright on first use.
#include "codegen.h"
#include <algorithm>
#include <fstream>
#include <iterator>

/** A text with places like @this@ filled in */
static string with(string t, std::initializer_list<std::pair<const char*, string>> values) {
    for (auto& [k, v] : values) t = replace(std::move(t), string("@") + k + "@", v);
    return t;
}
static string repeat(const string& s, int n, const string& between = "") {
    string o;
    for (int i = 0; i < n; i++) o += (i ? between : "") + s;
    return o;
}

/** Eight pixels as a byte, with a 1 for each of these letters */
static uint8_t bits(string_view r, string_view ones) {
    int v = 0;
    for (char c : r) v = v * 2 + (ones.find(c) != ones.npos);
    return uint8_t(v);
}

/** A table that belongs to a sprite or font */
Decl* Compiler::picture_data(Decl* s, const string& suffix, vector<uint8_t> raw) {
    Decl* g = new Decl();
    g->k = Decl::GLOBAL;
    g->line = s->line;
    g->n = sym(*s->n + suffix);
    g->ty = t_arr(int64_t(raw.size()), T_u8);
    g->bank = s->bank;
    g->ro = true;
    g->file = s->file;
    g->raw = std::move(raw);
    g->has_raw = true;
    globals.set(g->n, g);
    return g;
}

/** A function written in Bright by the compiler */
Decl* Compiler::write(Sym name, const string& src) {
    Decl* f = parse(src)[0];
    f->file = file("<" + *name + ">", src);
    globals.set(name, f);
    return f;
}

static bool wrong_letters(const string& r, const char* good) { return r.find_first_not_of(good) != r.npos; }

/** Turn sprite text into shifted, masked bytes */
void Compiler::sprite(Decl* s) {
    auto bad = [&](const string& m) { throw CompileError{s->line, "sprite " + *s->n + ": " + m}; };
    if (s->loose) return loose_sprite(s);
    if (s->w % 8 || s->w < 8 || s->h < 1) bad("width must be a multiple of 8");
    if (s->shifts != 1 && s->shifts != 2 && s->shifts != 4 && s->shifts != 8) bad("shifts must be 1, 2, 4 or 8");
    if (s->mirrored && int(s->rows.size()) == s->h * s->frames) { // frames N..2N-1 face the other way
        for (size_t i = 0, n = s->rows.size(); i < n; i++) s->rows.emplace_back(s->rows[i].rbegin(), s->rows[i].rend());
        s->frames *= 2;
    }
    if (int(s->rows.size()) != s->h * s->frames) bad(cat("expected ", s->h * s->frames, " rows, found ", s->rows.size()));
    for (size_t i = 0; i < s->rows.size(); i++) {
        const string& r = s->rows[i];
        size_t wide = letters(r).size();
        if (int(wide) != s->w) bad(cat("row ", i + 1, " is ", wide, " wide, expected ", s->w));
        if (wrong_letters(r, "#.o")) bad(cat("row ", i + 1, ": use # for ink, . for see-through, o for solid paper"));
        if (r.find('o') != r.npos && !s->masked) bad("'o' pixels need the masked option");
    }
    int W = s->bw = s->w / 8 + (s->shifts > 1);
    vector<uint8_t> raw;
    for (int f = 0; f < s->frames; f++)
        for (int sh = 0; sh < s->shifts; sh++)
            for (int y = 0; y < s->h; y++) {
                string r = string(sh * 8 / s->shifts, '.') + s->rows[f * s->h + y];
                r.resize(W * 8, '.');
                for (int c = 0; c < W; c++) {
                    string_view b = string_view(r).substr(c * 8, 8);
                    if (s->masked) raw.push_back(bits(b, "."));
                    raw.push_back(bits(b, "#"));
                }
            }
    int size = W * s->h * (s->masked ? 2 : 1), n = s->frames * s->shifts;
    Decl* d = picture_data(s, "_data", std::move(raw));
    if (n < 2) return;
    vector<Node*> xs;
    for (int i = 0; i < n; i++) xs.push_back(bin(s->line, Op::ADD, unary(K::Ref, s->line, name(s->line, d->n)), num(s->line, int64_t(i) * size)));
    Decl* f = new Decl();
    f->k = Decl::GLOBAL;
    f->line = s->line;
    f->n = sym(*s->n + "_frames");
    f->ty = t_arr(n, T_u8ptr);
    f->init = mk(K::List, s->line);
    f->init->args = list(xs);
    f->bank = s->bank;
    f->ro = true;
    f->file = s->file;
    globals.set(f->n, f);
    if (n > 256) bad(cat(n, " shifted frames; 256 is the most"));
    if (n >= 64) f->layout = Layout::SPLIT;
}

/** Name of the drawing routine for a sprite and mode */
Sym Compiler::drawfn(Decl* s, Sym mode, const string& back, FnGen& gen) {
    Keep keep;
    string buf = starts(back, ">") ? back.substr(1) : "";
    Sym nm = sym(cat("draw_", s->n, "_", mode, !buf.empty() ? "_" + buf : !back.empty() ? "_back" : ""));
    if (globals.get(nm)) return nm;
    if (s->masked != (*mode == "mask") && *mode != "erase")
        gen.err(*s->n + " is " + (s->masked ? "" : "not ") + "masked; " + (s->masked ? "use draw mode mask or erase" : "mode mask needs the masked option"));
    int n = s->frames * s->shifts, k = s->shifts == 2 ? 2 : s->shifts == 4 ? 1 : 0;
    vector<string> idx;
    if (s->frames > 1) idx.push_back(s->shifts > 1 ? cat("f * ", s->shifts) : "f");
    if (s->shifts > 1) idx.push_back(k ? cat("((x & 7) >> ", k, ")") : "(x & 7)");
    string op = *mode == "set" ? "*p = *s++" : *mode == "or" ? "*p |= *s++" : *mode == "xor" ? "*p ^= *s++" : *mode == "mask" ? "*p = *p & *s++ | *s++" : "*p = 0";
    string pointer = "  var p: u8* = " + (buf.empty() ? back + "scr(x, y)" : "word(high(&" + buf + ") + (y >> 3), (y << 5) | (x >> 3))") + "\n";
    string picture = *mode == "erase" ? "" : "  var s: u8* = " + (n > 1 ? *s->n + "_frames[" + join(idx, " + ") + "]" : "&" + *s->n + "_data") + "\n";
    if (!buf.empty()) {
        Decl* g = globals.get(sym(buf));
        if (!g || g->k != Decl::GLOBAL || !is_arr(g->ty)) gen.err(repr(buf) + " is not a buffer (a page-aligned u8[N] with 32 bytes per line)");
        if ((g->addr < 0 || g->addr & 255) && g->layout == Layout::NO && !g->page) gen.err(buf + " must start on a page: place it with \"at\", for example at $6000");
    }
    string src = cat("fn ", nm, "(x: u8, y: u8", s->frames > 1 ? ", f: u8" : "", ") {\n");
    // with a buffer y is finished with sooner, which leaves a register for the sprite pointer
    src += buf.empty() ? picture + pointer : pointer + picture;
    src += cat("  repeat ", s->h, " {\n", repeat("    " + op + "\n", s->bw, "    p.lo += 1\n"));
    if (!buf.empty()) src += cat("    p += ", 33 - s->bw, "\n  }\n}\n");
    else {
        if (s->bw > 1) src += cat("    p.lo -= ", s->bw - 1, "\n");
        src += "    down p\n  }\n}\n";
    }
    write(nm, src);
    for (const char* x : {"_data", "_frames"}) {
        Decl* g = globals.get(sym(*s->n + x));
        if (g && g->label.empty()) settle(g);
    }
    return nm;
}

// ---- fonts
/** Turn a font into bytes: h rows for each character from the first to the last, w / 8 bytes in a row */
void Compiler::font(Decl* f) {
    auto bad = [&](const string& m, int line = 0) { throw CompileError{line ? line : f->line, "font " + *f->n + ": " + m}; };
    if (!((f->w >= 1 && f->w <= 8) || f->w == 16 || f->w == 24 || f->w == 32) || f->h < 1 || f->h > 64) bad("the width is 1 to 8, 16, 24 or 32 pixels, and the height 1 to 64");
    if (f->proportional && f->w > 8) bad("proportional letters are up to 8 pixels wide");
    f->narrow = f->w < 8 || f->proportional; // letters that are not whole bytes wide have to be shifted into place
    f->bw = (f->w + 7) / 8;
    f->size = f->bw * f->h;
    std::map<uint32_t, vector<uint8_t>> pictures;
    std::map<uint32_t, int> widths;
    if (f->from_file) {
        if (f->proportional) bad("a file has no widths, so it cannot be proportional");
        size_t i = f->file->path.find_last_of('/');
        std::ifstream in((i == string::npos ? "" : f->file->path.substr(0, i + 1)) + *f->text, std::ios::binary);
        if (!in) bad("cannot find " + *f->text);
        vector<uint8_t> raw{std::istreambuf_iterator<char>(in), {}};
        if (raw.empty() || raw.size() % f->size || raw.size() / f->size > 224)
            bad(cat(f->text, " should have ", f->size, " bytes for each character, starting with the space"));
        for (size_t c = 0; c < raw.size() / f->size; c++) pictures[uint32_t(32 + c)].assign(raw.begin() + c * f->size, raw.begin() + (c + 1) * f->size);
    }
    for (auto& g : f->groups) {
        auto text = letters(g.letters);
        vector<vector<string>> rows;
        for (auto& r : g.rows) rows.push_back(words_of(r));
        for (size_t i = 0; i < rows.size(); i++)
            if (rows[i].size() != text.size())
                bad(cat("row ", i + 1, " has ", rows[i].size(), " drawings for the ", text.size(), " letters ", repr(g.letters)), g.line);
        for (size_t i = 0; i < text.size(); i++) {
            string letter = repr(utf8(text[i]));
            if (pictures.count(text[i])) bad(letter + " is drawn twice", g.line);
            size_t w = rows[0][i].size();
            bool same = std::all_of(rows.begin(), rows.end(), [&](auto& r) { return r[i].size() == w; });
            if (!same || (f->proportional ? int(w) > f->w : int(w) != f->w))
                bad(cat("every row of ", letter, " must be ", f->proportional ? "at most " : "", f->w, " wide and all the same"), g.line);
            for (auto& r : rows) {
                if (wrong_letters(r[i], "#.")) bad(letter + ": use # for ink and . for paper", g.line);
                string line = r[i];
                line.resize(f->bw * 8, '.');
                for (int b = 0; b < f->bw; b++) pictures[text[i]].push_back(bits(string_view(line).substr(b * 8, 8), "#"));
            }
            widths[text[i]] = int(w);
        }
    }
    if (pictures.empty()) bad("there are no letters in it");
    f->first = int(pictures.begin()->first);
    vector<uint8_t> raw, wide, ones;
    for (uint32_t c = f->first; c <= pictures.rbegin()->first; c++) {
        auto p = pictures.find(c);
        if (p == pictures.end()) raw.resize(raw.size() + f->size);
        else f->has.push_back(c), raw.insert(raw.end(), p->second.begin(), p->second.end());
        int w = widths.count(c) ? widths[c] : 0;
        wide.push_back(uint8_t(w));
        ones.push_back(uint8_t(256 - (256 >> std::min(w, 9))));
    }
    picture_data(f, "_data", std::move(raw));
    if (f->proportional) picture_data(f, "_widths", std::move(wide)), picture_data(f, "_ones", std::move(ones));
}

/** The name of a font stands for a u8* where character 0 would be, so that NAME + ch * bytes is a letter */
void Compiler::font_names() {
    Keep keep;
    for (Decl* g : globals.all()) {
        if (g->k != Decl::FN && g->k != Decl::GLOBAL && g->k != Decl::CONST) continue;
        vector<Node*> found;
        outer_nodes(g, [&](Node* x) {
            if (x->k == K::Name) found.push_back(x);
        });
        for (Node* x : found) {
            Decl* f = globals.get(x->n);
            if (f && f->k == Decl::SPRITE && f->loose) x->n = sym(*x->n + "_data"); // its name stands for its address
            if (f && f->k == Decl::FONT) {
                Node* data = unary(K::Ref, x->line, name(x->line, sym(*f->n + "_data")));
                *x = *bin(x->line, Op::SUB, data, num(x->line, int64_t(f->first) * f->size));
            }
        }
    }
}

static const char* GLYPH_NARROW = R"(fn glyph@end@(c: u8, x: u8, y: u8) {
    var s: u8* = &@font@_data + u16(c - @first@) * @size@
    var n: u8 = x & 7
    var p: u8* = @back@scr(x, y)
    var keep: u16 = @ones@
    if n {
        repeat n bound 7 {
            keep >>= 1
        }
    }
    keep = ~keep
    repeat @h@ {
        var b: u16 = word(*s++, 0)
        if n {
            repeat n bound 7 {
                b >>= 1
            }
        }
        *p = *p & keep.hi | b.hi
        if keep.lo != 255 {
            p.lo += 1
            *p = *p & keep.lo | b.lo
            p.lo -= 1
        }
        down p
    }
}
)";
static const char* GLYPH_BYTES = R"(fn glyph@end@(c: u8, p: u8*) {
    var s: u8* = &@font@_data + u16(c - @first@) * @size@
    repeat @h@ {
@row@        down p@cell@
    }
}
)";
static const char* PRINT_TEXT = R"(fn @full@(s: u8*, @where@@more@) {
@before@    loop {
        var c = *s++
        if c == 0 {
            break
        }
        @if@{
            glyph@end@(c, @at@)
        }
        @on@
    }
@paint@}
)";
static const char* PRINT_NUMBER = R"(fn @full@(v: u16, @where@@more@) {
@before@@sign@    @loop@ {
        var c: u8 = '0'
@digit@
        while v >= @power@ bound 9 {
            v -= @power@
            c += 1
        }
@show@    }
    var c: u8 = v.lo + '0'
    glyph@end@(c, @at@)
@last@
@paint@}
)";
static const char* SIGN = R"(    var sign: u8 = ' '
    if v.hi & $80 {
        v = 0 - v
        sign = '-'
    }
    glyph@end@(sign, @at@)
    @on@
)";

/** Name of the routine that prints text or a number with these options. font is nullptr for the ROM font.
 *  All numbers of digits share one routine. */
Sym Compiler::fontfn(Decl* font, Sym nm, const Node* s, bool is_signed) {
    Keep keep;
    Decl rom;
    rom.n = S_empty;
    rom.h = rom.w = 8;
    rom.bw = 1;
    Decl* f = font ? font : &rom;
    const string& n = *f->n;
    bool digits = s->e, colour = s->d;
    string back = f->narrow ? *s->s : "";
    // letters inside one row of cells need only "inc d" from line to line
    bool cells = !s->pixel && f->h <= 8 && !f->narrow;
    string end = n.empty() ? "" : cat("_", n, cells ? "_cell" : "", back.empty() ? "" : "_back");
    Sym full = sym(cat(nm, end, digits ? "_digits" : "", colour ? "_colour" : "", is_signed ? "_signed" : ""));
    if (globals.get(full)) return full;
    if (font)
        for (const char* part : {"_data", "_widths", "_ones"}) {
            Decl* g = globals.get(sym(n + part));
            if (g && g->label.empty()) settle(g);
        }
    string first = std::to_string(f->first), size = std::to_string(f->size), h = std::to_string(f->h), glyph, where, at, on;
    if (f->narrow) {
        where = "x: u8, y: u8", at = "x, y";
        on = "x += " + (f->proportional ? n + "_widths[c - " + first + "]" : std::to_string(f->w));
        // as many ones as the letter is wide, from the left
        string ones = f->proportional ? "word(" + n + "_ones[c - " + first + "], 0)" : std::to_string((256 - (256 >> f->w)) << 8);
        glyph = with(GLYPH_NARROW, {{"end", end}, {"font", n}, {"first", first}, {"size", size}, {"back", back}, {"ones", ones}, {"h", h}});
    } else {
        where = "p: u8*", at = "p", on = cat("p.lo += ", f->bw);
        if (font) {
            string row = repeat("        *p = *s++\n", f->bw, "        p.lo += 1\n");
            if (f->bw > 1) row += cat("        p.lo -= ", f->bw - 1, "\n");
            glyph = with(GLYPH_BYTES, {{"end", end}, {"font", n}, {"first", first}, {"size", size}, {"h", h}, {"row", row}, {"cell", cells ? " in cell" : ""}});
        }
    }
    string src = globals.get(sym("glyph" + end)) ? "" : glyph;
    // colours: remember where the text starts, and paint every cell it touched when it is done
    string before, paint;
    if (colour && f->narrow) {
        before = "    var x0: u8 = x\n";
        paint = cat("    if x != x0 {\n        tint(", back, "attr(x0 >> 3, y >> 3), (u8(x - 1) >> 3) - (x0 >> 3) + 1, ((y & 7) + ", f->h + 7, ") >> 3, tone)\n    }\n");
    } else if (colour) {
        before = "    var from: u8* = p\n";
        string high = cells ? "1" : cat("((from.hi & 7) + ", f->h + 7, ") >> 3");
        paint = "    if p.lo != from.lo {\n        tint(word(((from.hi >> 3) & 3) | (from.hi & $80) | $58, from.lo), p.lo - from.lo, " + high + ", tone)\n    }\n";
    }
    string more = string(digits ? ", skip: u8" : "") + (colour ? ", tone: u8" : "");
    bool spaces = font && std::find(f->has.begin(), f->has.end(), ' ') == f->has.end() && !f->proportional; // then a space only moves on
    if (nm == S_print_str)
        src += with(PRINT_TEXT, {{"full", *full}, {"where", where}, {"more", more}, {"before", before}, {"if", spaces ? "if c != ' ' " : ""}, {"end", end}, {"at", at}, {"on", on}, {"paint", paint}});
    else {
        string show = "        glyph" + end + "(c, " + at + ")\n        " + on + "\n";
        if (digits) show = "        if i >= skip {\n" + show + "        }\n";
        src += with(PRINT_NUMBER, {{"full", *full}, {"where", where}, {"more", more}, {"before", before}, {"sign", is_signed ? SIGN : ""},
                                   {"loop", digits ? "for i in 0..4" : "unroll 4 as i"}, {"digit", digits ? "        var d: u16 = powers_of_ten[i]" : ""},
                                   {"power", digits ? "d" : "pow(10, 4 - i)"}, {"show", show}, {"last", paint.empty() ? "" : "    " + on}, {"end", end}, {"at", at},
                                   {"on", on}, {"paint", paint}});
    }
    const SrcFile* made = file("<print " + n + ">", src);
    for (Decl* g : parse(src)) {
        g->file = made;
        globals.set(g->n, g);
    }
    return full;
}

// ---- loose sprites: any size, stored once, shifted and flipped while the program runs.
// A sprite is its width in bytes (with the flips it is stored in as bits 6 and 7), its height, and then for every
// byte of every row a pair: the mask, and mask ^ picture. A byte of the buffer becomes (byte | mask) ^ second.
constexpr int PAGES = 14;  // for a shift by n = 1..7: page 2n-2 has b >> n, page 2n-1 has b << 8-n
constexpr int WIDEST = 10; // bytes; the jump into the unrolled row has a range of 127 bytes

void Compiler::loose_sprite(Decl* s) {
    auto bad = [&](const string& m) { throw CompileError{s->line, "sprite " + *s->n + ": " + m}; };
    if (s->w % 8 || s->w < 8 || s->w > WIDEST * 8 || s->h < 1 || s->h > 192)
        bad(cat("the width of a loose sprite is a multiple of 8 up to ", WIDEST * 8, ", and the height 1 to 192"));
    if (s->shifts != 1 || s->mirrored || s->frames != 1) bad("a loose sprite needs no shifts and no mirrored; for frames, make a table of sprites");
    if (int(s->rows.size()) != s->h) bad(cat("expected ", s->h, " rows, found ", s->rows.size()));
    s->masked = true;
    vector<uint8_t> raw = {uint8_t(s->w / 8), uint8_t(s->h)};
    for (size_t i = 0; i < s->rows.size(); i++) {
        const string& r = s->rows[i];
        size_t wide = letters(r).size();
        if (int(wide) != s->w) bad(cat("row ", i + 1, " is ", wide, " wide, expected ", s->w));
        if (wrong_letters(r, "#.o")) bad(cat("row ", i + 1, ": use # for ink, . for see-through, o for solid paper"));
        for (int c = 0; c < s->w; c += 8) {
            uint8_t mask = bits(string_view(r).substr(c, 8), "#o"), ink = bits(string_view(r).substr(c, 8), "#");
            raw.push_back(mask);
            raw.push_back(mask ^ ink);
        }
    }
    picture_data(s, "_data", std::move(raw));
}

vector<Decl*> Compiler::loose_here() {
    vector<Decl*> v;
    for (Decl* g : globals.all())
        if (g->k == Decl::SPRITE && g->loose) v.push_back(g);
    return v;
}

bool Compiler::flips_used() {
    bool found = false;
    for (Decl* g : globals.all())
        if (g->k == Decl::FN) walk(g->body, [&](Node* x) { found |= x->k == K::Draw && x->e; });
    return found;
}

static const char* TABLES = R"(fn build_shift_tables() {
  asm {
    ld l,0
byte: ld a,l
    ld e,0
    ld h,high({shift_tables})
    ld b,7
shift: srl a
    rr e
    ld (hl),a
    inc h
    ld (hl),e
    inc h
    djnz shift
    inc l
    jr nz,byte
@mirror@
  }
}
)";
static const char* MIRROR = R"(
    ld l,0
other: ld e,l
    ld b,8
turn: rr e
    rla
    djnz turn
    ld h,high({shift_tables})+14
    ld (hl),a
    inc l
    jr nz,other
)";
static const char* TURN = R"(fn turn_sprite(s: u8* in hl, f: u8 in c) {
  asm { ; {s} {f}
    ld a,(hl)
    xor c
    and $C0
    ld c,a                  ; the flips to make
    xor (hl)
    ld (hl),a
    and 63
    ld e,a                  ; bytes in a row
    inc hl
    ld d,(hl)               ; rows
    inc hl
    bit 6,c
    jr z,upside

    push hl
    push de
    push bc
    ld ixh,d
    ld a,e
    ld (wide+2),a
    ld (wide2+2),a
    ld d,high({shift_tables})+14
row: ld (begin+1),hl
wide: ld ixl,0
read: ld e,(hl)
    ld a,(de)
    ld c,a
    inc hl
    ld e,(hl)
    ld a,(de)
    ld b,a
    inc hl
    push bc
    dec ixl
    jr nz,read
begin: ld hl,0
wide2: ld ixl,0
write: pop bc
    ld (hl),c
    inc hl
    ld (hl),b
    inc hl
    dec ixl
    jr nz,write
    dec ixh
    jr nz,row
    pop bc
    pop de
    pop hl

upside: bit 7,c
    jr z,out
    ld a,d
    srl a
    jr z,out                ; a single row
    ld ixl,a                ; pairs of rows to exchange
    ld a,d
    dec a
    ex af,af'
    ld a,e
    add a,a
    ld (bytes+1),a
    ld e,a
    ld d,0
    push hl
    ex af,af'
last: add hl,de
    dec a
    jr nz,last
    ex de,hl
    add hl,hl               ; two rows back, after one was passed
    ld (back+1),hl
    pop hl
bytes: ld b,0
swap: ld a,(de)
    ld c,(hl)
    ld (hl),a
    ld a,c
    ld (de),a
    inc hl
    inc de
    djnz swap
    ex de,hl
back: ld bc,0
    or a
    sbc hl,bc
    ex de,hl
    dec ixl
    jr nz,bytes
out:
  }
}
)";
static const char* DRAW_LOOSE = R"(fn @name@(s: u8* in hl, x: u8 in c, y: u8 in b) {
  critical {
    asm { ; {s} {x} {y}
      ld a,(hl)
      and 63
      ld e,a                  ; bytes in a row
      inc hl
      ld d,(hl)               ; rows
      inc hl
      ld a,b
      @above@
      ld a,@lines@
      sub b
      @whole@
      cp d
      jr nc,fits
      ld d,a                  ; the rest is below the bottom
  fits: ld (stack+1),sp
      ld sp,hl
      ld l,c
      ld a,b
      rrca | rrca | rrca
      ld h,a
      and 31
      add a,high({@buffer@})
      ld b,a
      ld a,h
      and $E0
      ld h,a
      ld a,l
      rrca | rrca | rrca
      and 31
      or h
      ld c,a                  ; bc is the place in the buffer
      ld a,l
      and 7
      jr z,straight
      add a,a
      add a,high({shift_tables})-2
      ld h,a
      ld a,@wide@
      sub e
      ld l,a
      add a,a | add a,a | add a,a
      sub l
      add a,a
      ld (blocks-1),a         ; skip 14 bytes for each byte that the row is shorter
      ld a,32
      sub e
      ld (step+1),a
      ld a,d
  row: ex af,af'
      ld a,(bc)
      jr middle
  blocks: @shifted@
  middle: @shifted_rest@
      ld (bc),a
      ld a,c
  step: add a,0
      ld c,a
      cp 32                   ; the first line of a page? c itself may have wrapped at the right edge
      jr c,page
  next: ex af,af'
      dec a
      jp nz,row
      jr stack
  page: inc b
      jp next

  straight: ld a,@wide@
      sub e
      add a,a
      ld l,a
      add a,a
      add a,l
      ld (blocks2-1),a        ; 6 bytes each
      ld a,32
      sub e
      ld (step2+1),a
      ld a,d
  row2: ex af,af'
      jr middle2
  blocks2: @plain@
  middle2: @plain_rest@
      ld a,c
  step2: add a,0
      ld c,a
      cp 32
      jr c,page2
  next2: ex af,af'
      dec a
      jp nz,row2
      jr stack
  page2: inc b
      jp next2
  stack: ld sp,0
  out:
    }
  }
}
)";
static const char* ABOVE = R"(
      cp @lines@
      jr c,inside
      neg                     ; so many rows are above the top
      cp d
      jr nc,out
      ld b,a
      ld a,d
      sub b
      ld d,a
      push de
      ld a,e
      add a,a
      ld e,a
      ld d,0
  skip: add hl,de
      djnz skip
      pop de
  inside: )";

/** The tables, which are filled before main starts */
Decl* Compiler::shift_tables() {
    if (Decl* g = globals.get(S_shift_tables)) return g;
    bool flips = flips_used();
    Decl* g = new Decl();
    g->k = Decl::GLOBAL;
    g->line = 1;
    g->n = S_shift_tables;
    g->ty = t_arr((PAGES + flips) * 256, T_u8);
    g->page = true;
    g->file = file("<shift tables>", "");
    g->label = "_shift_tables";
    auto at = fixed_places.find("shifts");
    if (at != fixed_places.end()) {
        g->addr = at->second.a;
        g->file = memory->file;
        g->line = at->second.line;
    }
    globals.set(g->n, g);
    Decl* f = write(sym("build_shift_tables"), with(TABLES, {{"mirror", flips ? MIRROR : ""}}));
    (*f->body)[0]->cost = 256 * (7 * 51 + 60) + 256 * 300 * flips;
    return g;
}

/** Name of the routine that draws loose sprites in a buffer */
Sym Compiler::loosefn(Sym buf, bool flip, FnGen& gen) {
    Keep keep;
    Decl* g = globals.get(buf);
    if (!g || g->k != Decl::GLOBAL || !is_arr(g->ty)) gen.err(repr(*buf) + " is not a buffer (a page-aligned u8[N] with 32 bytes per line)");
    if ((g->addr < 0 || g->addr & 255) && g->layout == Layout::NO && !g->page) gen.err(*buf + " must start on a page: place it with \"at\", for example at $6000");
    int64_t lines = sizeof_(g->ty) / 32;
    if (lines < 1 || lines > 256) gen.err(cat(buf, " has ", lines, " lines; a buffer for loose sprites has 1 to 256"));
    Sym nm = sym(cat("draw_loose_", buf, flip ? "_flip" : ""));
    if (globals.get(nm)) return nm;
    shift_tables();
    vector<Decl*> sprites = loose_here();
    if (flip) {
        loosefn(buf, false, gen);
        if (!globals.get(sym("turn_sprite"))) {
            Decl* t = write(sym("turn_sprite"), TURN);
            int size = sprites.empty() ? WIDEST * 192 : 0;
            for (Decl* s : sprites) size = std::max(size, s->w / 8 * s->h);
            (*t->body)[0]->cost = size * (135 + 60) + 192 * 90 + 6000;
        }
        write(nm, cat("fn ", nm, "(s: u8*, x: u8, y: u8, flip: u8) {\n    if (*s ^ flip) & $C0 != 0 {\n        turn_sprite(s, flip)\n    }\n    draw_loose_", buf, "(s, x, y)\n}\n"));
        return nm;
    }
    int wide = sprites.empty() ? WIDEST : 0;
    double worst = sprites.empty() ? 170 * 192 * WIDEST : 0;
    for (Decl* s : sprites) {
        wide = std::max(wide, s->w / 8);
        worst = std::max(worst, double((s->w / 8 * 80 + 97) * s->h));
    }
    string shifted = "pop de | ld l,e | or (hl) | ld l,d | xor (hl) | ld (bc),a | inc c | inc h | ld l,e | ld a,(bc) | or (hl) | ld l,d | xor (hl) | dec h";
    string plain = "pop de | ld a,(bc) | or e | xor d | ld (bc),a | inc c";
    Decl* f = write(nm, with(DRAW_LOOSE, {{"name", *nm}, {"above", lines < 256 ? ABOVE : ""}, {"lines", std::to_string(lines & 255)}, {"whole", lines == 256 ? "jr z,fits" : ""},
                                          {"buffer", *buf}, {"wide", std::to_string(wide)}, {"shifted", shifted}, {"shifted_rest", repeat(shifted, wide - 1, " | ")},
                                          {"plain", plain}, {"plain_rest", repeat(plain, wide - 1, " | ")}}));
    (*(*f->body)[0]->body)[0]->cost = worst + 600 + (lines < 256 ? 64 * 24 : 0);
    return nm;
}
