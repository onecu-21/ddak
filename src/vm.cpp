// Bytecode interpreter plus the helper table shared with LLVM-generated code.
#include "port.h"
#include "runtime.h"
#include <cerrno>
#include <cstdlib>
#include <utility>
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <iostream>

Helper helperTable[OP_COUNT];

// ---------- output ----------
static std::string outBuf;
static bool outTty = isatty(1);
static void writeAll(int fd, const char* p, size_t n) {
    while (n) {
        ssize_t k = write(fd, p, n);
        if (k < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN) { pollfd f{}; f.fd = fd; f.events = POLLOUT; pollFds(&f, 1, -1); continue; }
            return;
        }
        p += k;
        n -= k;
    }
}
void rtFlush() { writeAll(1, outBuf.data(), outBuf.size()); outBuf.clear(); }
static void out(int64_t stream, const std::string& s) {
    if (stream == 2) { rtFlush(); writeAll(2, s.data(), s.size()); return; }
    outBuf += s;
    if (outBuf.size() > 1 << 16) rtFlush();
}

// ---------- input ----------
static char inBuf[1 << 16];
static size_t inPos = 0, inLen = 0;
static bool cinOk = true, cinEof = false;
static int inPeek() {
    if (inPos == inLen) {
        rtFlush();
#ifndef _WIN32  // only sockets can be waited for there, so reading stdin blocks every goroutine
        if (currentG()) waitFd(0, false);
#endif
        ssize_t k;
        while ((k = read(0, inBuf, sizeof inBuf)) < 0 && errno == EINTR) {}
        if (k <= 0) { cinEof = true; return -1; }
        inPos = 0;
        inLen = k;
    }
    return (unsigned char)inBuf[inPos];
}
static bool readToken(std::string& s) {
    int c;
    while ((c = inPeek()) >= 0 && isspace(c)) inPos++;
    while ((c = inPeek()) >= 0 && !isspace(c)) { s += (char)c; inPos++; }
    return !s.empty();
}
// Consume only the characters that belong to a number, like C++ streams do.
static bool readNumber(std::string& s, bool fp) {
    int c;
    while ((c = inPeek()) >= 0 && isspace(c)) inPos++;
    bool digits = false, dot = false, ex = false;
    while ((c = inPeek()) >= 0) {
        bool take = false;
        if (isdigit(c)) take = digits = true;
        else if ((c == '-' || c == '+') && (s.empty() || (ex && (s.back() == 'e' || s.back() == 'E')))) take = true;
        else if (fp && c == '.' && !dot && !ex) take = dot = true;
        else if (fp && (c == 'e' || c == 'E') && digits && !ex) take = ex = true;
        if (!take) break;
        s += (char)c;
        inPos++;
    }
    return digits;
}
bool stdinLine(std::string& s) {
    s.clear();
    int c = inPeek();
    if (c < 0) return false;
    while ((c = inPeek()) >= 0) { inPos++; if (c == '\n') break; s += (char)c; }
    if (!s.empty() && s.back() == '\r') s.pop_back();
    return true;
}
static bool readValue(Type* t, Slot* dst) {
    std::string s;
    switch (t->k) {
        case K::Int: case K::ULong: {
            if (!readNumber(s, false)) { if (!s.empty() || inPeek() >= 0) dst->i = 0; return false; }  // C++ stores 0 on bad input
            errno = 0;
            if (t->k == K::ULong) { dst->i = (int64_t)strtoull(s.c_str(), nullptr, 10); return errno != ERANGE; }
            int64_t v = strtoll(s.c_str(), nullptr, 10);
            if (t->bits == 64) { dst->i = v; return errno != ERANGE; }
            int64_t hi = t->uns ? (1LL << t->bits) - 1 : (1LL << (t->bits - 1)) - 1, lo = t->uns ? -hi : -hi - 1;
            if (v < lo || v > hi) { dst->i = t->uns || v > 0 ? hi : lo; return false; }  // C++ stores the nearest value
            dst->i = wrapInt(v, t->wrap());
            return true;
        }
        case K::BigInt: if (!readNumber(s, false)) { if (!s.empty() || inPeek() >= 0) dst->i = 0; return false; } return bigParse(s, dst);
        case K::Number: if (!readNumber(s, true)) { if (!s.empty() || inPeek() >= 0) dst->i = 0; return false; } return numParse(s, dst);
        case K::Double: if (!readNumber(s, true)) { if (!s.empty() || inPeek() >= 0) dst->d = 0; return false; } dst->d = strtod(s.c_str(), nullptr); if (t->bits == 32) dst->d = (float)dst->d; return true;
        case K::Bool: if (!readNumber(s, false)) return false; dst->i = strtoll(s.c_str(), nullptr, 10) != 0; return true;
        case K::Char: {
            int c;
            while ((c = inPeek()) >= 0 && isspace(c)) inPos++;
            if (c < 0) return false;
            inPos++;
            dst->i = (int8_t)c;
            return true;
        }
        case K::String: if (!readToken(s)) return false; dst->p = mkStr(s); return true;
        case K::Vector: {
            auto* v = (Vec*)dst->p;
            for (int64_t i = 0; i < v->len; i++) if (!readValue(t->elem, &v->data[i])) return false;
            return true;
        }
        default: return false;
    }
}
NATIVE("cin.fail") { a[0].i = !cinOk; }
NATIVE("cin.eof") { a[0].i = cinEof; }
NATIVE("cin.good") { a[0].i = cinOk && !cinEof; }
NATIVE("cin.clear") { cinOk = true; cinEof = false; }
NATIVE("cin.ignore") {
    if (!cinOk) return;
    int64_t n = a[0].i, d = a[1].i;
    for (int ch; n > 0 && (ch = inPeek()) >= 0; n--) { inPos++; if (ch == d) break; }
}
NATIVE("getline") {
    std::string s;
    bool ok = cinOk && stdinLine(s);
    if (ok) ((Slot*)a[0].p)->p = mkStr(s);
    else cinOk = false;
    a[0] = SI(ok);
}

// ---------- errors and time rewind ----------
struct Change { int64_t line, file; std::string func, name, value; };
static std::vector<Change> history;
static std::vector<std::string> split1(const std::string& s) {
    std::vector<std::string> v(1);
    for (char c : s) { if (c == '\n') v.emplace_back(); else v.back() += c; }
    return v;
}
static std::string srcLine(int64_t file, int64_t line) {
    if (file < 0 || file >= (int64_t)gProg->sources.size()) return "";
    auto ls = split1(gProg->sources[file]);
    return line >= 1 && line <= (int64_t)ls.size() ? ls[line - 1] : "";
}
static std::string fileName(int64_t f) { return f >= 0 && f < (int64_t)gProg->files.size() ? gProg->files[f] : "?"; }

static void rewindPrompt() {
    auto show = [](size_t i) {
        auto& h = history[i];
        std::string old;
        bool had = false;
        for (size_t j = i; j-- > 0;) if (history[j].name == h.name && history[j].func == h.func) { old = history[j].value; had = true; break; }
        std::cerr << "  " << fileName(h.file) << ":" << h.line << "  " << h.func << "::" << h.name << ": "
                  << (had ? old : "(새 변수)") << " -> " << h.value << "\n      " << srcLine(h.file, h.line) << "\n";
    };
    size_t at = history.size();
    std::cerr << "\n시간 되감기: 변경 " << history.size() << "개 기록됨.  back [n] | next [n] | why 변수 | vars | q\n";
    std::string line;
    while (std::cerr << "> " && stdinLine(line)) {
        size_t sp = line.find(' ');
        std::string cmd = line.substr(0, sp), arg = sp == std::string::npos ? "" : line.substr(sp + 1);
        if (cmd == "q" || cmd == "quit") break;
        if (cmd == "back" || cmd == "b" || cmd == "next" || cmd == "n") {
            int n = arg.empty() ? 1 : atoi(arg.c_str());
            bool back = cmd[0] == 'b';
            while (n-- > 0) {
                if (back) { if (at == 0) { std::cerr << "  처음입니다\n"; break; } show(--at); }
                else { if (at >= history.size()) { std::cerr << "  에러가 난 시점입니다\n"; break; } show(at++); }
            }
        } else if (cmd == "why") {
            bool found = false;
            for (size_t i = at; i-- > 0;) if (history[i].name == arg) { show(i); found = true; break; }
            if (!found) std::cerr << "  '" << arg << "'의 변경 기록이 없습니다\n";
        } else if (cmd == "vars") {
            std::map<std::string, std::string> v;
            for (size_t i = 0; i < at; i++) v[history[i].func + "::" + history[i].name] = history[i].value;
            for (auto& [k, x] : v) std::cerr << "  " << k << " = " << x << "\n";
        } else if (!cmd.empty()) std::cerr << "  back [n] | next [n] | why 변수 | vars | q\n";
    }
}

static void pythonAtExit() { if (currentG()) onMainStack([] { gPython.atExit(); }); else gPython.atExit(); }
void rtError(Ctx* c, const std::string& msg) {
    if (c->catching) throw DdakError{msg};
    rtFlush();
    std::cerr << fileName(c->file) << ":" << c->line << ": 실행 에러: " << msg << "\n";
    std::string l = srcLine(c->file, c->line);
    if (!l.empty()) std::cerr << "    " << l << "\n";
    if (gRewind) rewindPrompt();
    std::cerr.flush();
    pythonAtExit();
    _exit(1);
}

// ---------- calls ----------
struct MemoCache { std::unordered_map<std::string, Slot*> m; };

// Only the one thread that runs Ddak code writes heat; the JIT thread reads it.
static inline bool heatUp(Function* f, int by) {
    int h = f->heat.load(std::memory_order_relaxed) + by;
    f->heat.store(h, std::memory_order_relaxed);
    return h >= gJitHeat;
}
static void callBody(Ctx* c, Function* f, Slot* R) {
    if (Code n = f->native.load(std::memory_order_acquire)) return n(c, R);
    if (gJitHook && !f->queued && heatUp(f, 1) && f->again) {
        f->queued = true;
        gJitHook(f, -1);
        if (Code n = f->native.load(std::memory_order_acquire)) return n(c, R);
    }
    if (std::exchange(f->seen, true)) f->again = true;
    vmRun(c, f, R);
}

void ddakCall(Ctx* c, Function* f, Slot* R) {
    char marker;
    if (&marker < c->stackLimit) rtError(c, "재귀가 너무 깊습니다 (stack overflow): " + f->name);
    Slot* oldEnd = nullptr;
    Slot* orig = R;
    bool catching = std::exchange(c->catching, false);  // errors inside callbacks are not the native's own
    if (R + f->nregs + 80 > c->regsEnd) {
        int64_t size = std::max<int64_t>(1 << 13, f->nregs + 160);
        Slot* chunk = c->spare && c->spareSize >= size ? c->spare : (Slot*)GC_MALLOC(size * sizeof(Slot));
        if (chunk == c->spare) { size = c->spareSize; c->spare = nullptr; }
        for (int i = 0; i < f->nparams; i++) chunk[i] = R[i];
        R = chunk;
        oldEnd = c->regsEnd;
        c->regsEnd = chunk + size;
    }
    if (f->memo) {
        std::string key;
        for (int i = 0; i < f->nparams; i++) {
            if (f->paramKinds[i] == K::String) { auto* s = (Str*)R[i].p; key.append((char*)&s->len, 8); key.append(s->data, s->len); }
            else if (f->paramKinds[i] == K::Number) key += numKey(R[i]);
            else if (f->paramKinds[i] == K::BigInt) key += bigStr(R[i], 62) + ' ';
            else key.append((char*)&R[i], 8);
        }
        if (!f->cache) f->cache = new MemoCache;
        auto it = f->cache->m.find(key);
        Type* rt = c->prog->types[f->retType];
        if (it != f->cache->m.end()) R[0] = deepCopy(rt, *it->second);
        else {
            callBody(c, f, R);
            auto* s = (Slot*)GC_MALLOC_UNCOLLECTABLE(sizeof(Slot));
            *s = deepCopy(rt, R[0]);
            f->cache->m[key] = s;
        }
    } else callBody(c, f, R);
    if (oldEnd) {
        orig[0] = R[0];
        c->spare = R;
        c->spareSize = c->regsEnd - R;
        c->regsEnd = oldEnd;
    }
    c->catching = catching;
}

Slot callClosure(Ctx* c, Slot clo, const std::vector<Slot>& args) {
    auto* k = (Closure*)clo.p;
    if (!k) rtError(c, "빈 함수를 호출했습니다");
    int64_t n = (int64_t)args.size() + k->ncap;
    int64_t size = n + k->fn->nregs + 96;
    Slot* R = std::exchange(c->callbackRegs, nullptr);  // a callback inside the callback finds nothing here
    if (R && c->callbackSize >= size) size = c->callbackSize;
    else R = (Slot*)GC_MALLOC(size * sizeof(Slot));
    size_t i = 0;
    for (auto& a : args) R[i++] = a;
    for (int64_t j = 0; j < k->ncap; j++) R[i++] = k->caps[j];
    Slot* end = c->regsEnd;
    c->regsEnd = R + size;
    int64_t line = c->line, file = c->file;
    ddakCall(c, k->fn, R);
    c->line = line;
    c->file = file;
    c->regsEnd = end;
    c->callbackRegs = R;
    c->callbackSize = size;
    return R[0];
}

// ---------- helpers ----------
#define H(name) static void h_##name([[maybe_unused]] Ctx* C, [[maybe_unused]] Slot* R, [[maybe_unused]] int64_t a, \
    [[maybe_unused]] int64_t b, [[maybe_unused]] int64_t c, [[maybe_unused]] int64_t imm)
#define TY(i) (C->prog->types[i])

H(DIVI) {
    if (!R[c].i) rtError(C, "0으로 나눌 수 없습니다");
    R[a].i = R[c].i == -1 ? (int64_t)(0 - (uint64_t)R[b].i) : R[b].i / R[c].i;
}
H(MODI) {
    if (!R[c].i) rtError(C, "0으로 나눈 나머지를 구할 수 없습니다");
    R[a].i = R[c].i == -1 ? 0 : R[b].i % R[c].i;
}
H(DIVU) {
    if (!R[c].i) rtError(C, "0으로 나눌 수 없습니다");
    R[a].i = (int64_t)((uint64_t)R[b].i / (uint64_t)R[c].i);
}
H(MODU) {
    if (!R[c].i) rtError(C, "0으로 나눈 나머지를 구할 수 없습니다");
    R[a].i = (int64_t)((uint64_t)R[b].i % (uint64_t)R[c].i);
}
H(CONSTS) { R[a].p = mkStr(C->prog->strs[imm]); }
H(COPY) { R[a] = deepCopy(TY(imm), R[b]); }
H(DEFAULT) { R[a] = defaultVal(TY(imm)); }
H(EQ) { R[a].i = deepEq(TY(imm), R[b], R[c]); }
H(SLT) { static Type str{K::String}; R[a].i = slotLess(&str, R[b], R[c]); }
H(CONCAT) {
    auto *x = (Str*)R[b].p, *y = (Str*)R[c].p;
    auto* o = (Str*)GC_MALLOC(sizeof(Str));
    o->len = o->cap = x->len + y->len;
    o->data = (char*)GC_MALLOC_ATOMIC(o->len + 1);
    memcpy(o->data, x->data, x->len);
    memcpy(o->data + x->len, y->data, y->len);
    o->data[o->len] = 0;
    R[a].p = o;
}
H(APPEND) {
    if (imm) { char ch = (char)R[b].i; strAppend((Str*)R[a].p, &ch, 1); }
    else { auto* y = (Str*)R[b].p; strAppend((Str*)R[a].p, y->data, y->len); }
}
H(TOSTR) { R[a].p = mkStr(display(TY(imm), R[b])); }
H(GLOBAL) { R[a].p = &C->globals[imm]; }
H(NEWSTRUCT) {
    Type* t = TY(imm);
    StructObj* o;
    if (b >= 0 && t->rawFn >= 0) {  // b < 0 comes from rawFn itself
        o = (StructObj*)userCall(t->rawFn, {}).p;
        for (int64_t i = 0; i < c; i++) o->f[i] = R[b + i];
    } else {
        o = mkStruct(t);
        for (size_t i = 0; i < t->fields.size(); i++) o->f[i] = (int64_t)i < c ? R[b + i] : defaultVal(t->fields[i]);
    }
    R[a].p = o;
}
H(NULLCHK) { if (!R[a].p) rtError(C, "nullptr에 접근했습니다"); }
H(FIELD) {
    auto* o = (StructObj*)R[b].p;
    if (!o) rtError(C, "nullptr에 접근했습니다");
    R[a] = o->f[imm];
}
H(FIELDADDR) {
    auto* o = (StructObj*)R[b].p;
    if (!o) rtError(C, "nullptr에 접근했습니다");
    R[a].p = &o->f[imm];
}
H(NEWVEC) {
    Vec* v = mkVec(TY(imm), c);
    for (int64_t i = 0; i < c; i++) v->data[i] = R[b + i];
    R[a].p = v;
}
[[noreturn]] static void oob(Ctx* C, int64_t i, int64_t n) {
    rtError(C, "인덱스 " + std::to_string(i) + "가 범위를 벗어났습니다 (크기 " + std::to_string(n) + ")");
}
H(VECGET) {
    auto* v = (Vec*)R[b].p;
    int64_t i = R[c].i;
    if ((uint64_t)i >= (uint64_t)v->len) oob(C, i, v->len);
    R[a] = v->data[i];
}
H(VECADDR) {
    auto* v = (Vec*)R[b].p;
    int64_t i = R[c].i;
    if ((uint64_t)i >= (uint64_t)v->len) oob(C, i, v->len);
    R[a].p = &v->data[i];
}
H(SGETC) {
    auto* s = (Str*)R[b].p;
    int64_t i = R[c].i;
    if ((uint64_t)i >= (uint64_t)s->len) oob(C, i, s->len);
    R[a].i = (int8_t)s->data[i];
}
H(SSETC) {
    auto* s = (Str*)R[a].p;
    int64_t i = R[b].i;
    if ((uint64_t)i >= (uint64_t)s->len) oob(C, i, s->len);
    s->data[i] = (char)R[c].i;
}
H(MAPADDR) {
    Type* t = *(Type**)R[b].p;
    onMap(R[b].p, [&](auto& m) {
        auto it = m.find(R[c]);
        if (it == m.end()) it = m.emplace(deepCopy(t->key, R[c]), defaultVal(t->elem)).first;
        R[a].p = &it->second;
    });
}
H(CALLNAT) { C->prog->nativePtrs[imm](C, R + a); }
static __attribute__((noinline)) void tryNat(Ctx* C, Slot* R, int64_t a, int64_t c, int64_t imm) {
    C->catching = true;
    try {
        C->prog->nativePtrs[imm](C, R + a);
        R[c].p = nullptr;
    } catch (const DdakError& e) {
        R[a].p = nullptr;
        R[c].p = mkStr(e.msg);
    }
    C->catching = false;
}
// Compiled code calls this one. The unwinder looks one function past the one that catches, and the one of
// Windows on ARM prints a line for each function it does not know.
H(TRYNAT) {
    tryNat(C, R, a, c, imm);
    __asm__ volatile("");  // not a tail call
}
H(CALLV) {
    auto* k = (Closure*)R[b].p;
    if (!k) rtError(C, "빈 함수를 호출했습니다");
    for (int64_t i = 0; i < k->ncap; i++) R[a + c + i] = k->caps[i];
    ddakCall(C, k->fn, R + a);
}
H(CLOSURE) {
    auto* k = (Closure*)GC_MALLOC(sizeof(Closure) + c * sizeof(Slot));
    k->fn = C->prog->funcs[imm];
    k->ncap = c;
    for (int64_t i = 0; i < c; i++) k->caps[i] = R[b + i];
    R[a].p = k;
}
H(SPAWN) {
    Slot clo = b >= 0 ? R[b] : SP(nullptr);
    if (b >= 0 && !clo.p) rtError(C, "빈 함수를 호출했습니다");
    spawn(C, b >= 0 ? ((Closure*)clo.p)->fn : C->prog->funcs[imm], std::vector<Slot>(R + a, R + a + c), clo);
}
H(BOX) { auto* s = (Slot*)GC_MALLOC(sizeof(Slot)); *s = R[b]; R[a].p = s; }

static size_t dispWidth(const std::string& s) {  // Hangul and CJK take two columns
    size_t w = 0;
    for (size_t i = 0; i < s.size();) {
        unsigned char ch = s[i];
        w += ch >= 0xE1 && ch < 0xF8 ? 2 : 1;
        i += ch < 0x80 ? 1 : ch < 0xE0 ? 2 : ch < 0xF0 ? 3 : 4;
    }
    return w;
}
// cout << fixed << setprecision(2) << setw(8) ...; one state per stream
struct OutState { NumFmt num; int width = 0; char fill = ' '; bool left = false, boolalpha = false; int base = 10; };
static OutState outState[3];
enum Manip { MGeneral, MFixed, MSci, MPrec, MWidth, MFill, MLeft, MRight, MDec, MHex, MOct, MBoolAlpha, MNoBoolAlpha, MFlush };
NATIVE("ostream.manip") {  // (stream, which, value)
    auto& o = outState[a[0].i];
    int64_t v = a[2].i;
    switch ((Manip)a[1].i) {
        case MGeneral: o.num.conv = 'g'; break;
        case MFixed: o.num.conv = 'f'; break;
        case MSci: o.num.conv = 'e'; break;
        case MPrec: o.num.prec = (int)std::clamp<int64_t>(v, 0, 100); o.num.set = true; break;
        case MWidth: o.width = (int)std::clamp<int64_t>(v, 0, 1 << 20); break;
        case MFill: o.fill = (char)v; break;
        case MLeft: o.left = true; break;
        case MRight: o.left = false; break;
        case MDec: o.base = 10; break;
        case MHex: o.base = 16; break;
        case MOct: o.base = 8; break;
        case MBoolAlpha: o.boolalpha = true; break;
        case MNoBoolAlpha: o.boolalpha = false; break;
        case MFlush: if (a[0].i == 1) rtFlush(); break;
    }
}
static inline int64_t streamOf(Slot* R, int64_t b) { return b < 0 ? R[-b - 1].i : b; }
H(PRINT) {
    Type* t = TY(imm);
    b = streamOf(R, b);
    auto& o = outState[b];
    std::string s;
    if (c >= 0) {  // cout << x:8.2
        const std::string& f = C->prog->strs[c];
        size_t dot = f.find('.');
        std::string w = f.substr(0, dot);
        bool zero = w.size() > 1 && w[0] == '0';
        size_t width = w.empty() ? 0 : std::stoul(w);
        if (dot != std::string::npos && (t->k == K::Double || t->k == K::Number)) gNumFmt = {'f', std::min(60, atoi(f.c_str() + dot + 1))};
        s = display(t, R[a]);
        gNumFmt = {};
        size_t dw = dispWidth(s);
        if (dw < width) {
            bool neg = zero && !s.empty() && s[0] == '-';
            s = (neg ? "-" : "") + std::string(width - dw, zero ? '0' : ' ') + (neg ? s.substr(1) : s);
        }
    } else if (t->k == K::Bool && o.boolalpha) s = R[a].i ? "true" : "false";
    else if (t->k == K::BigInt && o.base != 10) s = bigStr(R[a], (int)o.base);
    else if ((t->k == K::Int || t->k == K::ULong) && o.base != 10) {
        char buf[32];
        uint64_t v = (uint64_t)R[a].i;
        if (t->bits && t->bits < 64) v &= (1ull << t->bits) - 1;
        snprintf(buf, sizeof buf, o.base == 16 ? "%llx" : "%llo", (unsigned long long)v);
        s = buf;
    } else {
        gNumFmt = o.num;
        s = display(t, R[a]);
        gNumFmt = {};
    }
    if (o.width) {
        size_t dw = dispWidth(s), w = std::exchange(o.width, 0);
        if (dw < w) s = o.left ? s + std::string(w - dw, o.fill) : std::string(w - dw, o.fill) + s;
    }
    out(b, s);
}
H(ENDL) { b = streamOf(R, b); out(b, "\n"); if (outTty) rtFlush(); }
H(READ) {
    if (cinOk && !readValue(TY(imm), (Slot*)R[a].p)) cinOk = false;
    if (b >= 0) R[b].i = cinOk;
}
H(EOFCHK) { R[a].i = cinOk; }
H(NEWCHAN) { if (R[b].i < 0) rtError(C, "channel 크기는 0 이상이어야 합니다"); R[a].p = mkChan(TY(imm), R[b].i); }
H(SEND) { chanSend(C, (Chan*)R[a].p, R[b]); }
H(RECV) { Slot v; bool ok = chanRecv(C, (Chan*)R[b].p, &v); R[a] = v; if (c >= 0) R[c].i = ok; }
H(SELECT) {
    Slot v{};
    int i = chanSelect(C, R + a, R + a + c, c, imm & ~(1LL << 62), imm >> 62 & 1, &v);
    R[a].i = i;
    R[a + 1] = v;
}
H(NEWWG) { R[a].p = mkWaitGroup(); }
H(NEWMUTEX) { R[a].p = mkMutex(); }
H(WATCH) {
    out(2, "[watch] " + fileName(C->file) + ":" + std::to_string(C->line) + "  " + C->prog->strs[imm] + " = " +
           display(TY(c), R[a], true) + "\n");
}
H(TRACE) {
    const std::string& n = C->prog->strs[imm];
    size_t sep = n.find('\n');
    std::string v = display(TY(c), R[a], true);
    if (v.size() > 200) v = v.substr(0, 200) + "...";
    if (history.size() >= 1000000) history.erase(history.begin(), history.begin() + 500000);
    history.push_back({C->line, C->file, n.substr(0, sep), n.substr(sep + 1), v});
}
H(EXAMPLE) {
    if (deepEq(TY(c), R[a], R[b])) return;
    rtError(C, "example 실패: " + C->prog->strs[imm] + "\n    기대: " + display(TY(c), R[b], true) + "\n    실제: " + display(TY(c), R[a], true));
}
H(ITERMAP) {
    Vec* v = mkVec(TY(imm), 0);
    onMap(R[b].p, [&](auto& m) { for (auto& kv : m) vecPush(v, kv.first); });
    R[a].p = v;
}
H(JSON2T) { R[a] = fromJson(C, TY(imm), (JsonVal*)R[b].p); }
H(T2JSON) { R[a].p = toJson(TY(imm), R[b]); }
H(NORETURN) { rtError(C, "값을 return하지 않고 함수가 끝났습니다: " + C->prog->strs[imm]); }

static struct InitTable {
    InitTable() {
#define X(n) helperTable[OP_##n] = h_##n;
        HELPER_OPS(X)
#undef X
    }
} initTable;

static inline int64_t f2i(double d) {
    if (d != d) return 0;
    if (d >= 9223372036854775807.0) return INT64_MAX;
    if (d <= -9223372036854775808.0) return INT64_MIN;
    return (int64_t)d;
}
static inline int64_t d2i(double d, int64_t mode) {  // 0: 64-bit, 1: int, 2: unsigned 64-bit
    if (mode == 1) return d != d ? 0 : d >= 2147483647.0 ? INT32_MAX : d <= -2147483648.0 ? INT32_MIN : (int64_t)d;
    if (mode == 2 && d >= 9223372036854775808.0) return d >= 18446744073709551616.0 ? -1 : (int64_t)(uint64_t)d;
    return f2i(d);
}

// A loop of this call went back to pc for the turns-th time. Compiled code for the rest of the call, if there is some.
static Code loopTurn(Function* f, int64_t pc, int64_t turns) {
    auto find = [&]() -> Code {
        for (auto* e = f->loops.load(std::memory_order_acquire); e; e = e->next) if (e->pc == pc) return e->code;
        return nullptr;
    };
    if (Code c = find()) return c;
    // Other calls of f may gain from it too, which costs less than taking over each of them
    if (turns < gJitHeat && heatUp(f, 1) && !f->queued && f->again) { f->queued = true; gJitHook(f, -1); }
    // Asked again after ever more turns: by then the program may be in another loop of f
    if (turns >= gJitHeat && turns % gJitHeat == 0 && __builtin_popcountll(turns / gJitHeat) == 1) { gJitHook(f, pc); return find(); }
    return nullptr;
}

void vmRun(Ctx* C, Function* f, Slot* R) {
    int64_t turns = 0;
#define JUMP { \
        const Instr* to = code + in->imm; \
        if (to <= in && gJitHook) if (Code n = loopTurn(f, in->imm, ++turns)) return n(C, R); \
        in = to; \
        continue; \
    }
    const Instr* code = f->code.data();
    const Instr* in = code;
#define U(x) ((uint64_t)R[in->x].i)
    while (true) {
        switch (in->op) {
            case OP_NOP: break;
            case OP_CONSTI: R[in->a].i = in->imm; break;
            case OP_MOV: R[in->a] = R[in->b]; break;
            case OP_ADDI: R[in->a].i = U(b) + U(c); break;
            case OP_SUBI: R[in->a].i = U(b) - U(c); break;
            case OP_MULI: R[in->a].i = U(b) * U(c); break;
            case OP_ADDF: R[in->a].d = R[in->b].d + R[in->c].d; break;
            case OP_SUBF: R[in->a].d = R[in->b].d - R[in->c].d; break;
            case OP_MULF: R[in->a].d = R[in->b].d * R[in->c].d; break;
            case OP_DIVF: R[in->a].d = R[in->b].d / R[in->c].d; break;
            case OP_EQI: R[in->a].i = R[in->b].i == R[in->c].i; break;
            case OP_NEI: R[in->a].i = R[in->b].i != R[in->c].i; break;
            case OP_LTI: R[in->a].i = R[in->b].i < R[in->c].i; break;
            case OP_LEI: R[in->a].i = R[in->b].i <= R[in->c].i; break;
            case OP_EQF: R[in->a].i = R[in->b].d == R[in->c].d; break;
            case OP_NEF: R[in->a].i = R[in->b].d != R[in->c].d; break;
            case OP_LTF: R[in->a].i = R[in->b].d < R[in->c].d; break;
            case OP_LEF: R[in->a].i = R[in->b].d <= R[in->c].d; break;
            case OP_NOT: R[in->a].i = !R[in->b].i; break;
            case OP_NEGI: R[in->a].i = 0 - U(b); break;
            case OP_NEGF: R[in->a].d = -R[in->b].d; break;
            case OP_ANDI: R[in->a].i = R[in->b].i & R[in->c].i; break;
            case OP_ORI: R[in->a].i = R[in->b].i | R[in->c].i; break;
            case OP_XORI: R[in->a].i = R[in->b].i ^ R[in->c].i; break;
            case OP_SHLI: R[in->a].i = U(b) << (U(c) & 63); break;
            case OP_SHRI: R[in->a].i = R[in->b].i >> (U(c) & 63); break;
            case OP_INVI: R[in->a].i = ~R[in->b].i; break;
            case OP_I2F: R[in->a].d = (double)R[in->b].i; break;
            case OP_F2I: R[in->a].i = d2i(R[in->b].d, in->imm); break;
            case OP_ADDW: R[in->a].i = (int32_t)(U(b) + U(c)); break;
            case OP_SUBW: R[in->a].i = (int32_t)(U(b) - U(c)); break;
            case OP_MULW: R[in->a].i = (int32_t)(U(b) * U(c)); break;
            case OP_INCW: R[in->a].i = (int32_t)(U(a) + (uint64_t)in->imm); break;
            case OP_WRAP: R[in->a].i = wrapInt(R[in->b].i, in->imm); break;
            case OP_LTU: R[in->a].i = U(b) < U(c); break;
            case OP_LEU: R[in->a].i = U(b) <= U(c); break;
            case OP_SHRU: R[in->a].i = (int64_t)(U(b) >> (U(c) & 63)); break;
            case OP_U2F: R[in->a].d = (double)U(b); break;
            case OP_F32: R[in->a].d = (float)R[in->b].d; break;
            case OP_JMP: JUMP
            case OP_JZ: if (!R[in->a].i) JUMP break;
            case OP_JNZ: if (R[in->a].i) JUMP break;
            case OP_LOAD: R[in->a] = *(Slot*)R[in->b].p; break;
            case OP_STORE: *(Slot*)R[in->a].p = R[in->b]; break;
            case OP_ADDR: R[in->a].p = &R[in->b]; break;
            case OP_INC: R[in->a].i = U(a) + (uint64_t)in->imm; break;
            case OP_LEN: R[in->a].i = *(int64_t*)((char*)R[in->b].p + in->imm); break;  // imm = offset of len
            case OP_CALL:
                C->line = in->line; C->file = in->file;
                ddakCall(C, C->prog->funcs[in->imm], R + in->a);
                break;
            case OP_RET: return;
            case OP_CALLV:
                if (auto* k = (Closure*)R[in->b].p) {
                    std::atomic_ref<int64_t> seen(const_cast<Instr*>(in)->imm);
                    int64_t s = seen.load(std::memory_order_relaxed);
                    if (s != k->fn->id + 1 && s != -1) seen.store(s ? -1 : k->fn->id + 1, std::memory_order_relaxed);
                }
                [[fallthrough]];
            default:
                C->line = in->line; C->file = in->file;
                helperTable[in->op](C, R, in->a, in->b, in->c, in->imm);
        }
        in++;
    }
}

// ---------- program start ----------
void initProgram(Program* p) {
    gProg = p;
    for (size_t i = 0; i < p->funcs.size(); i++) p->funcs[i]->id = (int)i;
    p->globals = (Slot*)GC_MALLOC_UNCOLLECTABLE(sizeof(Slot) * (p->nglobals + 1));
    for (auto& m : p->modules) loadPlugin(m);
    for (auto& n : p->natives) {
        Native f = findNative(n);
        if (!f) { fprintf(stderr, "내장 함수를 찾을 수 없습니다: %s\n", n.c_str()); exit(1); }
        p->nativePtrs.push_back(f);
    }
}
static bool withExamples;
static int exitCode = 0;
int runProgram(Program* p, bool runExamples) {
    withExamples = runExamples;
    schedRunMain([](Ctx* c) {
        Slot* R = c->regsEnd - (1 << 16);
        for (int i : c->prog->initFuncs) ddakCall(c, c->prog->funcs[i], R);
        if (withExamples) for (int i : c->prog->examples) ddakCall(c, c->prog->funcs[i], R);
        if (c->prog->mainFunc >= 0) {
            Function* m = c->prog->funcs[c->prog->mainFunc];
            ddakCall(c, m, R);
            if (m->retType >= 0 && c->prog->types[m->retType]->k == K::Int) exitCode = (int)R[0].i;
        }
    });
    rtFlush();
    gPython.atExit();
    return exitCode;
}
void endProgram(int code) {
    rtFlush();
    pythonAtExit();
    fflush(nullptr);
    _exit(code);
}
NATIVE("exit") { endProgram((int)a[0].i); }
