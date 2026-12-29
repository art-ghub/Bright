// Bright in VS Code: builds programs, and shows local variables while DeZog debugs them.
// DeZog runs the program. This only asks it for registers and memory, and knows from the .dbg file what they mean.
"use strict"
const fs = require("fs")
const path = require("path")
const vscode = require("vscode")
const { Program, Stop, REGISTERS, namesIn, expressionAt } = require("./debuginfo")
const navigate = require("./navigate")
const { Project } = require("./project")

const PAGE = 100 // elements of a long array shown together

/** One debug session of a Bright program */
class Session {
    constructor(session) {
        this.session = session
        this.program = undefined
        this.problem = undefined // why there is nothing to show
        this.stop = undefined // a promise of a Stop, or undefined while the program runs
        this.hovers = new Map() // expression -> text
        const c = session.configuration
        const root = c.rootFolder || (session.workspaceFolder && session.workspaceFolder.uri.fsPath) || "."
        for (const s of Array.isArray(c.sjasmplus) ? c.sjasmplus : []) {
            const sld = path.resolve(root, String(s.path))
            const dbg = sld.replace(/\.sld$/i, ".dbg")
            try {
                if (dbg !== sld && fs.existsSync(dbg)) this.program = new Program(fs.readFileSync(dbg, "utf8"))
                else if (/\.bri\|/.test(fs.readFileSync(sld, "utf8"))) this.problem = `${path.basename(dbg)} is missing. Build the program with --sld again.`
            } catch (e) {
                this.problem = `${path.basename(dbg)}: ${e.message}`
            }
        }
    }

    get ours() {
        return !!(this.program || this.problem)
    }

    async command(text) {
        const r = await this.session.customRequest("evaluate", { expression: text, context: "repl" })
        const s = String(r.result).trim()
        if (/^Error/.test(s)) throw Error(s)
        return s
    }

    /** Ask for the registers and for what is mapped where */
    async look() {
        const registers = {}
        for (const r of REGISTERS) registers[r] = parseInt(await this.command(`-eval "${r}"`), 10)
        const slots = /Slots: \[([\d, ]+)\]/.exec(await this.command("-address PC"))
        if (!slots) throw Error("DeZog does not say which banks are mapped")
        return new Stop(this.program, registers, slots[1].split(",").map(Number), async (a, n) =>
            (await this.command(`-md ${a} ${n}`)).split(/\s+/).map(x => parseInt(x, 16))
        )
    }

    stopped() {
        this.hovers.clear()
        if (this.program) {
            this.stop = this.look()
            this.stop.catch(() => {}) // whoever shows it reports the error
        }
    }
}

/** The panel in the debug sidebar */
class Panel {
    constructor() {
        this.changed = new vscode.EventEmitter()
        this.onDidChangeTreeData = this.changed.event
        this.view = vscode.window.createTreeView("bright.variables", { treeDataProvider: this })
        this.session = undefined
    }

    show(session) {
        this.session = session
        this.changed.fire(undefined)
    }

    getTreeItem(x) {
        return x.item
    }

    async getChildren(x) {
        const s = this.session
        if (x) return x.children()
        this.view.message = undefined
        if (!s) return []
        if (s.problem) this.view.message = s.problem
        if (!s.program || !s.stop) return []
        let stop
        try {
            stop = await s.stop
        } catch (e) {
            this.view.message = e.message
            return []
        }
        if (!stop.scope) this.view.message = "This is not code of a .bri file."
        else if (!stop.scope.exact) this.view.message = `In the middle of a line of ${stop.scope.fn}: a value can be half way to its next one.`
        const rows = await Promise.all(stop.locals().map(v => this.row(stop, v)))
        const all = new vscode.TreeItem("Globals", vscode.TreeItemCollapsibleState.Collapsed)
        all.id = "globals"
        const files = new Map()
        for (const v of stop.program.variables) {
            const f = stop.program.files[v[4][0]]
            files.set(f, [...(files.get(f) || []), stop.global(v[0])])
        }
        const list = vs => () => Promise.all(vs.map(v => this.row(stop, v, "g.")))
        rows.push({
            item: all,
            children: async () => {
                if (files.size < 2) return list([...files.values()].flat())()
                return [...files].map(([f, vs]) => {
                    const item = new vscode.TreeItem(path.basename(f), vscode.TreeItemCollapsibleState.Collapsed)
                    item.id = "g." + f
                    return { item, children: list(vs) }
                })
            },
        })
        return rows
    }

    async row(stop, v, above = "") {
        const parts = stop.count(v)
        const item = new vscode.TreeItem(v.name, vscode.TreeItemCollapsibleState[parts ? "Collapsed" : "None"])
        item.id = above + v.name // keeps open what was open when the program stops again
        let text
        try {
            text = await stop.text(v)
        } catch (e) {
            text = e.message
        }
        item.description = text
        item.tooltip = `${v.name}: ${stop.program.typeName(v.type)}${v.where ? ", " + v.where : ""}\n${text}`
        item.iconPath = new vscode.ThemeIcon(v.gone || v.away !== undefined ? "circle-slash" : parts ? "symbol-structure" : "symbol-variable")
        return {
            item,
            children: async () => {
                const rows = async (from, n) => Promise.all((await stop.children(v, from, n)).map(k => this.row(stop, k, item.id + ".")))
                if (parts <= PAGE) return rows(0, PAGE)
                const groups = []
                for (let i = 0; i < parts; i += PAGE) {
                    const g = new vscode.TreeItem(`[${i}..${Math.min(parts, i + PAGE) - 1}]`, vscode.TreeItemCollapsibleState.Collapsed)
                    g.id = `${item.id}[${i}..`
                    groups.push({ item: g, children: () => rows(i, PAGE) })
                }
                return groups
            },
        }
    }
}

const sessions = new Map()
const current = () => vscode.debug.activeDebugSession && sessions.get(vscode.debug.activeDebugSession.id)

/** Sees the messages between VS Code and DeZog */
function tracker(session, panel) {
    const s = new Session(session)
    if (!s.ours) return undefined
    sessions.set(session.id, s)
    vscode.commands.executeCommand("setContext", "bright.debugging", true)
    panel.show(s)
    let timer
    const asked = new Map() // number of a request for a hover -> expression
    return {
        onWillReceiveMessage(m) {
            if (m.type === "request" && m.command === "evaluate" && m.arguments && m.arguments.context === "hover") asked.set(m.seq, m.arguments.expression)
        },
        onDidSendMessage(m) {
            if (m.type === "event" && m.event === "stopped") {
                clearTimeout(timer)
                s.stopped()
                panel.show(s)
            } else if (m.type === "event" && m.event === "continued") running()
            else if (m.type === "response" && ["continue", "next", "stepIn", "stepOut", "reverseContinue", "stepBack"].includes(m.command) && m.success) running()
            else if (m.type === "response" && asked.has(m.request_seq)) {
                // DeZog knows names only as addresses, so its text is replaced with the value
                const text = s.hovers.get(asked.get(m.request_seq))
                asked.delete(m.request_seq)
                if (text !== undefined) {
                    m.success = true
                    m.body = { result: text, variablesReference: 0 }
                }
            }
        },
        onWillStopSession() {
            clearTimeout(timer)
            sessions.delete(session.id)
            panel.show(undefined)
            vscode.commands.executeCommand("setContext", "bright.debugging", false)
        },
    }

    /** Values stay for a moment, so that they do not flicker when stepping */
    function running() {
        s.hovers.clear()
        clearTimeout(timer)
        timer = setTimeout(() => {
            s.stop = undefined
            panel.show(s)
        }, 400)
    }
}

/** A variable for a hover: its type and value */
async function describe(text) {
    const s = current()
    const stop = s && s.stop && (await s.stop.catch(() => undefined))
    const v = stop && (await stop.resolve(text))
    return v && `${stop.program.typeName(v.type)}  ${await stop.text(v)}`
}

const inlineValues = {
    async provideInlineValues(document, visible, context) {
        const s = current()
        const stop = s && s.stop && (await s.stop.catch(() => undefined))
        if (!stop || !stop.scope) return []
        const last = context.stoppedLocation.end.line
        let first = last
        while (first > 0 && !/^\s*((inline|interrupt)\s+)*fn\s/.test(document.lineAt(first).text)) first--
        const out = []
        for (let n = Math.max(first, visible.start.line); n <= Math.min(last, visible.end.line); n++) {
            const done = new Set()
            for (const [name, at] of namesIn(document.lineAt(n).text)) {
                if (done.has(name)) continue
                done.add(name)
                const v = stop.find(name)
                if (!v || v.gone || v.away !== undefined || v.type[0] === "arr" || v.type[0] === "struct") continue
                out.push(new vscode.InlineValueText(new vscode.Range(n, at, n, at + name.length), `${name} = ${await stop.text(v)}`))
            }
        }
        return out
    },
}

const hoverNames = {
    async provideEvaluatableExpression(document, position) {
        const e = expressionAt(document.lineAt(position.line).text, position.character)
        if (!e) return undefined
        const text = await describe(e.text)
        if (text === undefined) {
            const word = document.getWordRangeAtPosition(position, /\w+'?/) // a register in an asm block, for DeZog
            return word && new vscode.EvaluatableExpression(word)
        }
        const s = current()
        if (s) s.hovers.set(e.text, text)
        return new vscode.EvaluatableExpression(new vscode.Range(position.line, e.start, position.line, e.end), e.text)
    },
}

const here = fs.realpathSync(__dirname) // a link, when the extension is used from its repo
const root = path.join(here, "..")
const packed = fs.existsSync(path.join(here, "prelude.bri")) // made by the target vsix

/** The compiler in the extension or built in its repo, or else the one on the PATH, unless the settings name another */
function compilerPath() {
    const set = vscode.workspace.getConfiguration("bright").get("compiler")
    if (set) return set
    if (packed) {
        const own = path.join(here, "bin", process.platform === "win32" ? "bright.exe" : "bright")
        try {
            fs.accessSync(own, fs.constants.X_OK)
        } catch (e) {
            if (fs.existsSync(own)) fs.chmodSync(own, 0o755)
        }
        return own
    }
    const built = ["bright", "Release/bright.exe", "bright.exe"].map(x => path.join(root, "build", x)) // newest wins
    const time = p => (fs.existsSync(p) ? fs.statSync(p).mtimeMs : 0)
    const best = built.reduce((a, b) => (time(b) > time(a) ? b : a))
    return time(best) ? best : "bright"
}

const tasks = {
    provideTasks() {
        return [this.task({ type: "bright", file: "${file}" }, vscode.TaskScope.Workspace, "build this file")]
    },
    resolveTask(t) {
        const d = t.definition
        return d.file ? this.task(d, t.scope === undefined ? vscode.TaskScope.Workspace : t.scope, t.name || "build " + path.basename(d.file)) : undefined
    },
    task(d, scope, name) {
        const args = [d.file, "--sld"]
        if (d.target) args.push("--target", String(d.target))
        const t = new vscode.Task(d, scope, name, "bright", new vscode.ProcessExecution(compilerPath(), args.concat(d.args || [])), "$bright")
        t.group = vscode.TaskGroup.Build
        t.presentationOptions = { reveal: vscode.TaskRevealKind.Silent, clear: true }
        return t
    },
}

function activate(context) {
    const navigation = navigate.register(context, path.join(packed ? here : root, "prelude.bri"))
    new Project(context, navigation, tasks)
    const panel = new Panel()
    context.subscriptions.push(
        panel.view,
        vscode.debug.registerDebugAdapterTrackerFactory("dezog", { createDebugAdapterTracker: s => tracker(s, panel) }),
        vscode.languages.registerInlineValuesProvider("bright", inlineValues),
        vscode.languages.registerEvaluatableExpressionProvider("bright", hoverNames),
        vscode.tasks.registerTaskProvider("bright", tasks)
    )
}

module.exports = { activate, deactivate() {} }
