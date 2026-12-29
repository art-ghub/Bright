// What the .dbg file of a Bright program says, and how to turn registers and memory into values.
// Nothing here knows about VS Code, so that it can be tested alone.
"use strict"

const REGISTERS = ["PC", "AF", "BC", "DE", "HL", "IX", "IY", "BC'", "DE'", "HL'"]
const HEX = (v, n) => "$" + v.toString(16).toUpperCase().padStart(n, "0")

class Program {
    constructor(text) {
        const d = JSON.parse(text)
        if (d.version !== 1) throw Error("this .dbg file is from another version of the compiler")
        Object.assign(this, d)
        this.at = new Map() // page:address -> range; of several at one address the last one counts
        for (const r of d.ranges) this.at.set(r[0] + ":" + r[1], r)
        this.sorted = [...this.at.values()].sort((a, b) => a[0] - b[0] || a[1] - b[1])
        this.byName = new Map(d.variables.map(v => [v[0], v]))
        this.enumNames = {}
        for (const [n, names] of Object.entries(d.enums)) this.enumNames[n] = new Map(Object.entries(names).map(([k, v]) => [v, k]))
    }

    /** The locals at an address, or undefined where no Bright code is. exact: a statement begins right here. */
    scope(page, pc) {
        const at = this.at.get(page + ":" + pc)
        if (at) return at[2] === null ? undefined : { ...this.scopes[at[2]], exact: !!at[3] }
        let found
        for (const r of this.sorted) if (r[0] === page && r[1] < pc) found = r
        return found && found[2] !== null ? { ...this.scopes[found[2]], exact: false } : undefined
    }

    swapped(page, pc) {
        return this.exx.some(([p, a, b]) => p === page && a <= pc && pc <= b)
    }

    size(t) {
        if (typeof t === "string") return t.endsWith("8") ? 1 : 2
        switch (t[0]) {
            case "arr": return t[1] * this.size(t[2])
            case "struct": return this.structs[t[1]].size
            case "bits": return 1
            case "enum": return Math.max(0, ...this.enumNames[t[1]].keys()) > 255 ? 2 : 1
        }
        return 2
    }

    typeName(t) {
        if (typeof t === "string") return t
        if (t[0] === "ptr") return this.typeName(t[1]) + "*"
        if (t[0] === "arr") return `${this.typeName(t[2])}[${t[1]}]`
        return t[1]
    }
}

/** The machine as it stands at one stop. read(address, length) gives a promise of bytes. */
class Stop {
    constructor(program, registers, slots, read) {
        Object.assign(this, { program, registers, slots, cache: new Map() })
        this.fetch = read
        this.pc = registers.PC
        this.page = slots[this.pc >> 13]
        this.scope = program.scope(this.page, this.pc)
        this.swapped = program.swapped(this.page, this.pc)
    }

    /** Memory in blocks of 32 bytes, each asked for once. */
    async read(a, n) {
        const out = []
        for (let i = a >> 5; i <= (a + n - 1) >> 5; i++) {
            const at = (i & 0x7ff) * 32
            if (!this.cache.has(at)) this.cache.set(at, this.fetch(at, 32))
            out.push(...(await this.cache.get(at)))
        }
        return out.slice(a & 31, (a & 31) + n)
    }

    register(name) {
        let r = name.toUpperCase()
        const shadow = r.endsWith("'")
        if (shadow) r = r.slice(0, -1)
        const index = r[0] === "I"
        const pair = index ? r.slice(0, 2) : r.length === 2 ? r : { B: "BC", C: "BC", D: "DE", E: "DE", H: "HL", L: "HL", A: "AF" }[r]
        const v = this.registers[pair + (!index && pair !== "AF" && shadow !== this.swapped ? "'" : "")]
        if (r === pair) return v
        const high = index ? r[2] === "H" : "BDHA".includes(r)
        return high ? v >> 8 : v & 255
    }

    /** Everything that has a name here: {name, type, place, value} */
    locals() {
        return (this.scope ? this.scope.locals : []).map(([name, type, p]) => {
            if (p === null) return { name, type, gone: true }
            if (typeof p === "number") return { name, type, value: p, where: "a constant" }
            if (typeof p === "string") return { name, type, value: this.register(p), where: p }
            return { name, type, address: p.at, where: "at " + HEX(p.at, 4) }
        })
    }

    global(name) {
        const v = this.program.byName.get(name)
        if (!v) return undefined
        const [, type, page, address, , split] = v
        const mapped = this.slots[address >> 13] === page
        return { name, type, address, split: !!split, where: "at " + HEX(address, 4), away: mapped ? undefined : page >> 1 }
    }

    /** The number in a variable; undefined for structs and arrays */
    async number(v) {
        if (v.gone || v.away !== undefined || ["arr", "struct"].includes(v.type[0])) return undefined
        if (v.value === undefined) {
            const b = await this.read(v.address, 1)
            if (this.program.size(v.type) > 1) b.push(...(await this.read(v.high === undefined ? v.address + 1 : v.high, 1)))
            v.value = b[0] + (b[1] || 0) * 256
        }
        return v.value
    }

    /** The value as text. depth: how far to look into structs and arrays */
    async text(v, depth = 1) {
        const P = this.program, t = v.type
        if (v.gone) return "not used any more"
        if (v.away !== undefined) return `in bank ${v.away}, which is not mapped now`
        if (t[0] === "arr" || t[0] === "struct") {
            if (!depth) return P.typeName(t)
            const kids = await this.children(v, 0, 8)
            const parts = []
            for (const k of kids) parts.push((t[0] === "arr" ? "" : k.name + ": ") + (await this.text(k, depth - 1)))
            if (t[0] === "arr" && t[1] > 8) parts.push("…")
            return t[0] === "arr" ? `[${parts.join(", ")}]` : `{${parts.join(", ")}}`
        }
        const n = await this.number(v)
        if (t === "i8") return String((n & 255) - (n & 128 ? 256 : 0))
        if (t === "i16") return String(n - (n & 32768 ? 65536 : 0))
        if (t[0] === "ptr") return HEX(n, 4)
        if (t[0] === "fn") {
            const f = P.functions.find(f => f[2] === n && this.slots[n >> 13] === f[1])
            return f ? `${f[0]} (${HEX(n, 4)})` : HEX(n, 4)
        }
        if (t[0] === "enum") return P.enumNames[t[1]].has(n) ? `${P.enumNames[t[1]].get(n)} (${n})` : String(n)
        if (t[0] === "bits") {
            const on = Object.entries(P.bits[t[1]]).filter(([, b]) => n & (1 << b)).map(([k]) => k)
            return `${on.join(" | ") || "none"} (${HEX(n, 2)})`
        }
        return `${n} (${HEX(n, t === "u8" ? 2 : 4)})`
    }

    count(v) {
        const t = v.type
        if (v.gone || v.away !== undefined) return 0
        return t[0] === "arr" ? t[1] : t[0] === "struct" ? this.program.structs[t[1]].fields.length : t[0] === "ptr" ? this.count({ type: t[1] }) || 1 : 0
    }

    /** The parts of an array or struct; what a pointer points at */
    async children(v, from = 0, n = 256) {
        let t = v.type, a = v.address
        const P = this.program
        if (!this.count(v)) return []
        if (t[0] === "ptr") {
            a = await this.number(v)
            t = t[1]
            if (!["arr", "struct"].includes(t[0])) return [{ name: "*" + v.name, type: t, address: a, where: "at " + HEX(a, 4) }]
        }
        const part = (name, type, address, high) => ({ name, type, address: address & 0xffff, high, where: "at " + HEX(address & 0xffff, 4) })
        if (t[0] === "struct") return P.structs[t[1]].fields.map(([name, type, o]) => part(name, type, a + o)).slice(from, from + n)
        const out = [], size = P.size(t[2])
        for (let i = from; i < Math.min(t[1], from + n); i++)
            out.push(v.split ? part(`[${i}]`, t[2], a + i, a + 256 + i) : part(`[${i}]`, t[2], a + i * size))
        return out
    }

    find(name) {
        return this.locals().find(v => v.name === name) || this.global(name)
    }

    /** What an expression like a.b[i].c stands for; undefined if it is not a variable */
    async resolve(text) {
        const P = this.program
        const [first, ...steps] = [...text.matchAll(/^\w+|\.\w+|\[\w+\]/g)].map(m => m[0])
        let v = this.find(first)
        for (const step of steps) {
            if (!v || v.gone || v.away !== undefined) return v
            const name = step.replace(/\W/g, "")
            if (step[0] === "[") {
                const i = await this.index(name)
                let { type, address, split } = v
                if (type[0] === "ptr") address = await this.number(v)
                else if (type[0] !== "arr") return undefined
                if (i === undefined) return undefined
                type = type[type.length - 1]
                address = (address + i * (split ? 1 : P.size(type))) & 0xffff
                v = { name: step, type, address, high: split ? address + 256 : undefined, where: "at " + HEX(address, 4) }
            } else if (v.type[0] === "struct" || (v.type[0] === "ptr" && v.type[1][0] === "struct")) {
                v = (await this.children(v)).find(k => k.name === name)
            } else if (name === "lo" || name === "hi") {
                const n = await this.number(v)
                if (n === undefined) return undefined
                v = { name, type: "u8", value: name === "hi" ? n >> 8 : n & 255, where: v.where }
            } else return undefined
        }
        return v
    }

    async index(name) {
        if (/^\d/.test(name)) return Number(name)
        const v = this.find(name)
        if (v) return this.number(v)
        for (const names of Object.values(this.program.enums)) if (name in names) return names[name]
        return undefined
    }
}

/** The names in a line of source that are not in a comment or a string: [name, column] */
function namesIn(line) {
    const clean = line.replace(/"[^"]*"|'[^']'/g, s => " ".repeat(s.length)).replace(/\/\/.*/, "")
    return [...clean.matchAll(/(?<![\w.$])[A-Za-z_]\w*/g)].map(m => [m[0], m.index])
}

/** The variable at a column, with everything in front of it: in a.b[2].c at b it is a.b */
function expressionAt(line, column) {
    for (const m of line.matchAll(/(?<![\w.$])[A-Za-z_]\w*(?:\.\w+|\[\w+\])*/g)) {
        if (column < m.index || column >= m.index + m[0].length) continue
        const at = column - m.index
        let end = at
        while (/\w/.test(m[0][end] || "")) end++
        const inside = m[0].slice(0, at).lastIndexOf("[")
        if (inside >= 0 && !m[0].slice(inside, at).includes("]")) {
            const word = m[0].slice(inside + 1, end)
            return /^\d/.test(word) ? undefined : { text: word, start: m.index + inside + 1, end: m.index + end }
        }
        if (m[0][end] === "]") end++
        return { text: m[0].slice(0, end), start: m.index, end: m.index + end }
    }
    return undefined
}

module.exports = { Program, Stop, REGISTERS, namesIn, expressionAt, HEX }
