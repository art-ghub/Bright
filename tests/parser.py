"""Bright: lexer, AST and parser."""

import re


class CompileError(Exception):
    """An error in the source. When several were found, this is the first and "all" has every (file, line, message)."""

    def __init__(self, line, msg):
        super().__init__(msg)
        self.line = line
        self.msg = msg
        self.all = []


# A line that begins with one of these, not indented, starts a new declaration whatever came before.
DECLARATIONS = {
    *(
        "target",
        "ram",
        "when",
        "memory",
        "import",
        "const",
        "enum",
        "bits",
        "var",
        "table",
        "struct",
        "sprite",
        "font",
        "bank",
    ),
    *("interrupt", "inline", "fn", "assert"),
}


class N:
    """AST node: kind, line, and free-form attributes."""

    def __init__(self, k, line, **kw):
        self.k = k
        self.line = line
        self.__dict__.update(kw)

    def __repr__(self):
        return f"{self.k}({', '.join(f'{a}={v!r}' for a, v in self.__dict__.items() if a not in ('k','line'))})"


TOK = re.compile(
    r"""
 (?P<ws>[ \t\r]+|//[^\n]*) | (?P<nl>\n) | (?P<str>"[^"\n]*") | (?P<chr>'[^'\n]')
 | (?P<num>\$[0-9a-fA-F_]+|0x[0-9a-fA-F_]+|0b[01_]+|\d[\d_]*(?:\.\d+)?)
 | (?P<id>[A-Za-z_]\w*)
 | (?P<op>\.\.|\+\+|<<=|>>=|<<|>>|->|==|!=|<=|>=|&&|\|\||[-+&|^]=|[-+*/%&|^~!<>=(){}\[\],.:;@])
""",
    re.X,
)


def lex(src, errors=None, starts=None):
    """Split source text into (kind, value, line) tokens. Notes the lines where declarations start."""
    toks, pos, line, depth = [], 0, 1, 0
    while pos < len(src):
        m = TOK.match(src, pos)
        if not m:
            if errors is None:
                raise CompileError(line, f"unexpected character {src[pos]!r}")
            errors.append((line, f"unexpected character {src[pos]!r}"))
            pos += 1
            continue
        k, t = m.lastgroup, m.group()
        if (
            k == "id"
            and t in DECLARATIONS
            and (pos == 0 or src[pos - 1] == "\n")
            and src[m.end() : m.end() + 1] in " \t"
        ):
            if starts is not None:
                starts.add(line)
            depth = 0
            if toks and toks[-1][0] != "nl":
                toks.append(("nl", "\n", toks[-1][2]))
        pos = m.end()
        if k == "ws":
            continue
        if k == "nl":
            if (
                depth == 0
                and toks
                and toks[-1][0] != "nl"
                and not (toks[-1][0] == "op" and toks[-1][1] not in (")", "]", "}", "++"))
            ):
                toks.append(("nl", "\n", line))
            line += 1
            continue
        if k == "id" and t == "asm":
            b = src.index("{", pos)
            d, i = 1, b + 1
            while d:
                if i >= len(src):
                    raise CompileError(line, "unterminated asm block")
                d += (src[i] == "{") - (src[i] == "}")
                i += 1
            body = src[b + 1 : i - 1]
            toks.append(("asm", body, line))
            line += body.count("\n")
            pos = i
            continue
        if k == "num":
            s = t.replace("_", "")
            v = int(s[1:], 16) if s[0] == "$" else float(s) if "." in s else int(s, 0) if not s.isdigit() else int(s)
            toks.append(("num", v, line))
            continue
        if k == "str":
            toks.append(("str", t[1:-1], line))
            continue
        if k == "chr":
            toks.append(("num", ord(t[1]), line))
            continue
        if k == "op":
            if t in "([":
                depth += 1
            if t in ")]":
                depth = max(0, depth - 1)
            if t == ";":
                k, t = "nl", "\n"
        toks.append((k, t, line))
    toks += [("nl", "\n", line), ("eof", "", line)]
    return toks


PREC = [
    ["||"],
    ["&&"],
    ["==", "!=", "<", ">", "<=", ">="],
    ["|"],
    ["^"],
    ["&"],
    ["<<", ">>"],
    ["+", "-"],
    ["*", "/", "%"],
]
R8N = {"b", "c", "d", "e", "h", "l"}
R16N = {"bc", "de", "hl", "ix", "iy"}
HALVES = {"ixh", "ixl", "iyh", "iyl"}


class Parser:
    def __init__(self, src, errors=None):
        """With a list for errors, parsing goes on after a mistake and puts every (line, message) in it."""
        self.errors, self.starts = errors, set()
        self.t = lex(src, errors, self.starts)
        self.i = 0

    def starting(self, inside=False):
        """Does a declaration start here, at the edge of the page? Inside a function some words are statements too."""
        if inside and self.tok[1] in ("var", "const", "assert"):
            return False
        return self.tok[0] == "id" and self.line in self.starts and (self.i == 0 or self.t[self.i - 1][2] < self.line)

    def found(self):
        """The current token, for a message."""
        return {"nl": "the end of the line", "eof": "the end of the file"}.get(self.tok[0]) or repr(self.tok[1])

    @property
    def tok(self):
        return self.t[self.i]

    @property
    def line(self):
        return self.tok[2]

    def err(self, m):
        raise CompileError(self.line, m)

    def next(self):
        self.i += 1
        return self.t[self.i - 1]

    def at(self, v, k=None):
        return self.tok[1] == v and self.tok[0] in ((k,) if k else ("id", "op"))

    def accept(self, v):
        if self.at(v):
            self.i += 1
            return True
        return False

    def expect(self, v):
        if not self.accept(v):
            self.err(f"expected {v!r}, found {self.found()}")

    def ident(self):
        if self.tok[0] != "id":
            self.err(f"expected a name, found {self.found()}")
        return self.next()[1]

    def number(self, what):
        if self.tok[0] != "num" or not isinstance(self.tok[1], int):
            self.err(f"{what} must be a whole number, found {self.found()}")
        return self.next()[1]

    def nls(self):
        while self.tok[0] == "nl":
            self.i += 1

    def endl(self):
        """The end of a statement."""
        if self.at("}"):
            return
        if self.tok[0] not in ("nl", "eof"):
            self.err(f"unexpected {self.found()}")
        self.nls()

    # ---- types
    def type(self):
        """A type, written as in C: u16* is a pointer, u8[8] an array, u16*[20] an array of 20 pointers.

        u8[11][15] is 11 rows of 15, indexed in the same order.
        """
        if self.at("[") or self.at("*"):
            self.err("* and [size] come after the type: u16*, u8[20], u16*[20]")
        n = self.ident()
        if n == "fn":
            t = self.fn_type()
        else:
            t = "u8" if n == "bool" else n if n in ("u8", "i8", "u16", "i16") else ("struct", n)
        while True:
            line = self.line
            if self.accept("*"):
                t = ("ptr", t)
                # the lexer joins lines after an operator, but here the star ends the declaration
                if self.line > line and self.tok[0] not in ("nl", "eof") and not self.at(")"):
                    self.t.insert(self.i, ("nl", "\n", line))
            elif self.at("["):
                dims = []
                while self.accept("["):
                    dims.append(None if self.accept("_") else self.expr())
                    self.expect("]")
                for d in reversed(dims):
                    t = ("arr", d, t)
            else:
                return t

    def fn_type(self):
        """The rest of fn(u8, Thing*) -> u8, the type of a pointer to a function."""
        self.expect("(")
        params = []
        while not self.accept(")"):
            if self.tok[0] == "id" and self.t[self.i + 1][:2] == ("op", ":"):
                self.i += 2  # a name, for the reader
            params.append(self.type())
            if not self.accept(","):
                self.expect(")")
                break
        ret = None
        if self.accept("->"):
            ret = self.ident()
            ret = "u8" if ret == "bool" else ret if ret in ("u8", "i8", "u16", "i16") else ("struct", ret)
            while self.accept("*"):
                ret = ("ptr", ret)
        return ("ptr", ("fn", tuple(params), ret))

    # ---- expressions
    def expr(self, lvl=0):
        """Binary operators, by precedence level."""
        if lvl == len(PREC):
            return self.unary()
        a = self.expr(lvl + 1)
        while self.tok[0] == "op" and self.tok[1] in PREC[lvl]:
            ln = self.line
            op = self.next()[1]
            a = N("Bin", ln, op=op, a=a, b=self.expr(lvl + 1))
        return a

    def unary(self):
        """Prefix operators."""
        ln = self.line
        for op in "-~!":
            if self.accept(op):
                return N("Un", ln, op=op, a=self.unary())
        if self.accept("&"):
            return N("Ref", ln, a=self.unary())
        if self.accept("*"):
            p = self.unary()
            post = self.accept("++")
            return N("Deref", ln, p=p, post=post)
        return self.postfix()

    def postfix(self):
        """Names, numbers, calls, indexing and fields."""
        ln = self.line
        k, v, _ = self.tok
        if k == "num":
            self.i += 1
            e = N("Num", ln, v=v)
        elif k == "str":
            self.i += 1
            e = N("Str", ln, v=v)
        elif self.accept("("):
            e = self.expr()
            self.expect(")")
        elif self.at("["):
            self.i += 1
            xs = []
            while not self.accept("]"):
                xs.append(self.expr())
                if not self.accept(","):
                    self.expect("]")
                    break
            return N("List", ln, xs=xs)
        elif k == "id":
            self.i += 1
            e = N("Name", ln, n=v)
        else:
            self.err(f"expected an expression, found {self.found()}")
        while True:
            ln = self.line
            if self.at("("):
                self.i += 1
                args = []
                while not self.accept(")"):
                    args.append(self.expr())
                    if not self.accept(","):
                        self.expect(")")
                        break
                if e.k == "Name":
                    e = N("Call", ln, f=e.n, args=args)
                else:  # through a pointer
                    e = N("Call", ln, f="", target=e, args=args)
            elif self.accept("["):
                i = self.expr()
                self.expect("]")
                e = N("Index", ln, a=e, i=i)
            elif self.accept("."):
                e = N("Field", ln, a=e, f=self.ident())
            else:
                return e

    # ---- declarations
    def module(self):
        ds = []
        self.nls()
        while self.tok[0] != "eof":
            begin = self.i
            try:
                ds += self.decl(None)
                self.endl()
            except CompileError as e:
                if self.errors is None:
                    raise
                self.errors.append((e.line, e.msg))
                self.i = max(self.i, begin + 1)
                while self.tok[0] != "eof" and not self.starting():
                    self.i += 1
        return ds

    def decl(self, bank):
        """One top-level declaration; bank is set inside a bank block."""
        ln = self.line
        w = self.ident()
        if w in ("target", "ram"):
            names = [self.next()[1]]
            while self.accept(","):
                names.append(self.next()[1])
            return [N("Target", ln, names=names)]
        if w == "when":
            d = N("When", ln, cond=self.expr(), yes=self.decls(bank), no=[], bank=bank)
            if self.accept("else"):
                d.no = [self.decl(bank)[0]] if self.at("when") else self.decls(bank)
            return [d]
        if w == "org":
            self.err("org is now part of the memory block: memory { program $8000 }")
        if w == "memory":
            self.expect("{")
            self.nls()
            items = []
            while not self.accept("}"):
                il = self.line
                name = self.ident()
                if name == "interrupts" and self.accept("off"):
                    items.append((name, il, "off", None))
                    self.endl()
                    continue
                lo = self.expr()
                items.append((name, il, lo, self.expr() if self.accept("..") else None))
                self.endl()
            return [N("Memory", ln, items=items)]
        if w == "import":
            if self.tok[0] != "str":
                self.err("import needs a file name string")
            return [N("Import", ln, v=self.next()[1], bank=bank)]
        if w == "const":
            n = self.ident()
            self.expect("=")
            return [N("Const", ln, n=n, e=self.expr())]
        if w == "assert":
            return [self.s_assert(ln)]
        if w == "enum":
            n = self.ident()
            self.expect("{")
            self.nls()
            items = []
            while not self.accept("}"):
                il = self.line
                items.append((self.ident(), il, self.expr() if self.accept("=") else None))
                if not self.accept(",") and self.tok[0] != "nl" and not self.at("}"):
                    self.err(f"expected ',' or '}}', found {self.found()}")
                self.nls()
            if not items:
                raise CompileError(ln, f"enum {n} has no names in it")
            return [N("Enum", ln, n=n, items=items)]
        if w == "bits":
            n = self.ident()
            self.expect("{")
            self.nls()
            items = []
            while not self.accept("}"):
                il = self.line
                items.append((self.ident(), il, self.expr() if self.accept("=") else None))
                if not self.accept(",") and self.tok[0] != "nl" and not self.at("}"):
                    self.err(f"expected ',' or '}}', found {self.found()}")
                self.nls()
            return [N("Bits", ln, n=n, items=items)]
        if w == "var":
            n = self.ident()
            self.expect(":")
            ty = self.type()
            at = self.expr() if self.accept("at") else None
            on_page = bool(at) and self.accept("aligned")
            if at and self.at("="):
                self.err('a var placed with "at" is not part of the program file, so it cannot have an initial value')
            return [
                N(
                    "Global",
                    ln,
                    n=n,
                    ty=ty,
                    init=self.expr() if self.accept("=") else None,
                    bank=bank,
                    ro=False,
                    layout=None,
                    at=at,
                    on_page=on_page,
                )
            ]
        if w == "table":
            n = self.ident()
            self.expect(":")
            ty = self.type()
            lay = None
            if self.accept("aligned"):
                lay = "align"
            elif self.accept("split"):
                lay = "split"
            self.expect("=")
            if self.accept("|"):
                v = self.ident()
                self.expect("|")
                init = N("Lam", ln, v=v, e=self.expr())
            elif self.accept("incbin"):
                init = N("Incbin", ln, v=self.next()[1])
            else:
                init = self.expr()
            return [N("Global", ln, n=n, ty=ty, init=init, bank=bank, ro=True, layout=lay)]
        if w == "struct":
            n = self.ident()
            self.expect("{")
            fs = []
            self.nls()
            while not self.accept("}"):
                f = self.ident()
                self.expect(":")
                fs.append((f, self.type()))
                self.accept(",")
                self.nls()
            return [N("Struct", ln, n=n, fs=fs)]
        if w == "sprite":
            n = self.ident()
            s = N("Sprite", ln, n=n, bank=bank, shifts=1, masked=False, mirrored=False, frames=1, rows=[])
            s.loose = False
            s.w = self.number("the width")
            self.expect("by") if self.at("by") else self.expect(",")
            s.h = self.number("the height")
            while not self.accept("{"):
                o = self.ident()
                if o in ("masked", "mirrored", "loose"):
                    setattr(s, o, True)
                elif o in ("shifts", "frames"):
                    setattr(s, o, self.number(f"the number of {o}"))
                else:
                    self.err(f"unknown sprite option {o!r}")
            self.nls()
            while not self.accept("}"):
                if self.tok[0] != "str":
                    self.err("sprite rows are strings")
                s.rows.append(self.next()[1])
                self.nls()
            return [s]
        if w == "font":
            return [self.font(ln, bank)]
        if w == "bank":
            n = self.number("the bank")
            self.expect("{")
            self.nls()
            ds = []
            if bank is not None:
                self.err("banks do not nest")
            while not self.accept("}"):
                ds += self.decl(n)
                self.endl()
            return ds
        irq = inl = False
        if w == "interrupt":
            irq = True
            w = self.ident()
        elif w == "inline":
            inl = True
            w = self.ident()
        if w == "fn":
            n = self.ident()
            self.expect("(")
            ps = []
            while not self.accept(")"):
                pl = self.line
                p = self.ident()
                self.expect(":")
                ty = self.type()
                ps.append(N("Param", pl, n=p, ty=ty, reg=self.reg()))
                self.accept(",")
            ret = self.type() if self.accept("->") else None
            bud = self.expr() if self.accept("budget") else None
            return [N("Fn", ln, n=n, ps=ps, ret=ret, budget=bud, body=self.block(), bank=bank, irq=irq, inline=inl)]
        raise CompileError(ln, f"unknown declaration {w!r}")

    def decls(self, bank):
        """Declarations between braces."""
        ds = []
        self.expect("{")
        self.nls()
        while not self.accept("}"):
            ds += self.decl(bank)
            self.endl()
        return ds

    def font(self, ln, bank):
        """font NAME W by H [proportional] { "ABC" and H rows of drawings, side by side ... }, or incbin "file"."""
        f = N("Font", ln, n=self.ident(), bank=bank, proportional=False, groups=[], incbin=None)
        f.w = self.number("the width")
        self.expect("by")
        f.h = self.number("the height")
        f.proportional = self.accept("proportional")
        if self.accept("incbin"):
            if self.tok[0] != "str":
                self.err("incbin needs a file name string")
            f.incbin = self.next()[1]
            return f
        self.expect("{")
        self.nls()
        while not self.accept("}"):
            line, strings = self.line, []
            for i in range(f.h + 1):
                if self.tok[0] != "str":
                    self.err(f"a font is a string of letters, then {f.h} rows that draw them side by side")
                strings.append(self.next()[1])
                self.nls()
            f.groups.append((line, strings[0], strings[1:]))
        return f

    def reg(self):
        """An optional "in hl", "in ixl", "in shadow de" or "in mem" after a declaration."""
        if not self.accept("in"):
            return None
        shadow = self.accept("shadow")
        r = self.ident()
        if shadow and r not in R8N and r not in ("bc", "de", "hl"):
            self.err(f"there is no shadow {r}; the shadow registers are b c d e h l bc de hl")
        if r not in R8N and r not in R16N and r not in HALVES and r != "mem":
            self.err(
                f"{r!r} is not a register you can bind (b c d e h l bc de hl ix iy ixh ixl iyh iyl, shadow ..., or mem)"
            )
        return r + "'" if shadow else r

    # ---- statements
    def block(self):
        """Statements between braces."""
        opened = self.line
        self.expect("{")
        self.nls()
        ss = []
        while not self.accept("}"):
            if self.tok[0] == "eof" or self.starting(True):
                self.err(f"missing '}}': the block that starts in line {opened} does not end")
            begin = self.i
            try:
                ss.append(self.stmt())
                self.endl()
            except CompileError as e:
                if self.errors is None or self.tok[0] == "eof" or self.starting(True):
                    raise
                self.errors.append((e.line, e.msg))
                self.skip(begin)
        return ss

    def skip(self, begin):
        """After a mistake, go to the end of the statement that started at token "begin"."""
        depth, i = 0, begin
        while self.t[i][0] != "eof":
            k, v, ln = self.t[i]
            if (
                i > begin
                and k == "id"
                and v not in ("var", "const", "assert")
                and ln in self.starts
                and self.t[i - 1][2] < ln
            ):
                break
            if k == "op" and v == "}":
                if depth == 0 and i >= self.i:
                    break
                depth -= 1
            depth += k == "op" and v == "{"
            if i >= self.i and depth <= 0 and k == "nl":
                break
            i += 1
        self.i = i
        self.nls()

    def stmt(self):
        """One statement."""
        ln = self.line
        k, w, _ = self.tok
        if k == "asm":
            self.i += 1
            return N("Asm", ln, v=w)
        if self.at("{"):
            return N("Block", ln, body=self.block())
        if k == "id":
            nx = self.t[self.i + 1]
            if nx[:2] == ("op", ":"):
                self.i += 2
                self.nls()
                s = self.stmt()
                if s.k not in ("While", "Repeat", "For", "Each"):
                    raise CompileError(ln, f"the label {w!r} must stand before loop, while, repeat or for")
                s.label = w
                return s
            plain = nx[0] == "op" and nx[1] in ("=", ".", "[", "(", "+=", "-=", "&=", "|=", "^=", "<<=", ">>=", "++")
            f = getattr(self, "s_" + w, None)
            if f and not (
                plain
                and not (
                    nx[1] == "("
                    and w
                    in ("if", "while", "match", "return", "print", "border", "unroll", "repeat")
                    + ("push", "out", "stack", "assert")
                )
            ):
                self.i += 1
                return f(ln)
        e = self.expr()
        for op in ("=", "+=", "-=", "&=", "|=", "^=", "<<=", ">>="):
            if self.accept(op):
                return N("Assign", ln, l=e, op=op[:-1], r=self.expr())
        if self.accept("++"):
            return N("Assign", ln, l=e, op="+", r=N("Num", ln, v=1), inc=True)
        if e.k != "Call":
            raise CompileError(ln, "this expression does nothing; expected a statement")
        return N("Expr", ln, e=e)

    def s_var(self, ln):
        n = self.ident()
        ty = self.type() if self.accept(":") else None
        r = self.reg()
        e = self.expr() if self.accept("=") else None
        if ty is None and e is None:
            self.err("a local needs a type or an initial value")
        return N("Var", ln, n=n, ty=ty, reg=r, e=e)

    def s_const(self, ln):
        n = self.ident()
        self.expect("=")
        return N("LConst", ln, n=n, e=self.expr())

    def s_assert(self, ln):
        e = self.expr()
        m = None
        if self.accept(","):
            if self.tok[0] != "str":
                self.err("the message of an assert is a string")
            m = self.next()[1]
        return N("Assert", ln, e=e, m=m)

    def s_if(self, ln):
        c = self.expr()
        t = self.block()
        f = None
        j = self.i
        self.nls()
        if self.accept("else"):
            l2 = self.line
            f = [self.s_if(l2)] if self.accept("if") else self.block()
        else:
            self.i = j
        return N("If", ln, c=c, t=t, f=f)

    def s_match(self, ln):
        e = self.expr()
        self.expect("{")
        self.nls()
        cs = []
        els = None
        while not self.accept("}"):
            if els is not None:
                self.err("else must be the last case")
            if self.accept("else"):
                els = self.block()
            else:
                vs = [self.case()]
                while self.accept(","):
                    vs.append(self.case())
                cs.append((vs, self.block()))
            self.nls()
        return N("Match", ln, e=e, cases=cs, els=els)

    def case(self):
        """A value of a match, or a range A..B with both ends in it."""
        e = self.expr()
        return N("Range", e.line, a=e, b=self.expr()) if self.accept("..") else e

    def s_while(self, ln):
        c = self.expr()
        b = self.expr() if self.accept("bound") else None
        return N("While", ln, c=c, bound=b, body=self.block())

    def s_loop(self, ln):
        return N("While", ln, c=N("Num", ln, v=1), bound=None, body=self.block())

    def s_repeat(self, ln):
        n = self.expr()
        lim = self.expr() if self.accept("bound") else None
        v = self.ident() if self.accept("as") else None
        return N("Repeat", ln, bound=lim, n=n, v=v, reg=self.reg(), body=self.block())

    def s_unroll(self, ln):
        n = self.expr()
        v = self.ident() if self.accept("as") else None
        return N("Unroll", ln, n=n, v=v, body=self.block())

    def s_for(self, ln):
        v = self.ident()
        self.expect("in")
        a = self.expr()
        if self.accept(".."):
            b = self.expr()
            st = self.expr() if self.accept("step") else None
            return N("For", ln, v=v, a=a, b=b, step=st, body=self.block())
        return N("Each", ln, v=v, a=a, body=self.block())

    def s_break(self, ln):
        return N("Break", ln, to=self.next()[1] if self.tok[0] == "id" else None)

    def s_continue(self, ln):
        return N("Continue", ln, to=self.next()[1] if self.tok[0] == "id" else None)

    def s_return(self, ln):
        return N("Return", ln, e=None if self.tok[0] == "nl" or self.at("}") else self.expr())

    def s_critical(self, ln):
        return N("Critical", ln, body=self.block())

    def s_with(self, ln):
        self.expect("bank")
        n = self.expr()
        return N("WithBank", ln, n=n, body=self.block())

    def s_stack(self, ln):
        p = self.expr()
        return N("Stack", ln, p=p, body=self.block())

    def s_push(self, ln):
        return N("Push", ln, e=self.expr())

    def s_wait(self, ln):
        self.expect("frame")
        return N("Wait", ln)

    def s_flip(self, ln):
        return N("Flip", ln)

    def s_border(self, ln):
        return N("Out", ln, p=N("Num", ln, v=254), e=self.expr())

    def s_out(self, ln):
        p = self.expr()
        self.expect(",")
        return N("Out", ln, p=p, e=self.expr())

    def s_down(self, ln):
        p = self.ident()
        c = False
        if self.accept("in"):
            self.expect("cell")
            c = True
        return N("Down", ln, p=p, cell=c)

    def back(self, buf=False):
        if self.accept("to"):
            if self.accept("back"):
                return "back_"
            if buf:
                return ">" + self.ident()
            self.err('expected "to back"')
        return ""

    def s_draw(self, ln):
        n = f = p = None
        if self.accept("*"):  # a loose sprite, by its address
            p = self.postfix()
        else:
            n = self.ident()
        if n and self.accept("["):
            f = self.expr()
            self.expect("]")
        self.expect("at")
        x = self.expr()
        self.expect(",")
        y = self.expr()
        m = self.next()[1]
        if m not in ("set", "or", "xor", "mask", "erase"):
            self.err("draw mode must be set, or, xor, mask or erase")
        back = self.back(True)
        flip = self.expr() if self.accept("flip") else None
        return N("Draw", ln, n=n, p=p, f=f, x=x, y=y, m=m, back=back, flip=flip)

    def s_print(self, ln):
        e = self.expr()
        self.expect("at")
        pixel = self.at("pixel") and self.t[self.i + 1][0] in ("id", "num")
        if pixel:
            self.i += 1
        x = self.expr()
        self.expect(",")
        y = self.expr()
        # the options come in any order, each at most once
        o = {"font": None, "colour": None, "digits": None, "back": ""}
        while self.tok[0] == "id":
            w = self.tok[1]
            key = "back" if w == "to" else w
            if key not in o:
                self.err(f"print has no option {w!r}; there are font, colour, digits and to back")
            if o[key]:
                self.err(f"{w!r} is there twice")
            if w == "to":
                o[key] = self.back()
            else:
                self.i += 1
                o[key] = self.ident() if w == "font" else self.expr()
        font = o["font"]
        if pixel and font is None:
            self.err('"at pixel" needs a font of your own: print ... at pixel x, y font NAME')
        return N("Print", ln, e=e, x=x, y=y, pixel=pixel, **o)
