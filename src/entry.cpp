// Entry points used by LLVM-generated code.
#include "port.h"
#include <cstdlib>
#include <cmath>
#include "runtime.h"

extern "C" void ddak_call_idx(Ctx* c, int64_t i, Slot* args) { ddakCall(c, c->prog->funcs[i], args); }
extern "C" [[noreturn]] void ddak_err(Ctx* c, int64_t kind, int64_t x, int64_t n) {
    switch (kind) {
        case 0: rtError(c, "0으로 나눌 수 없습니다");
        case 1: rtError(c, "0으로 나눈 나머지를 구할 수 없습니다");
        case 2: rtError(c, "nullptr에 접근했습니다");
        default: rtError(c, "인덱스 " + std::to_string(x) + "가 범위를 벗어났습니다 (크기 " + std::to_string(n) + ")");
    }
}
extern "C" void* ddak_new(int64_t type, int64_t) { return mkStruct(gProg->types[type]); }
extern "C" void ddak_reg_native(const char* n, void (*f)(void*, Slot*)) { regNative(n, (Native)f); }
extern "C" int ddak_aot_main(int argc, char** argv, const char* blob, int64_t size, Code* fns) {
    initGC();
    initConsole();
    for (int i = 0; i < argc; i++) gArgs.push_back(argv[i]);
    Program* p = deserialize(std::string(blob, size));
    for (size_t i = 0; i < p->funcs.size(); i++) p->funcs[i]->native = fns[i];
    initProgram(p);
    int rc = runProgram(p, false);
    fflush(nullptr);
    _exit(rc);
}
#ifdef _WIN32
// Called by functions with a large frame
#ifdef __aarch64__
#define DDAK_CHKSTK __chkstk
#else
#define DDAK_CHKSTK ___chkstk_ms
#endif
extern "C" void DDAK_CHKSTK();
#endif
void ddakJitSymbols(void (*def)(void*, const char*, void*), void* u) {
    def(u, "ddak_call_idx", (void*)ddak_call_idx);
    def(u, "ddak_new", (void*)ddak_new);
    def(u, "ddak_err", (void*)ddak_err);
    def(u, "helperTable", (void*)helperTable);
    // For CPUs without an instruction for them
    def(u, "floor", (void*)(double (*)(double))floor);
    def(u, "ceil", (void*)(double (*)(double))ceil);
#ifdef _WIN32
#ifdef __aarch64__
    def(u, "__chkstk", (void*)DDAK_CHKSTK);
#else
    def(u, "___chkstk_ms", (void*)DDAK_CHKSTK);
#endif
#endif
}

// ---------- used by generated C++ interop code ----------
extern "C" void* ddak_mkstr(const char* p, unsigned long n) { return mkStr(p, n); }
extern "C" const char* ddak_strdata(void* s, unsigned long* n) { *n = ((Str*)s)->len; return ((Str*)s)->data; }
extern "C" void* ddak_mkvec(int kind, unsigned long n, Slot** d) {
    // kinds from 100 up are integers: 100 + bits, 200 + bits when unsigned
    Vec* v = mkVec(kind >= 100 ? vecOfInt(kind % 100, kind >= 200) : vecOf((K)kind), (int64_t)n); *d = v->data; return v; }
extern "C" Slot* ddak_vecdata(void* v, unsigned long* n) { *n = ((Vec*)v)->len; return ((Vec*)v)->data; }
extern "C" void* ddak_object(unsigned long size, void (*destroy)(void*)) {
    if (!destroy) return GC_MALLOC_UNCOLLECTABLE(size);  // held by C++ callbacks the GC cannot see
    void* o = GC_MALLOC(size + sizeof(void*));  // the last word belongs to ddak_keep
    GC_register_finalizer_no_order(o, [](void* p, void* f) { ((void (*)(void*))f)(p); }, (void*)destroy, nullptr, nullptr);
    return o;
}
extern "C" void ddak_keep(void* obj, void** what, int n) {
    if (GC_base(obj) != obj) return;  // owned by the library
    void** list = (void**)GC_MALLOC(n * sizeof(void*));
    for (int i = 0; i < n; i++) list[i] = what[i];
    *(void***)((char*)obj + GC_size(obj) - sizeof(void*)) = list;
}
extern "C" void ddak_callback(Slot fn, Slot* args, int n, Slot* out) { *out = callClosure(currentCtx(), fn, std::vector<Slot>(args, args + n)); }
extern "C" void ddak_exception(const char* what) { rtError(currentCtx(), std::string("C++ 예외: ") + what); }
