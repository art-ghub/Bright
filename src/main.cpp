// The command line.
#include "compiler.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#elif defined(_WIN32)
// windows.h has names that are taken here
extern "C" __declspec(dllimport) unsigned long __stdcall GetModuleFileNameW(void*, wchar_t*, unsigned long);
extern "C" __declspec(dllimport) int __stdcall SetConsoleOutputCP(unsigned);
#endif
namespace fs = std::filesystem;

static const char* USAGE = R"(Bright compiler: .bri -> .asm, .map, .z80 and, for 48K, .tap

usage: bright game.bri [options]
    --target NAME      build for this machine: 48, 128, plus3, pentagon, scorpion, kay, profi, atm2,
                       evo, tsconf or next. The source must list it after "target".
    --ram SIZE         build for this much memory, in K. The source must list it after "ram".
    --target all       build for every machine and size the source lists
    --set NAME=VALUE   change a "const NAME" of the source; --set NAME is the same as NAME=1
    -o BASE            name of the output files, without the extension
    --small            save memory: functions share equal endings, which costs 12T each time
    --report           print the cost of every function and the memory map
    --sna              write a .sna snapshot too (48K and 128K): memory without packing, for tools
    --spg              write an .spg file too (tsconf): what the real machine loads
    --nex              write a .nex file too (next): what the real machine loads
    --sld              write .sld and .dbg files too: they let a debugger show this source, see LANGUAGE.md
    --asm-only         write only the .asm file
)";

static fs::path program_path(const char* name) {
    std::error_code e;
#ifdef __APPLE__
    char t[4096];
    uint32_t n = sizeof t;
    if (!_NSGetExecutablePath(t, &n)) return fs::canonical(t, e);
#elif defined(_WIN32)
    wchar_t t[4096];
    if (GetModuleFileNameW(nullptr, t, 4096)) return t;
#else
    fs::path p = fs::canonical("/proc/self/exe", e);
    if (!e) return p;
#endif
    return fs::absolute(name);
}

static string prelude;
string prelude_path() { return prelude; }
static void find_prelude(const char* name) {
    fs::path here = program_path(name).parent_path();
    for (fs::path p : {here / "prelude.bri", here / ".." / "prelude.bri", here / ".." / "share" / "bright" / "prelude.bri"}) {
        std::error_code e;
        if (fs::exists(p, e)) {
            prelude = p.lexically_normal().string();
            return;
        }
    }
}

struct Flags {
    int random = 0; // for tests
    bool report = false, asm_only = false, small = false, sna = false, spg = false, nex = false, sld = false;
    bool all = false; // this is one of many machines
};

/** Print errors or warnings with their source lines */
static void tell(const char* kind, const vector<Found>& found) {
    for (auto& f : found) {
        std::cerr << f.file->path << ":" << f.line << ": " << kind << ": " << f.msg << "\n";
        if (f.line > 0 && f.line <= int(f.file->lines.size())) std::cerr << "    " << strip(f.file->lines[f.line - 1]) << "\n";
    }
}

/** Compile for one machine and write the files. Returns the exit code. */
static int build(const string& path, string base, const string& target, int ram, const vector<std::pair<string, string>>& sets, const Flags& flags, vector<string>& targets) {
    std::ifstream in(path, std::ios::binary);
    if (!in || fs::is_directory(path)) {
        std::cerr << path << ": cannot open this file\n";
        return 1;
    }
    std::stringstream src;
    src << in.rdbuf();
    Options o;
    o.target = target;
    o.ram = ram;
    o.sets = sets;
    o.small = flags.small;
    o.debug = flags.sld;
    o.random = flags.random;
    Compiler c(path, o);
    vector<uint8_t> spg, nex;
    try {
        c.load(src.str());
        c.compile();
        bool tsconf = c.machine->whole && !c.machine->z80n;
        if (flags.spg && tsconf) spg = c.spg();
        if (flags.nex && c.machine->z80n) nex = c.nex();
    } catch (CompileError& e) {
        vector<Found> found = e.all;
        if (found.empty()) found.push_back({c.cur, e.line, e.msg});
        tell("error", found);
        if (found.size() > 1) std::cerr << found.size() << " errors\n";
        return 1;
    } catch (AsmError& e) {
        std::cerr << path << ": internal assembler error: " << e.msg << "\n";
        return 1;
    }
    tell("warning", c.warnings);
    if (flags.nex && !flags.all && nex.empty()) std::cerr << "there is no .nex for the " << c.machine->name << ", it is only for next\n";
    if (flags.spg && !flags.all && spg.empty()) std::cerr << "there is no .spg for the " << c.machine->name << ", it is only for tsconf\n";
    targets = c.targets;
    if (c.target != c.first) base += "-" + c.target; // the first machine gets the plain name
    string names;
    bool good = true;
    auto write = [&](const char* ext, const auto& data) {
        std::ofstream f(base + ext, std::ios::binary);
        f.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
        if (!f.good()) {
            std::cerr << base + ext << ": cannot write this file\n";
            good = false;
        }
        if (string(ext) != ".map") names += (names.empty() ? "" : ", ") + base + ext;
    };
    write(".asm", c.asm_text());
    if (!flags.asm_only) {
        write(".z80", c.z80());
        if (!spg.empty()) write(".spg", spg);
        if (!nex.empty()) write(".nex", nex);
        if (flags.sna && c.machine->banks() <= 8) write(".sna", c.sna());
        if (!c.paged) write(".tap", c.tap());
        if (flags.sld) write(".sld", c.sld()), write(".dbg", c.dbg());
        write(".map", c.map_text());
    }
    std::cout << names << "\n";
    if (flags.report) std::cout << c.report() << "\n";
    return good ? 0 : 1;
}

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(65001); // names of files are UTF-8 everywhere, see windows.manifest
#endif
    find_prelude(argv[0]);
    vector<string> files;
    string target, base;
    int ram = 0;
    vector<std::pair<string, string>> sets;
    Flags flags;
    for (int i = 1; i < argc; i++) {
        string a = argv[i];
        if (a == "-o" || a == "--target" || a == "--ram" || a == "--set" || a == "--random") {
            if (++i == argc) {
                std::cerr << a << " needs a value\n";
                return 2;
            }
            string v = argv[i];
            if (a == "-o") base = v;
            else if (a == "--target") target = v;
            else if (a == "--ram") {
                ram = atoi(v.c_str());
                if (ram <= 0) {
                    std::cerr << "--ram takes a size in K, like 512\n";
                    return 2;
                }
            } else if (a == "--random") flags.random = atoi(v.c_str());
            else {
                size_t e = v.find('=');
                string value = e == v.npos ? "" : v.substr(e + 1);
                sets.emplace_back(v.substr(0, e), value.empty() ? "1" : value);
            }
        } else if (a == "--report") flags.report = true;
        else if (a == "--asm-only") flags.asm_only = true;
        else if (a == "--small") flags.small = true;
        else if (a == "--sna") flags.sna = true;
        else if (a == "--spg") flags.spg = true;
        else if (a == "--nex") flags.nex = true;
        else if (a == "--sld") flags.sld = true;
        else if (a[0] == '-') {
            std::cerr << "unknown option " << a << "\n";
            return 2;
        } else files.push_back(a);
    }
    if (files.size() != 1) {
        std::cout << USAGE;
        return 2;
    }
    const string path = fs::path(files[0]).generic_string(); // with / on Windows too
    if (base.empty()) base = fs::path(path).replace_extension().string();
    vector<string> targets;
    flags.all = target == "all";
    if (!flags.all) return build(path, base, target, ram, sets, flags, targets);
    int code = build(path, base, "", ram, sets, flags, targets);
    for (size_t i = 1; i < targets.size() && !code; i++) {
        vector<string> same;
        code = build(path, base, targets[i], ram, sets, flags, same);
    }
    return code;
}
