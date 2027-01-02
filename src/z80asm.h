// Small Z80 assembler: the single source of truth for encodings and T-states.
#pragma once
#include "base.h"

struct AsmError {
    string msg;
};
/** An operand that cannot be: not a condition, not a register */
struct OperandError {};

/** A byte, or an operand to be worked out: b(yte) w(ord) r(elative) d(isplacement), W: a word with its high byte first */
struct Code {
    char k = 0;
    uint8_t v = 0;
    string expr;
};

/** Everything there is to know about an instruction. Equal ones are the same object. */
struct Ins {
    string text;              // as given, where a quote marks a shadow register
    const Ins* plain;         // what is really executed, without the quotes
    enum { GOOD, BAD, NOT_AN_OPERAND } state = GOOD;
    string error;
    vector<Code> code;
    int t = 0, size = 0;      // T-states in the worst case, bytes
    Regs writes = 0;          // registers that it changes; flags are not tracked
    bool shadow = false;      // works on shadow registers
    bool mixed = false;       // and on main ones too, which is impossible
    bool neutral = false;     // works the same whichever register set is active; jumps are excluded
    bool call = false;
    bool next = false;        // only the ZX Spectrum Next has it
};
const Ins* ins(const string& text);
Regs writes(const string& text); // the main registers that an instruction changes, from its text
inline const Ins* const I_exx = ins("exx");

vector<string> split_ops(string_view s);
using Symbols = std::unordered_map<string, int64_t>;
int64_t evaluate(const string& expr, const Symbols& syms);

struct Src;

/** A line of the output: i(nstruction), l(abel), d(ata), c(omment), q: a name with a value */
struct Line {
    char k;
    Sym t = nullptr;
    const Ins* in = nullptr;
    const Src* src = nullptr; // for a comment that knows its source line
    const string& text() const { return in ? in->text : *t; }
};
inline Line I(const string& s) { return {'i', nullptr, ins(s)}; }
inline Line Lab(const string& s) { return {'l', sym(s)}; }
inline Line Data(const string& s) { return {'d', sym(s)}; }
inline Line Note(const string& s) { return {'c', sym(s)}; }
using Lines = vector<Line>;
constexpr char MARK = 1; // begins a comment that is a note for timing.cpp

constexpr int FIXED = -1; // the section that is always mapped
constexpr int NOBANK = -1, UNKNOWN = -2; // UNKNOWN: whatever was there before an interrupt
constexpr int VARIED = -3;               // the one whose number is in the variable bank_now

struct Section {
    int bank;
    int org;
    Lines lines;
};

struct Assembled {
    vector<std::pair<int, vector<uint8_t>>> bytes;
    vector<std::pair<string, int64_t>> order; // the symbols as they appear
    Symbols syms;
    vector<Section> final;
};
/** Turns jr into jp where the distance is too long */
Assembled assemble(const vector<Section>& sections);
