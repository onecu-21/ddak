#pragma once
#include <atomic>
#include <utility>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>
#define GC_THREADS
#define GC_NO_INLINE_STD_NEW  // on Windows gc_cpp.h would replace the global operator new
#include <gc/gc.h>
#include <gc/gc_allocator.h>
#include <gc/gc_cpp.h>

// ---------- types (shared by the compiler and the runtime) ----------
enum class K : uint8_t {
    Void, Bool, Char, Int, Double, String, Vector, Map, Struct, Pointer, Channel, Func,
    WaitGroup, Mutex, Json, Foreign, Native, Null,
    Error,   // nullptr or an immutable Str*
    ULong,   // unsigned 64-bit; every other integer type is Int with a width and keeps its value in the signed slot
    Set, Enum, Stream,
    BigInt,  // immutable, nullptr is 0; see bigint.cpp
    Number   // an integer or a double, 0 is 0; see number.cpp
};

struct Type {
    K k = K::Void;
    Type* elem = nullptr;               // Vector/Channel/Pointer/Map value/Func return
    Type* key = nullptr;                // Map key
    std::string name;                   // Struct/Foreign/Native
    std::vector<std::string> fieldNames;
    std::vector<Type*> fields;          // Struct fields / Func params
    int id = 0;
    int bits = 0;                       // Int: 16, 32, 64. Double: 32 for float
    bool uns = false;                   // Int, Char: unsigned. Enum: a plain enum, usable as a number
    bool hash = false;                  // unordered_map, unordered_set
    int order = 0;                      // sorted containers: 0 less, 1 greater, 2 cmpT()(a, b)
    Type* cmpT = nullptr;
    std::vector<int64_t> values;        // Enum, parallel to fieldNames
    // Struct: functions called by the runtime, or -1
    int lessFn = -1, eqFn = -1, callFn = -1;
    int rawFn = -1;                     // new object with the member initializers applied
    int newFn = -1;                     // the same plus the default constructor
    void* cmpObj = nullptr;             // runtime cache
    // Vector: name is "" or deque, stack, queue, priority_queue
    bool isObj() const { return k == K::String || k == K::Vector || k == K::Map || k == K::Struct || k == K::Set; }
    // How to cut a 64-bit result back to this type: negative means signed, 0 means nothing to do.
    int wrap() const {
        if (k == K::Char) return uns ? 8 : -8;
        if (k == K::Enum) return -32;
        return k != K::Int || bits == 64 ? 0 : uns ? bits : -bits;
    }
    std::string str() const;
};

union Slot {
    int64_t i;
    double d;
    void* p;
};

// ---------- heap objects ----------
struct Str { int64_t len, cap; char* data; };
struct Vec { Type* t; int64_t len, cap; Slot* data; int64_t front; };  // front: free slots before data (deque, queue)
struct StructObj { Type* t; Slot f[1]; };
struct Order {  // the ordering of a set, map or priority_queue
    Type* c;
    bool operator()(const Slot& a, const Slot& b) const;
};
struct SlotHash { Type* t; size_t operator()(const Slot& a) const; };
struct SlotEq { Type* t; bool operator()(const Slot& a, const Slot& b) const; };
using MapTree = std::map<Slot, Slot, Order, gc_allocator<std::pair<const Slot, Slot>>>;
using HashTab = std::unordered_map<Slot, Slot, SlotHash, SlotEq, gc_allocator<std::pair<const Slot, Slot>>>;
// map and set (a set has empty values); which one it is depends on t->hash
struct MapObj { Type* t; MapTree m; MapObj(Type* ty) : t(ty), m(Order{ty}) {} };
struct HashObj { Type* t; HashTab m; HashObj(Type* ty) : t(ty), m(0, SlotHash{ty->key}, SlotEq{ty->key}) {} };
template <class F> decltype(auto) onMap(void* p, F f) {
    if ((*(Type**)p)->hash) return f(((HashObj*)p)->m);
    return f(((MapObj*)p)->m);
}
template <class F> decltype(auto) onMaps(void* a, void* b, F f) {  // two of the same type
    if ((*(Type**)a)->hash) return f(((HashObj*)a)->m, ((HashObj*)b)->m);
    return f(((MapObj*)a)->m, ((MapObj*)b)->m);
}
struct Function;
struct Closure { Function* fn; int64_t ncap; Slot caps[1]; };
struct NativeObj { void* ptr; Type* t; void* extra; };

struct JsonVal {
    enum T : uint8_t { Null, Bool, Num, Str, Arr, Obj } t = Null;
    bool isInt = false;
    int64_t i = 0;
    double d = 0;
    ::Str* s = nullptr;                  // Str; Num: the digits of an integer that does not fit in i
    std::vector<JsonVal*, gc_allocator<JsonVal*>> arr;
    std::vector<std::pair<::Str*, JsonVal*>, gc_allocator<std::pair<::Str*, JsonVal*>>> obj;
};

// ---------- bytecode ----------
#define INLINE_OPS(X) \
    X(NOP) X(CONSTI) X(MOV) X(ADDI) X(SUBI) X(MULI) X(ADDF) X(SUBF) X(MULF) X(DIVF) \
    X(EQI) X(NEI) X(LTI) X(LEI) X(EQF) X(NEF) X(LTF) X(LEF) X(NOT) X(NEGI) X(NEGF) \
    X(ADDW) X(SUBW) X(MULW) X(INCW) /* 32-bit int */ X(WRAP) X(LTU) X(LEU) X(SHRU) X(U2F) X(F32) \
    X(ANDI) X(ORI) X(XORI) X(SHLI) X(SHRI) X(INVI) X(I2F) X(F2I) X(JMP) X(JZ) X(JNZ) \
    X(LOAD) X(STORE) X(ADDR) X(INC) X(LEN) X(CALL) X(RET)
#define HELPER_OPS(X) \
    X(DIVI) X(MODI) X(DIVU) X(MODU) X(CONSTS) X(COPY) X(DEFAULT) X(EQ) X(SLT) X(CONCAT) X(APPEND) X(TOSTR) \
    X(GLOBAL) X(NEWSTRUCT) X(FIELD) X(FIELDADDR) X(NEWVEC) X(VECGET) X(VECADDR) X(SGETC) X(SSETC) \
    X(MAPADDR) X(CALLNAT) X(CALLV) X(CLOSURE) X(SPAWN) X(BOX) X(PRINT) X(ENDL) X(READ) X(EOFCHK) \
    X(NEWCHAN) X(SEND) X(RECV) X(SELECT) X(NEWWG) X(NEWMUTEX) X(WATCH) X(TRACE) X(EXAMPLE) \
    X(NULLCHK) X(TRYNAT) X(ITERMAP) X(JSON2T) X(T2JSON) X(NORETURN)

enum Op : uint8_t {
#define X(n) OP_##n,
    INLINE_OPS(X) OP_FIRST_HELPER, OP_HELPER_BASE_ = OP_FIRST_HELPER - 1, HELPER_OPS(X)
#undef X
    OP_COUNT
};

struct Instr {
    Op op;
    int32_t a = 0, b = 0, c = 0;
    int64_t imm = 0;
    int32_t line = 0, file = 0;
    // CALLV while the VM runs: imm is 0, 1 + the index of the one function called here so far, or -1 for several
};

struct Ctx;
using Code = void (*)(Ctx*, Slot*);
using Helper = void (*)(Ctx*, Slot*, int64_t a, int64_t b, int64_t c, int64_t imm);
using Native = void (*)(Ctx*, Slot*);
extern Helper helperTable[OP_COUNT];

struct MemoCache;
struct LoopEntry { int64_t pc; Code code; LoopEntry* next; };  // from the jump target pc on, with the registers of the VM
struct Function {
    std::string name;
    int nparams = 0;
    int nregs = 0;
    bool memo = false;
    bool hasLoop = false;
    int retType = -1;
    std::vector<K> paramKinds;
    std::string refs;                    // per parameter: s this, & reference, c const reference, v value
    std::vector<Instr> code;
    // runtime
    std::atomic<Code> native{nullptr};
    std::atomic<LoopEntry*> loops{nullptr};  // compiled code that takes over in the middle of a call
    std::atomic<int> heat{0};                // calls, and the turns of its loops
    bool queued = false;                     // the JIT was asked for it
    bool seen = false;                       // called
    bool again = false;                      // called more than once
    MemoCache* cache = nullptr;
    int id = 0;                          // index in Program::funcs
};

struct Program {
    std::vector<Type*> types;
    std::vector<std::string> strs;
    std::vector<Function*> funcs;
    std::vector<std::string> natives;
    std::vector<std::string> modules;    // builtin modules used (qt, webview are plugins)
    std::vector<std::string> files, sources;
    std::vector<std::string> links;
    std::string ffiSource;               // generated C++ wrappers
    std::vector<int> initFuncs;
    int nglobals = 0;
    int mainFunc = -1;
    std::vector<int> examples;
    // runtime
    std::vector<Native> nativePtrs;
    Slot* globals = nullptr;
};

struct Ctx {
    Program* prog;
    Slot* globals;
    Slot* regsEnd;
    char* stackLimit;
    int64_t line = 0, file = 0;
    Slot* spare = nullptr;
    int64_t spareSize = 0;
    Slot* callbackRegs = nullptr;  // kept by callClosure for its next call
    int64_t callbackSize = 0;
    bool catching = false;  // inside a native called through `auto [v, err] = ...`
};
struct DdakError { std::string msg; };  // thrown by rtError while catching; never crosses Ddak frames

// ---------- runtime API ----------
extern Program* gProg;
extern bool gRewind;
// Asks the JIT for a function, or with pc >= 0 for the rest of a running call from there. The answer
// comes later, in Function::native or Function::loops.
extern void (*gJitHook)(Function*, int64_t pc);
extern int gJitHeat;
extern std::vector<std::string> gArgs;

[[noreturn]] void rtError(Ctx* c, const std::string& msg);
void ddakCall(Ctx* c, Function* f, Slot* args);
void vmRun(Ctx* c, Function* f, Slot* R);
Slot callClosure(Ctx* c, Slot clo, const std::vector<Slot>& args);  // from native code
void initGC();
void initProgram(Program* p);
int runProgram(Program* p, bool runExamples);

std::string serialize(const Program& p);
Program* deserialize(const std::string& blob);

Str* mkStr(const char* s, size_t n);
inline Str* mkStr(const std::string& s) { return mkStr(s.data(), s.size()); }
inline std::string toStd(Slot s) { auto* x = (Str*)s.p; return std::string(x->data, x->len); }
void strAppend(Str* s, const char* d, size_t n);
Vec* mkVec(Type* t, int64_t n);
void vecPush(Vec* v, Slot x);
Slot deepCopy(Type* t, Slot s);
Slot defaultVal(Type* t);
Slot userCall(int fn, std::initializer_list<Slot> args);  // a Ddak function, from native code on the current goroutine
bool slotLess(Type* t, Slot a, Slot b);
int slotCmp(Type* t, Slot a, Slot b);
inline int64_t wrapInt(int64_t v, int64_t code) {
    switch (code) {
        case -8: return (int8_t)v;
        case 8: return (uint8_t)v;
        case -16: return (int16_t)v;
        case 16: return (uint16_t)v;
        case -32: return (int32_t)v;
        case 32: return (uint32_t)v;
    }
    return v;
}
Slot bigFrom(int64_t v, bool uns);
bool bigParse(const std::string& s, Slot* out);
std::string bigStr(Slot s, int base = 10);
int bigCmp(Slot a, Slot b);
size_t bigHash(Slot s);
double bigToD(Slot s);
bool bigFromD(double d, Slot* out);                  // false for inf and nan
bool bigToI(Slot s, Type* t, int64_t* out);          // false when t cannot hold it
Slot bigAdd(Slot a, Slot b);
inline Slot numFix(int64_t v) { Slot s; s.i = v ? (int64_t)((uint64_t)v << 1 | 1) : 0; return s; }  // for |v| < 2^62
Slot numFromI(int64_t v, bool uns);
Slot numFromD(double d);
bool numConst(double d, Slot* out);                  // false when the value cannot be written into the bytecode
bool numParse(const std::string& s, Slot* out);
double numToD(Slot s);
bool numIsInt(Slot s, int64_t* out);
int numCmp(Slot a, Slot b);
bool numEq(Slot a, Slot b);
size_t numHash(Slot s);
std::string numKey(Slot s);                          // the same for equal numbers
Slot numAdd(Slot a, Slot b);
struct NumFmt { char conv = 'g'; int prec = 6; bool set = false; };  // set: setprecision was used
extern NumFmt gNumFmt;  // how display() writes doubles
bool deepEq(Type* t, Slot a, Slot b);
std::string display(Type* t, Slot s, bool nested = false);
StructObj* mkStruct(Type* t);
Type* findType(K k, const std::string& name);
Type* vecOf(K elem);
Type* vecOfInt(int bits, bool uns);
inline Slot SI(int64_t v) { Slot s; s.i = v; return s; }
inline Slot SD(double v) { Slot s; s.d = v; return s; }
inline Slot SP(void* v) { Slot s; s.p = v; return s; }

void regNative(const char* name, Native f);
Native findNative(const std::string& name);
struct NativeReg { NativeReg(const char* n, Native f) { regNative(n, f); } };
#define DDAK_CAT2(a, b) a##b
#define DDAK_CAT(a, b) DDAK_CAT2(a, b)
#define NATIVE_IMPL(name, fn) \
    static void fn(Ctx*, Slot*); \
    static NativeReg DDAK_CAT(reg_, fn)(name, fn); \
    static void fn([[maybe_unused]] Ctx* c, [[maybe_unused]] Slot* a)
#define NATIVE(name) NATIVE_IMPL(name, DDAK_CAT(nat_, __LINE__))

JsonVal* jsonParse(Ctx* c, const std::string& s);
std::string jsonDump(JsonVal* v, int indent, int depth = 0);
JsonVal* toJson(Type* t, Slot s);
Slot fromJson(Ctx* c, Type* t, JsonVal* v);

// Set by python.cpp: the text of a python.Value, comparing two of them, and what Python does when a program ends
struct PythonHooks { std::string (*text)(Slot, bool nested); bool (*equal)(Slot, Slot); void (*atExit)(); };
extern PythonHooks gPython;
inline bool isPython(const Type* t) { return t->k == K::Native && t->name == "python::Value"; }
void endProgram(int code);

const char* modulePrelude(const std::string& name);  // nullptr when unknown
void loadPlugin(const std::string& module);

// ---------- scheduler ----------
struct Chan;
struct Goroutine;
void schedRunMain(void (*f)(Ctx*));
void spawn(Ctx* c, Function* f, const std::vector<Slot>& args, Slot clo);
void spawnNative(void (*f)(Ctx*, void*), void* gcData);  // runs C++ code as a goroutine
Ctx* currentCtx();
void onMainStack(const std::function<void()>& f);  // for libraries that check the thread's stack bounds
void yieldNow();
void sleepMs(double ms);
void waitFd(int fd, bool write);          // park until ready
int64_t schedTurns();  // how often a goroutine got to run
Goroutine* currentG();
void park();                              // someone must call ready()
void ready(Goroutine* g);
void rtFlush();
struct pollfd;
extern int (*gCurlPoll)(pollfd* fds, int n, int timeoutMs);  // set while transfers are active
bool stdinLine(std::string& out);

Chan* mkChan(Type* t, int64_t cap);
void chanSend(Ctx* c, Chan* ch, Slot v);
bool chanRecv(Ctx* c, Chan* ch, Slot* out);
void chanClose(Ctx* c, Chan* ch);
int64_t chanLen(Chan* ch);
int chanSelect(Ctx* c, Slot* chans, Slot* vals, int64_t n, int64_t sendMask, bool hasDefault, Slot* out);
Type* chanType(Chan* ch);
void* mkWaitGroup();
void* mkMutex();
