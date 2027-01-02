// The buttons and commands: build, run, debug, clean, choose a machine, and a new project
"use strict"
const fs = require("fs")
const path = require("path")
const vscode = require("vscode")

// As in the compiler: the sizes of each, in K, and the name
const PLATFORMS = {
    48: [[48], "Spectrum 48K"], 128: [[128], "Spectrum 128K"], plus3: [[128], "Spectrum +3"],
    pentagon: [[128, 512, 1024, 2048, 4096], "Pentagon"], scorpion: [[256, 1024, 2048], "Scorpion"], kay: [[256, 1024, 2048, 4096], "KAY"],
    profi: [[1024], "Profi 1024K"], atm2: [[128], "ATM Turbo 2"], evo: [[1024], "ZX Evolution"], tsconf: [[4096], "ZX Evolution TS"],
    next: [[1024, 2048], "ZX Spectrum Next"],
}
const machine = (t, size) => {
    const [sizes, name] = PLATFORMS[t]
    return sizes.length > 1 ? { key: t + size, name: `${name} ${size}K`, platform: t, size, first: size === sizes[0] } : { key: t, name, platform: t, size, first: true }
}
const ALL = Object.keys(PLATFORMS).flatMap(t => PLATFORMS[t][0].map(size => machine(t, size)))
const LOADS = ["48", "128"] // what DeZog can load; for others the emulator opens the file
const OUTPUT = [".asm", ".z80", ".spg", ".nex", ".tap", ".sna", ".sld", ".dbg", ".map"]
const DEZOG = "maziac.dezog"

const settings = file => vscode.workspace.getConfiguration("bright", file ? vscode.Uri.file(file) : undefined)

/** What a source is built for: [{ target, name }]. The first is the default. The compiler works it out the same way. */
function builds(text) {
    const list = w => {
        const m = RegExp(`^[ \\t]*${w}[ \\t]+(\\w+(?:[ \\t]*,[ \\t]*\\w+)*)`, "m").exec(text)
        return m && m[1].split(",").map(x => x.trim())
    }
    const sizes = (list("ram") || []).map(Number), found = new Map()
    for (const t of list("target") || ["48"]) {
        let here
        if (PLATFORMS[t]) {
            const all = PLATFORMS[t][0]
            const fit = sizes.length ? sizes.map(n => all.find(x => x >= n)).filter(x => x) : [all[0]]
            here = [...new Set(fit)].map(n => machine(t, n))
            here = here.map(m => ({ key: m.key, name: m.name, target: here.length > 1 ? m.key : t }))
        } else {
            const m = ALL.find(x => x.platform + x.size === t)
            here = [{ key: m ? m.key : t, name: m ? m.name : t, target: t }]
        }
        for (const { key, name, target } of here) if (!found.has(key)) found.set(key, { target, name })
    }
    return [...found.values()]
}

/** Where the output goes, without the extension: the first machine gets the plain name */
const base = (main, target, all) => main.replace(/\.[^.\\/]*$/, "") + (target === all[0] ? "" : "-" + target)

/** The file for an emulator: what the options --spg and --nex ask for comes first */
const image = b => b.base + (b.target === "tsconf" && b.args.includes("--spg") ? ".spg" : /^next/.test(b.target) && b.args.includes("--nex") ? ".nex" : ".z80")

/** All files the compiler may have made from this one that are there now */
function made(main) {
    const names = ["", ...new Set([...ALL.map(m => m.key), ...ALL.map(m => m.platform), ...ALL.map(m => m.platform + m.size)])].map(t => t && "-" + t).flatMap(t => OUTPUT.map(x => main.replace(/\.[^.\\/]*$/, "") + t + x))
    return names.filter(x => fs.existsSync(x))
}

/** What DeZog is told. A program for a big machine has to be open in the emulator already. */
function launch(name, target, all, port) {
    const b = path.basename(base(name, target, all))
    const c = {
        type: "dezog", request: "launch", name: `Debug ${b}`,
        remoteType: "cspect", cspect: { port }, // the name that every version of DeZog knows
        rootFolder: undefined, sjasmplus: [{ path: b + ".sld" }],
    }
    if (LOADS.includes(target)) c.load = b + ".z80"
    else c.execAddress = "start"
    return Object.assign(c, { startAutomatically: true }) // up to the first breakpoint
}

class Project {
    constructor(context, navigation, tasks) {
        Object.assign(this, { state: context.workspaceState, shared: context.globalState, navigation, tasks })
        this.status = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Left, 10)
        this.status.command = "bright.machine"
        const command = (name, f) => vscode.commands.registerCommand(name, (...a) => f.apply(this, a).catch(e => vscode.window.showErrorMessage("Bright: " + e.message)))
        const again = () => this.show()
        context.subscriptions.push(
            this.status,
            command("bright.build", async () => { await this.build() }),
            command("bright.run", this.run),
            command("bright.debug", this.debug),
            command("bright.clean", this.clean),
            command("bright.machine", this.machine),
            command("bright.newProject", this.create),
            vscode.window.onDidChangeActiveTextEditor(again),
            vscode.workspace.onDidSaveTextDocument(again),
            vscode.workspace.onDidChangeConfiguration(again),
            vscode.extensions.onDidChange(() => this.dezog())
        )
        this.dezog()
        this.show()
        navigation.all.then(again, () => {})
        const fresh = this.shared.get("created") // a project that was made in the window before this one
        if (fresh && (vscode.workspace.workspaceFolders || []).some(f => f.uri.fsPath === path.dirname(fresh))) {
            this.shared.update("created", undefined)
            vscode.window.showTextDocument(vscode.Uri.file(fresh))
        }
    }

    dezog() {
        const there = !!vscode.extensions.getExtension(DEZOG)
        vscode.commands.executeCommand("setContext", "bright.dezog", there)
        return there
    }

    /** The main files that the file in front can belong to; without one, all of them */
    mains() {
        const { index, open } = this.navigation
        const e = vscode.window.activeTextEditor
        const here = e && e.document.languageId === "bright" && e.document.uri.scheme === "file" ? e.document : undefined
        if (here) open(here)
        const found = index.mains(here && here.fileName)
        const folders = here ? [vscode.workspace.getWorkspaceFolder(here.uri)].filter(Boolean) : vscode.workspace.workspaceFolders || []
        const named = folders.map(f => [f.uri.fsPath, vscode.workspace.getConfiguration("bright", f.uri).get("main")]).filter(x => x[1]).map(x => path.resolve(...x))
        const set = named.filter(m => !here || index.closure(m).has(here.fileName))
        return set.length ? set : found
    }

    async main() {
        await this.navigation.all
        const all = this.mains()
        if (all.length < 2) {
            if (all.length) return all[0]
            throw Error("no program found. Open a .bri file that has fn main(), or one that such a file imports.")
        }
        const pick = await vscode.window.showQuickPick(all.map(f => ({ label: path.basename(f), description: vscode.workspace.asRelativePath(path.dirname(f)), f })), { placeHolder: "Which program?" })
        return pick && pick.f
    }

    /** The machines of a program, and the one that is chosen */
    machines(main) {
        const list = builds(this.navigation.index.file(main).source), all = list.map(x => x.target)
        const chosen = this.state.get("machine " + main)
        const target = all.includes(chosen) ? chosen : all[0]
        return { list, all, target, name: (list.find(x => x.target === target) || {}).name || "" }
    }

    show() {
        const e = vscode.window.activeTextEditor
        const all = e && e.document.languageId === "bright" ? this.mains() : []
        if (all.length !== 1) return this.status.hide()
        const m = this.machines(all[0])
        this.status.text = "$(chip) " + m.name
        this.status.tooltip = `Bright: the machine ${path.basename(all[0])} is built for`
        this.status.show()
    }

    async machine() {
        const main = await this.main()
        if (!main) return
        const { list, target } = this.machines(main)
        const items = list.map(x => ({ label: x.name, description: x.target === target ? "current" : "", t: x.target }))
        const pick = await vscode.window.showQuickPick(items, { placeHolder: `Machine for ${path.basename(main)}. The lines "target" and "ram" in it have the list.` })
        if (pick) await this.state.update("machine " + main, pick.t)
        this.show()
    }

    /** Saves and builds. Gives what was built, or undefined after an error. */
    async build() {
        const main = await this.main()
        if (!main) return undefined
        if (!(await vscode.workspace.saveAll(false))) return undefined
        this.navigation.refresh()
        const { all, target, name } = this.machines(main)
        const d = { type: "bright", file: main, args: settings(main).get("args") || [] }
        if (target !== all[0]) d.target = target
        const folder = vscode.workspace.getWorkspaceFolder(vscode.Uri.file(main))
        const code = await this.finished(this.tasks.task(d, folder || vscode.TaskScope.Workspace, "build " + path.basename(main)))
        if (code === 0) {
            vscode.window.setStatusBarMessage(`$(check) ${path.basename(main)} is built`, 3000)
            return { main, all, target, name, args: d.args, base: base(main, target, all) }
        }
        vscode.commands.executeCommand("workbench.actions.view.problems")
        return undefined
    }

    /** Runs a task to its end. Gives its exit code. */
    finished(task) {
        return new Promise((resolve, reject) => {
            const ours = e => e.execution.task.name === task.name && e.execution.task.source === task.source
            const done = code => {
                a.dispose()
                b.dispose()
                resolve(code)
            }
            const a = vscode.tasks.onDidEndTaskProcess(e => ours(e) && done(e.exitCode))
            const b = vscode.tasks.onDidEndTask(e => ours(e) && setTimeout(done, 300)) // it could not start
            vscode.tasks.executeTask(task).then(undefined, reject)
        })
    }

    open(file) {
        const app = settings(file).get("emulator")
        if (!app) return vscode.env.openExternal(vscode.Uri.file(file))
        const [program, args] = process.platform === "darwin" && (/\.app\/?$/.test(app) || !app.includes("/")) ? ["open", ["-a", app, file]] : [app, [file]]
        return new Promise((resolve, reject) => {
            const p = require("child_process").spawn(program, args, { detached: true, stdio: "ignore" })
            p.on("error", e => reject(Error(`cannot start ${app}: ${e.message}`)))
            p.on("spawn", resolve)
            p.unref()
        })
    }

    async run() {
        const b = await this.build()
        if (b) await this.open(image(b))
    }

    async debug() {
        if (!this.dezog()) {
            if ((await vscode.window.showInformationMessage("Debugging needs the DeZog extension.", "Show DeZog")) === "Show DeZog") await vscode.commands.executeCommand("workbench.extensions.search", DEZOG)
            return
        }
        const b = await this.build()
        if (!b) return
        if (!LOADS.includes(b.target)) {
            const text = `DeZog cannot load a program for the ${b.name}. Open ${path.basename(image(b))} in the emulator, then connect.`
            let answer = await vscode.window.showInformationMessage(text, "Open", "Connect")
            if (answer === "Open") {
                await this.open(image(b))
                answer = await vscode.window.showInformationMessage("Connect once the program runs in the emulator.", "Connect")
            }
            if (answer !== "Connect") return
        }
        const c = launch(b.main, b.target, b.all, settings(b.main).get("port"))
        c.rootFolder = path.dirname(b.main)
        await vscode.debug.startDebugging(vscode.workspace.getWorkspaceFolder(vscode.Uri.file(b.main)), c)
    }

    async clean() {
        const main = await this.main()
        if (!main) return
        const files = made(main)
        for (const f of files) await fs.promises.unlink(f)
        vscode.window.setStatusBarMessage(files.length ? `$(trash) ${files.length} files of ${path.basename(main)} removed` : `Nothing to clean for ${path.basename(main)}`, 3000)
    }

    async create() {
        const machine = await vscode.window.showQuickPick(ALL.map(m => ({ label: m.name, m })), { title: "New Bright project (1/3)", placeHolder: "Machine" })
        if (!machine) return
        const name = await vscode.window.showInputBox({
            title: "New Bright project (2/3)", prompt: "Name of the project", value: "game",
            validateInput: x => (/^\w[\w -]*$/.test(x) && !/ $/.test(x) ? undefined : "Letters, digits, spaces, - and _"),
        })
        if (!name) return
        const parent = await vscode.window.showOpenDialog({ title: "New Bright project (3/3): where to put its folder", openLabel: "Create Here", canSelectFiles: false, canSelectFolders: true })
        if (!parent) return
        const root = path.join(parent[0].fsPath, name)
        if (fs.existsSync(root) && fs.readdirSync(root).length) throw Error(`${root} exists and is not empty`)
        for (const [file, text] of Object.entries(template(name, machine.m))) {
            fs.mkdirSync(path.dirname(path.join(root, file)), { recursive: true })
            fs.writeFileSync(path.join(root, file), text)
        }
        await this.shared.update("created", path.join(root, name + ".bri"))
        await vscode.commands.executeCommand("vscode.openFolder", vscode.Uri.file(root), { forceNewWindow: !!(vscode.workspace.workspaceFolders || []).length })
    }
}

/** The files of a new project */
function template(name, machine) {
    const target = machine.platform
    const main = name + ".bri"
    const json = x => JSON.stringify(x, null, 4) + "\n"
    return {
        [main]: `// ${name}. Q, A, O and P move the ball.
target ${target}${machine.first ? "" : "\nram " + machine.size}

const STEP = 2

var x: u8 = 124
var y: u8 = 92

sprite ball 8 by 8 masked shifts 4 {
    "..oooo.."
    ".o####o."
    "o##..##o"
    "o#.####o"
    "o######o"
    "o######o"
    ".o####o."
    "..oooo.."
}

fn steer() {
    if key(Q) && y >= 16 + STEP { y -= STEP }
    if key(A) && y <= 184 - STEP { y += STEP }
    if key(O) && x >= STEP { x -= STEP }
    if key(P) && x <= 240 - STEP { x += STEP }
}

fn main() {
    cls(ink(WHITE) | paper(BLACK) | BRIGHT)
    border BLUE
    print "${name.toUpperCase().slice(0, 30)}" at 1, 0 colour YELLOW | BRIGHT
    draw ball at x, y mask
    loop {
        wait frame
        draw ball at x, y erase
        steer()
        draw ball at x, y mask
    }
}
`,
        ".gitignore": OUTPUT.map(x => "*" + x).join("\n") + "\n.tmp/\n.DS_Store\n",
        ".vscode/settings.json": json({ "bright.main": main }),
        ".vscode/tasks.json": json({ version: "2.0.0", tasks: [{ type: "bright", label: "build", file: main, group: { kind: "build", isDefault: true } }] }),
        ".vscode/launch.json": json({ version: "0.2.0", configurations: [{ ...launch(main, target, [target], 14000), rootFolder: "${workspaceFolder}", preLaunchTask: "build" }] }),
        ".vscode/extensions.json": json({ recommendations: ["bazarkin.bright", DEZOG] }),
    }
}

module.exports = { Project, builds, base, made, launch, template, ALL }
