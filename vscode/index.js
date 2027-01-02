// Where every name of a Bright program is declared and used. Nothing here knows about VS Code.
"use strict"
const path = require("path")

const TOKEN = /(\/\/[^\n]*)|(\n)|("[^"\n]*")|('[^'\n]')|(\$[0-9a-fA-F_]+|0x[0-9a-fA-F_]+|0b[01_]+|\d[\d_]*(?:\.\d+)?)|([A-Za-z_]\w*)|(\.\.|\+\+|<<=|>>=|<<|>>|->|==|!=|<=|>=|&&|\|\||[-+&|^]=|[^\s\w])/g
const set = s => new Set(s.split(" "))
const DECLARE = set("target ram when memory import const enum bits var table struct sprite font bank interrupt inline fn assert")
const BASIC = set("u8 i8 u16 i16 bool")
const CONTROL = "if else match while loop repeat for in unroll break continue return var const asm critical exact stack push out nextreg border draw print flip down wait until with"
// Words after which an operand comes. After an operand itself, a word can only belong to the language: x at y, z mask
const BEFORE = set(CONTROL + " at to font by digits colour flip step bound as bank pixel budget cost not aligned split sprite table shifts frames")
const BUILTIN = {
    scr: "scr(x, y): address of the screen byte with pixel x, y", cell: "cell(col, row): top line of a character cell", attr: "attr(col, row): address of its colours",
    back_scr: "back_scr(x, y): scr on the hidden screen", back_cell: "back_cell(col, row): cell on the hidden screen", back_attr: "back_attr(col, row): attr on the hidden screen",
    key: "key(NAME): is the key pressed", word: "word(hi, lo): a u16 of two bytes", ptr: "ptr(address)", high: "high(v): the upper byte", low: "low(v): the lower byte",
    abs: "abs(x)", distance: "distance(a, b): the difference of two u8, whichever is bigger", pop: "pop(): a word from the stack block", fill: "fill(address, count, value)",
    copy: "copy(to, from, count)", sizeof: "sizeof(type or variable)", len: "len(array or enum)", sin: "sin(x), at compile time", cos: "cos(x), at compile time",
    min: "min(a, b), at compile time", max: "max(a, b), at compile time", round: "round(x), at compile time", int: "int(x), at compile time", pow: "pow(a, b), at compile time", atan2: "atan2(y, x), at compile time",
}

/** Help for words that are not functions */
const ABOUT = {
    exact: "exact N { }: takes exactly N T-states, whichever way the code goes. Quicker branches wait for slower ones",
    until: "wait until N: go on N T-states after the interrupt that ended \"wait frame\"",
    wait: "wait frame: wait for the next interrupt. wait until N: go on N T-states after it",
    stack: "stack address { }: push and pop() write and read memory at this address",
    sp: "sp = address: move the pointer of a stack block",
    FRAME_T: "T-states in a frame of this machine", LINE_T: "T-states in a scan line of this machine",
    SCREEN_T: "T-states from the interrupt until the ULA reads the first byte of the picture",
}

const WORDS = new Set([...CONTROL.split(" "), ...DECLARE, ...BASIC, ...Object.keys(BUILTIN), ..."true false main back lo hi".split(" ")])

/** One source file: its tokens, declarations and imports. A declaration is
 *  {name, kind, file, line, col, base, detail, doc, end, members, params, owner, from, to} */
class File {
    constructor(name, text) {
        this.name = name
        this.lines = text.split(/\r?\n/)
        this.globals = []
        this.locals = []
        this.imports = []
        this.lex(text)
        this.byText = new Map()
        this.tokens.forEach((t, i) => t.k === "id" && (this.byText.get(t.t) || this.byText.set(t.t, []).get(t.t)).push(i))
        this.i = 0
        this.top()
    }

    lex(text) {
        const out = (this.tokens = [])
        let line = 0, start = 0, asm = 0 // asm: 1 before its brace, 2 inside
        TOKEN.lastIndex = 0
        for (let m; (m = TOKEN.exec(text)); ) {
            const col = m.index - start
            if (m[2]) {
                line++
                start = m.index + 1
                continue
            }
            if (asm === 2) {
                if (m[0] === ";") {
                    const nl = text.indexOf("\n", m.index)
                    TOKEN.lastIndex = nl < 0 ? text.length : nl
                } else if (m[0] === "}") {
                    asm = 0
                    out.push({ k: "op", t: "}", line, col })
                } else if (m[0] === "{") {
                    const name = /^\{(\w+)\}/.exec(text.slice(m.index, m.index + 80))
                    if (name) {
                        out.push({ k: "id", t: name[1], line, col: col + 1, asm: true })
                        TOKEN.lastIndex = m.index + name[0].length
                    }
                }
                continue
            }
            if (m[1]) continue
            const k = m[3] ? "str" : m[4] || m[5] ? "num" : m[6] ? "id" : "op"
            out.push({ k, t: m[0], line, col })
            if (k === "id" && m[0] === "asm") asm = 1
            else if (asm === 1 && m[0] === "{") asm = 2
        }
    }

    // ---- reading declarations
    at(t, i = this.i) {
        return !!this.tokens[i] && this.tokens[i].t === t && this.tokens[i].k !== "str"
    }

    accept(t) {
        if (!this.at(t)) return false
        this.i++
        return true
    }

    /** Does the token begin a line? */
    fresh(i) {
        return i === 0 || this.tokens[i].line > this.tokens[i - 1].line
    }

    /** The comment lines right above */
    doc(line) {
        const out = []
        while (--line >= 0 && /^\s*\/\//.test(this.lines[line])) out.unshift(this.lines[line].replace(/^\s*\/\/ ?/, ""))
        return out.join("\n")
    }

    declare(i, kind, more = {}) {
        const { t, line, col } = this.tokens[i]
        const code = this.lines[line].trim()
        const after = /\s\/\/\s*(.*)$/.exec(code)
        return { name: t, kind, file: this, line, col, token: i, end: line, detail: code.replace(/\s*\/\/.*$/, ""), doc: this.doc(line) || (after ? after[1] : ""), ...more }
    }

    /** A type; gives the name it is made of */
    type() {
        const t = this.tokens[this.i]
        if (!t || t.k !== "id") return undefined
        this.i++
        if (t.t === "fn") {
            this.skip("(", ")")
            if (this.accept("->")) this.type()
            return "fn"
        }
        while (this.at("*") || this.at("[")) this.accept("*") || this.skip("[", "]")
        return t.t
    }

    /** Past a bracketed piece that begins here */
    skip(open, close) {
        if (!this.at(open)) return
        let depth = 0
        for (; this.i < this.tokens.length; this.i++) {
            depth += this.at(open) - this.at(close)
            if (!depth) return void this.i++
        }
    }

    top() {
        const T = this.tokens
        let lambda
        while (this.i < T.length) {
            const i = this.i, t = T[i]
            const starts = t.k === "id" && DECLARE.has(t.t) && (this.fresh(i) || "{}".includes(T[i - 1].t) || ["interrupt", "inline"].includes(T[i - 1].t))
            this.i++
            if (!starts) {
                if (t.t === "|" && t.k === "op" && this.at("=", i - 1) && this.at("|", i + 2)) {
                    lambda = this.declare(i + 1, "local", { from: i + 1, to: T.length, base: "u8" })
                    this.locals.push(lambda)
                }
                continue
            }
            if (lambda) lambda = void (lambda.to = i)
            const n = this.i, name = T[n] && T[n].k === "id"
            if (t.t === "import" && T[n] && T[n].k === "str") this.imports.push({ name: T[n].t.slice(1, -1), token: n })
            else if (t.t === "memory") this.memory()
            else if (!name) continue
            else if (t.t === "const" || t.t === "sprite" || t.t === "font") {
                this.i++
                const d = this.declare(n, t.t)
                this.globals.push(d)
                if (t.t !== "const") {
                    while (this.i < T.length && !this.at("{") && T[this.i].line === t.line) this.i++
                    this.skip("{", "}")
                    d.end = T[this.i - 1].line
                }
            } else if (t.t === "var" || t.t === "table") {
                this.i++
                this.globals.push(this.declare(n, t.t, { base: this.accept(":") ? this.type() : undefined }))
            } else if (["enum", "bits", "struct"].includes(t.t)) this.members(t.t, n)
            else if (t.t === "fn") this.fn(n)
        }
    }

    members(kind, n) {
        const T = this.tokens
        const d = this.declare(n, kind, { members: [] })
        this.i++
        const from = this.i
        this.skip("{", "}")
        const end = this.i
        d.end = T[end - 1].line
        this.i = from + 1
        while (this.i < end - 1) {
            const i = this.i++
            if (T[i].k !== "id" || !(this.at("{", i - 1) || this.at(",", i - 1) || this.fresh(i))) continue
            const m = this.declare(i, { enum: "enum name", bits: "bit", struct: "field" }[kind], { owner: d })
            if (kind === "struct") {
                const a = this.i
                m.base = this.accept(":") ? this.type() : undefined
                m.detail = `${T[i].t}: ${this.text(a + 1, this.i)}`
            } else m.detail = kind === "enum" ? `${T[i].t}, one of ${d.name}` : `${d.name}.${T[i].t}`
            d.members.push(m)
            if (kind === "enum") this.globals.push(m)
        }
        this.i = end
        this.globals.push(d)
    }

    /** Tokens as text, for types */
    text(a, b) {
        return this.tokens.slice(a, b).map(t => t.t + (t.t === "," ? " " : "")).join("")
    }

    memory() {
        const from = this.i
        this.skip("{", "}")
        for (let i = from + 1; i < this.i; i++)
            if (this.tokens[i].k === "id" && this.fresh(i) && !["program", "stack", "interrupts", "shifts"].includes(this.tokens[i].t)) this.globals.push(this.declare(i, "region"))
    }

    fn(n) {
        const T = this.tokens
        const d = this.declare(n, "fn", { params: [] })
        this.globals.push(d)
        this.i++
        const open = this.i
        this.skip("(", ")")
        const close = this.i
        this.i = open + 1
        const local = (i, more) => {
            const x = this.declare(i, "local", { from: i, to: T.length, fn: d, ...more })
            this.locals.push(x)
            return x
        }
        while (this.i < close - 1) {
            const i = this.i++
            if (T[i].k !== "id" || !this.at(":")) continue
            this.i++
            const base = this.type()
            d.params.push(local(i, { kind: "parameter", base, detail: `${T[i].t}: ${this.text(i + 2, this.i)}` }))
        }
        this.i = close
        if (this.accept("->")) {
            const a = this.i
            d.base = this.type()
            d.returns = this.text(a, this.i)
        }
        while (this.i < T.length && !this.at("{")) this.i++
        // the body: names live to the end of their block
        const blocks = []
        let next = [...d.params] // wait for the block that opens next
        for (; this.i < T.length; this.i++) {
            const i = this.i, t = T[i]
            if (t.asm || t.k === "str" || t.k === "num") continue
            if (t.t === "{") {
                blocks.push(next)
                next = []
            } else if (t.t === "}") {
                for (const x of blocks.pop() || []) x.to = i
                if (!blocks.length) break
            } else if (t.k === "id" && T[i + 1] && T[i + 1].k === "id") {
                const n = i + 1
                if ((t.t === "var" || t.t === "const") && this.begins(i)) {
                    const x = local(n)
                    let last = n // what is after "=" does not see the new name yet
                    while (T[last + 1] && T[last + 1].line === t.line && !this.at("}", last + 1)) last++
                    x.after = last
                    this.i = n + 1
                    if (t.t === "var" && this.accept(":")) x.base = this.type()
                    else if (this.accept("=")) x.init = this.i
                    if (t.t === "const") x.kind = "const"
                    this.i = n
                    blocks[blocks.length - 1].push(x)
                } else if (t.t === "for" && this.at("in", i + 2)) next.push(local(n, { init: i + 3, detail: `for ${T[n].t} in …` }))
                else if (t.t === "as") next.push(local(n, { base: "u8" }))
            } else if (t.k === "id" && this.at(":", i + 1) && this.begins(i)) {
                const x = local(i, { kind: "label" })
                let j = i + 2, depth = 0
                while (T[j] && !(this.at("{", j) && !depth)) j++
                for (; T[j]; j++) {
                    depth += this.at("{", j) - this.at("}", j)
                    if (!depth) break
                }
                x.to = j
            }
        }
        d.end = T[Math.min(this.i, T.length - 1)].line
        this.i++
        d.detail = this.lines[d.line].trim().replace(/\s*\{[^{]*$/, "")
    }

    /** Can a statement begin at this token? */
    begins(i) {
        return this.fresh(i) || this.at("{", i - 1) || this.at("}", i - 1)
    }

    // ---- looking around
    tokenAt(line, col) {
        const i = this.tokens.findIndex(t => t.line === line && t.k !== "op" && t.col <= col && col <= t.col + t.t.length)
        return i < 0 ? undefined : i
    }

    /** Is the word part of the language here, like "mask" in "draw gem at x, y mask"? */
    language(i) {
        const T = this.tokens, p = T[i - 1]
        if (T[i].asm || !p || p.line !== T[i].line) return false
        if (p.t === "in" && !this.at("for", i - 3)) return true // a register, or "down p in cell"
        if (p.t === "(" && this.at("key", i - 2)) return true
        if (p.t === "wait") return true
        if (p.k === "id") return !p.asm && !BEFORE.has(p.t) && !DECLARE.has(p.t)
        return p.k === "num" || p.k === "str" || p.t === ")" || p.t === "]"
    }

    localsAt(i) {
        return this.locals.filter(d => d.token === i || (d.from < i && i <= d.to && !(d.after >= i)))
    }
}

/** All files. The name of a file is its full path. */
class Index {
    /** read(path) gives the text or undefined; prelude is the path of the standard library */
    constructor(read, prelude) {
        Object.assign(this, { read, prelude, files: new Map(), saved: new Map() })
    }

    /** A new text for a file */
    update(name, text) {
        const old = this.files.get(name)
        if (old && old.source === text) return old
        const f = new File(name, text)
        f.source = text
        this.files.set(name, f)
        this.saved.clear()
        return f
    }

    remove(name) {
        this.files.delete(name)
        this.saved.clear()
    }

    file(name) {
        if (!this.files.has(name)) {
            const text = this.read(name)
            if (text === undefined) return undefined
            this.update(name, text)
        }
        return this.files.get(name)
    }

    imported(f, i) {
        return path.resolve(path.dirname(f.name), i.name)
    }

    /** A file with all it imports */
    closure(name, seen = new Set()) {
        const f = seen.has(name) ? undefined : this.file(name)
        if (f) {
            seen.add(name)
            for (const i of f.imports) this.closure(this.imported(f, i), seen)
        }
        return seen
    }

    /** The main files of the programs that a file belongs to; without a name, of all programs */
    mains(name) {
        const all = [...this.files.keys()].filter(x => x !== this.prelude)
        const inside = new Set(all.flatMap(x => this.files.get(x).imports.map(i => this.imported(this.files.get(x), i))))
        const runs = x => this.file(x).globals.some(d => d.kind === "fn" && d.name === "main")
        return all.filter(x => !inside.has(x) && (!name || this.closure(x).has(name)) && [...this.closure(x)].some(runs)).sort()
    }

    /** The files of the programs that a file belongs to, the standard library last */
    program(name) {
        const key = "program " + name
        if (!this.saved.has(key)) {
            const all = this.closure(name)
            for (const other of [...this.files.keys()]) {
                const c = this.closure(other)
                if (c.has(name)) c.forEach(x => all.add(x))
            }
            if (this.prelude && this.file(this.prelude)) {
                all.delete(this.prelude)
                all.add(this.prelude)
            }
            const files = [...all].map(x => this.file(x))
            const names = new Map()
            for (const f of files)
                for (const d of f.globals) {
                    const have = names.get(d.name)
                    if (!have) names.set(d.name, [d])
                    else if (f.name !== this.prelude) have.push(d) // a program can replace what the library has
                }
            this.saved.set(key, { files, names })
        }
        return this.saved.get(key)
    }

    /** The declarations a token stands for; more than one if "when" chooses between them */
    resolve(f, i) {
        const t = f.tokens[i]
        if (!t || t.k !== "id") return []
        const T = f.tokens
        const own = f.globals.concat(...f.globals.map(d => (d.members && d.kind !== "enum" ? d.members : []))).filter(d => d.token === i)
        if (own.length) return own
        const local = f.localsAt(i).filter(d => d.name === t.t)
        if (local.some(d => d.token === i)) return local.filter(d => d.token === i)
        if (!t.asm && f.at(".", i - 1)) return this.member(f, i)
        if (f.language(i)) return []
        const label = i > 0 && T[i - 1].line === t.line && ["break", "continue"].includes(T[i - 1].t)
        const near = local.filter(d => (d.kind === "label") === label).sort((a, b) => b.token - a.token)
        if (near.length || label) return near.slice(0, 1)
        return this.program(f.name).names.get(t.t) || []
    }

    /** What is after a point */
    member(f, i) {
        const name = f.tokens[i].t
        const { files } = this.program(f.name)
        const owners = this.owners(f, i - 2)
        if (owners.length) return owners.flatMap(d => d.members.filter(m => m.name === name))
        if (name === "lo" || name === "hi") return []
        return files.flatMap(x => x.globals.filter(d => d.members && d.kind !== "enum").flatMap(d => d.members.filter(m => m.name === name)))
    }

    /** The structs or bits that the expression ending at a token has the type of */
    owners(f, i) {
        const { names } = this.program(f.name)
        const type = base => (names.get(base) || []).filter(d => d.members)
        for (const [open, close] of [["(", ")"], ["[", "]"], ["(", ")"], ["[", "]"], ["[", "]"]]) {
            if (!f.at(close, i)) continue
            const group = i
            let depth = 0
            for (; i >= 0; i--) {
                depth += f.at(close, i) - f.at(open, i)
                if (!depth) break
            }
            i--
            // brackets around an expression, not a call: (*p).x
            if (open === "(" && !(i >= 0 && f.tokens[i].k === "id" && !BEFORE.has(f.tokens[i].t))) return this.typed(f, i + 2, group)
        }
        const found = i >= 0 ? this.resolve(f, i) : []
        return found.flatMap(d => (d.members ? [d] : type(this.base(d))))
    }

    /** The name of the type of a declaration, worked out from its first value if none is given */
    base(d, depth = 0) {
        if (d.base || d.init === undefined || depth > 8 || d.busy) return d.base
        d.busy = true
        try {
            const o = this.typed(d.file, d.init, d.file.tokens.length)[0]
            return o && o.name
        } finally {
            d.busy = false
        }
    }

    /** The struct that an expression beginning at a token is about: &a[1].b gives the type of b */
    typed(f, i, end) {
        while (i < end && (f.at("&", i) || f.at("*", i) || f.at("(", i))) i++
        if (i >= end || !f.tokens[i] || f.tokens[i].k !== "id") return []
        const save = f.i
        f.i = i + 1
        let last = i
        while (f.i < end) {
            if (f.at("[")) f.skip("[", "]")
            else if (f.at("(")) f.skip("(", ")")
            else if (f.at(".")) f.i += 2
            else break
            last = f.i - 1
        }
        f.i = save
        // number of elements or a field of a basic type: no struct
        return this.owners(f, last)
    }

    /** All places a declaration is named: [file, token index] */
    references(f, i) {
        const defs = new Set(this.resolve(f, i))
        if (!defs.size) return []
        const name = f.tokens[i].t
        // what "when" chooses between has one name
        const same = [...defs].find(d => !d.owner && f.globals.length && this.program(d.file.name).names.get(name)?.includes(d))
        if (same) this.program(same.file.name).names.get(name).forEach(d => defs.add(d))
        const files = new Set(this.program(f.name).files)
        for (const d of defs) if (d.file.name !== this.prelude) this.program(d.file.name).files.forEach(x => files.add(x))
        const out = []
        for (const x of files) for (const j of x.byText.get(name) || []) if (this.resolve(x, j).some(d => defs.has(d))) out.push([x, j])
        return out
    }

    /** Give the thing at a token another name. Returns the places, or throws an Error that says why not. */
    rename(f, i, to) {
        const from = f.tokens[i].t
        if (!/^[A-Za-z_]\w*$/.test(to)) throw Error(`${JSON.stringify(to)} cannot be a name: use letters, digits and _`)
        if (WORDS.has(to)) throw Error(`${to} is a word of the language`)
        const places = this.references(f, i)
        if (to === from || !places.length) return []
        const where = ([x, j]) => `${path.basename(x.name)}:${x.tokens[j].line + 1}`
        for (const [x, j] of places) {
            if (x.name === this.prelude) throw Error(`${from} is used in the standard library`)
            if (new Set(this.resolve(x, j).map(d => d.owner)).size > 1) throw Error(`${where([x, j])}: cannot tell which struct this ${from} belongs to`)
        }
        // try it on a copy: afterwards every name must stand for the same thing as before
        const texts = new Map()
        for (const [x, j] of places) texts.has(x) ? texts.get(x).add(j) : texts.set(x, new Set([j]))
        const copy = new Index(this.read, this.prelude)
        for (const x of this.files.values()) {
            const lines = x.source.split("\n")
            const js = [...(texts.get(x) || [])].map(j => x.tokens[j]).sort((a, b) => b.line - a.line || b.col - a.col)
            for (const t of js) lines[t.line] = lines[t.line].slice(0, t.col) + to + lines[t.line].slice(t.col + from.length)
            copy.update(x.name, lines.join("\n"))
        }
        const id = d => d.file.name + ":" + d.token
        for (const x of this.files.values()) {
            const y = copy.files.get(x.name)
            for (const j of new Set([...(x.byText.get(to) || []), ...(x.byText.get(from) || [])])) {
                const before = this.resolve(x, j).map(id).sort().join(), after = copy.resolve(y, j).map(id).sort().join()
                if (before !== after) throw Error(`${where([x, j])}: ${to} already means something else here`)
            }
            for (const d of x.globals)
                if (d.name === to && places.some(([z, j]) => z.globals.some(g => g.token === j) && this.program(z.name).files.includes(x))) throw Error(`there is already a ${d.kind} ${to} in ${path.basename(x.name)}:${d.line + 1}`)
        }
        for (const [x, j] of places) {
            const y = copy.files.get(x.name)
            const twin = y.locals.find(d => d.token === j)
            if (twin && y.locals.some(d => d !== twin && d.name === to && d.to === twin.to && d.fn.token === twin.fn.token)) throw Error(`${where([x, j])}: there is already a ${to} in this block`)
            const owner = y.globals.find(d => d.members && d.members.some(m => m.token === j))
            if (owner && owner.members.filter(m => m.name === to).length > 1) throw Error(`${owner.name} already has a ${to}`)
        }
        return places
    }

    /** The call that a place is inside of: {fn, argument} */
    call(f, line, col) {
        let i = f.tokens.findIndex(t => t.line > line || (t.line === line && t.col >= col))
        i = (i < 0 ? f.tokens.length : i) - 1
        let depth = 0, argument = 0
        for (; i > 0; i--) {
            const t = f.tokens[i]
            if (t.k !== "op") continue
            if (t.t === "{" || t.t === "}") return undefined
            if (t.t === ")" || t.t === "]") depth++
            else if (t.t === "(" || t.t === "[") {
                if (depth) depth--
                else if (t.t === "[") return undefined
                else {
                    const fn = this.resolve(f, i - 1).find(d => d.kind === "fn")
                    return fn && { fn, argument }
                }
            } else if (t.t === "," && !depth) argument++
        }
        return undefined
    }
}

module.exports = { File, Index, ABOUT, BUILTIN, BASIC, CONTROL, DECLARE }
