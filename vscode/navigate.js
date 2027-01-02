// Go to definition, references, outline, search for names, completion and hints, on top of index.js
"use strict"
const fs = require("fs")
const path = require("path")
const vscode = require("vscode")
const { Index, ABOUT, BUILTIN, BASIC, CONTROL, DECLARE } = require("./index")

const ICON = {
    fn: "Function", var: "Variable", table: "Array", const: "Constant", struct: "Struct", enum: "Enum", bits: "Enum", "enum name": "EnumMember",
    bit: "EnumMember", field: "Field", sprite: "Object", font: "Object", region: "Namespace",
}
const COMPLETE = { ...ICON, table: "Variable", sprite: "Value", font: "Value", region: "Module", local: "Variable", parameter: "Variable", label: "Reference" }
const CONSTANTS = "BLACK BLUE RED MAGENTA GREEN CYAN YELLOW WHITE BRIGHT FLASH true false MIRROR UPSIDE BANKS MACHINE SPECTRUM48 SPECTRUM128 PLUS3 PENTAGON SCORPION KAY PROFI ATM2 EVO TSCONF NEXT FRAME_T LINE_T SCREEN_T".split(" ")

function register(context, prelude) {
    const index = new Index(name => {
        try {
            return fs.readFileSync(name, "utf8")
        } catch (e) {
            return undefined
        }
    }, prelude)

    /** The indexed file of an open document, with changes that are not saved yet */
    const open = document => {
        for (const d of vscode.workspace.textDocuments) if (d.languageId === "bright" && d.uri.scheme === "file") index.update(d.fileName, d.getText())
        return index.update(document.fileName, document.getText())
    }
    const refresh = () => {
        for (const d of vscode.workspace.textDocuments) if (d.languageId === "bright" && d.uri.scheme === "file") open(d)
    }
    const token = (document, at) => {
        const f = open(document)
        const i = f.tokenAt(at.line, at.character)
        return i === undefined || f.tokens[i].k === "num" ? undefined : [f, i]
    }
    const range = d => new vscode.Range(d.line, d.col, d.line, d.col + d.name.length)
    const whole = d => new vscode.Range(d.line, 0, d.end, d.file.lines[d.end].length)
    const place = d => new vscode.Location(vscode.Uri.file(d.file.name), range(d))
    const used = ([f, i]) => {
        const t = f.tokens[i]
        return new vscode.Location(vscode.Uri.file(f.name), new vscode.Range(t.line, t.col, t.line, t.col + t.t.length))
    }

    // every .bri file of the workspace
    const again = uri => {
        if (vscode.workspace.textDocuments.some(d => d.fileName === uri.fsPath)) return
        try {
            index.update(uri.fsPath, fs.readFileSync(uri.fsPath, "utf8"))
        } catch (e) {
            index.remove(uri.fsPath)
        }
    }
    const all = vscode.workspace.findFiles("**/*.bri", "**/node_modules/**").then(uris => uris.forEach(again))
    const watch = vscode.workspace.createFileSystemWatcher("**/*.bri")
    watch.onDidChange(again)
    watch.onDidCreate(again)
    watch.onDidDelete(uri => index.remove(uri.fsPath))

    const definition = {
        async provideDefinition(document, at) {
            await all
            const x = token(document, at)
            if (!x) return undefined
            const [f, i] = x
            const file = f.imports.find(m => m.token === i)
            if (file) return new vscode.Location(vscode.Uri.file(index.imported(f, file)), new vscode.Position(0, 0))
            return index.resolve(f, i).map(place)
        },
        /** From a variable to the struct, enum or bits it is made of */
        async provideTypeDefinition(document, at) {
            await all
            const x = token(document, at)
            return x && index.owners(...x).map(place)
        },
        async provideReferences(document, at, { includeDeclaration }) {
            await all
            const x = token(document, at)
            if (!x) return []
            const defs = index.resolve(...x)
            return index.references(...x).filter(([f, i]) => includeDeclaration || !defs.some(d => d.file === f && d.token === i)).map(used)
        },
        async provideDocumentHighlights(document, at) {
            const x = token(document, at)
            return x && index.references(...x).filter(([f]) => f === x[0]).map(u => new vscode.DocumentHighlight(used(u).range))
        },
    }

    const rename = {
        async prepareRename(document, at) {
            await all
            const x = token(document, at)
            const defs = x ? index.resolve(...x) : []
            if (!defs.length) throw Error("There is no name to change here.")
            if (defs.some(d => d.file.name === index.prelude)) throw Error("This name belongs to the standard library.")
            if (defs.some(d => d.name === "main")) throw Error("A program begins with main.")
            return used(x).range
        },
        async provideRenameEdits(document, at, name) {
            await all
            const x = token(document, at)
            const edit = new vscode.WorkspaceEdit()
            if (x) for (const u of index.rename(...x, name).map(used)) edit.replace(u.uri, u.range, name)
            return edit
        },
    }

    const symbols = {
        provideDocumentSymbols(document) {
            const symbol = d => {
                const s = new vscode.DocumentSymbol(d.name, d.kind === "fn" ? d.params.map(p => p.name).join(", ") : d.kind === "field" ? d.base || "" : "", vscode.SymbolKind[ICON[d.kind]], whole(d), range(d))
                s.children = (d.members || []).map(symbol)
                return s
            }
            return open(document).globals.filter(d => d.kind !== "enum name").sort((a, b) => a.token - b.token).map(symbol)
        },
        async provideWorkspaceSymbols(query) {
            await all
            const letters = new RegExp([...query].map(c => c.replace(/\W/g, "\\$&")).join(".*"), "i")
            return [...index.files.values()].flatMap(f => f.globals).filter(d => letters.test(d.name))
                .map(d => new vscode.SymbolInformation(d.name, vscode.SymbolKind[ICON[d.kind]], d.owner ? d.owner.name : path.basename(d.file.name), place(d)))
        },
    }

    const about = d => {
        const text = new vscode.MarkdownString()
        text.appendCodeblock(d.detail, "bright")
        if (d.doc) text.appendText(d.doc)
        return text
    }

    const hover = {
        async provideHover(document, at) {
            const x = token(document, at)
            if (!x) return undefined
            const defs = index.resolve(...x)
            if (defs.length) return new vscode.Hover(defs.slice(0, 3).map(about))
            const name = x[0].tokens[x[1]].t
            const text = Object.hasOwn(BUILTIN, name) ? BUILTIN[name] : Object.hasOwn(ABOUT, name) ? ABOUT[name] : undefined
            return text && !x[0].at(".", x[1] - 1) ? new vscode.Hover(text) : undefined
        },
    }

    const item = (d, name = d.name) => {
        const c = new vscode.CompletionItem(name, vscode.CompletionItemKind[COMPLETE[d.kind]])
        c.detail = d.detail
        if (d.doc) c.documentation = d.doc
        return c
    }

    const completion = {
        async provideCompletionItems(document, at) {
            await all
            const before = document.lineAt(at.line).text.slice(0, at.character)
            if (/\/\//.test(before.replace(/"[^"]*"/g, "")) || (before.match(/"/g) || []).length % 2) return []
            const f = open(document)
            let i = f.tokens.findIndex(t => t.line > at.line || (t.line === at.line && t.col + t.t.length >= at.character))
            if (i < 0) i = f.tokens.length
            const point = /\.\s*\w*$/.exec(before)
            if (point && !/\.\.\s*\w*$/.test(before) && !/\d\.$/.test(before)) {
                let p = Math.min(i, f.tokens.length - 1)
                while (p >= 0 && !(f.at(".", p) && f.tokens[p].line === at.line && f.tokens[p].col === point.index)) p--
                const owners = p > 0 ? index.owners(f, p - 1) : []
                if (owners.length) return owners.flatMap(d => d.members.map(m => item(m)))
                return ["lo", "hi"].map(n => new vscode.CompletionItem(n, vscode.CompletionItemKind.Field))
            }
            const out = new Map()
            const words = (list, kind) => list.forEach(w => out.set(w, new vscode.CompletionItem(w, vscode.CompletionItemKind[kind])))
            words([...new Set([...CONTROL.split(" "), ...DECLARE])], "Keyword")
            words([...BASIC], "TypeParameter")
            words(CONSTANTS, "Constant")
            for (const [n, text] of Object.entries(BUILTIN)) {
                const c = new vscode.CompletionItem(n, vscode.CompletionItemKind.Function)
                c.detail = text
                out.set(n, c)
            }
            for (const [n, [d]] of index.program(f.name).names) out.set(n, item(d))
            for (const d of f.localsAt(i).sort((a, b) => a.token - b.token)) if (d.token !== i) out.set(d.name, item(d))
            return [...out.values()]
        },
    }

    const signature = {
        async provideSignatureHelp(document, at) {
            const c = index.call(open(document), at.line, at.character)
            if (!c) return undefined
            const s = new vscode.SignatureInformation(`${c.fn.name}(${c.fn.params.map(p => p.detail).join(", ")})${c.fn.returns ? " -> " + c.fn.returns : ""}`, c.fn.doc)
            s.parameters = c.fn.params.map(p => new vscode.ParameterInformation(p.detail))
            const h = new vscode.SignatureHelp()
            Object.assign(h, { signatures: [s], activeSignature: 0, activeParameter: c.argument })
            return h
        },
    }

    const L = vscode.languages
    context.subscriptions.push(
        watch,
        L.registerDefinitionProvider("bright", definition),
        L.registerTypeDefinitionProvider("bright", definition),
        L.registerReferenceProvider("bright", definition),
        L.registerRenameProvider("bright", rename),
        L.registerDocumentHighlightProvider("bright", definition),
        L.registerDocumentSymbolProvider("bright", symbols),
        L.registerWorkspaceSymbolProvider(symbols),
        L.registerHoverProvider("bright", hover),
        L.registerCompletionItemProvider("bright", completion, "."),
        L.registerSignatureHelpProvider("bright", signature, "(", ",")
    )
    return { index, all, open, refresh }
}

module.exports = { register }
