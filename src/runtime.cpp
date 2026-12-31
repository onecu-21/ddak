// Heap objects, printing, serialization, native registry.
#include "port.h"
#include "runtime.h"
#include <cstdlib>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <utility>
#include <iostream>

Program* gProg = nullptr;
bool gRewind = false;
void initGC() {
    GC_set_all_interior_pointers(1);
#ifdef __linux__
    // Nothing in the data of LLVM and clang points to our objects, and looking through it takes longer than the rest
    GC_register_has_static_roots_callback([](const char* lib, void*, size_t) -> int { return !lib || (!strstr(lib, "libLLVM") && !strstr(lib, "libclang")); });
#endif
    GC_INIT();
    GC_expand_hp(16 << 20);  // short-lived objects would otherwise start a collection for every megabyte
}
void (*gJitHook)(Function*, int64_t) = nullptr;
int gJitHeat = 1000;
std::vector<std::string> gArgs;

std::string Type::str() const {
    switch (k) {
        case K::Void: return "void";
        case K::Bool: return "bool";
        case K::Char: return uns ? "unsigned char" : "char";
        case K::Int: return std::string(uns ? "unsigned " : "") + (bits == 64 ? "long long" : bits == 16 ? "short" : "int");
        case K::ULong: return "unsigned long long";
        case K::Double: return bits == 32 ? "float" : "double";
        case K::String: return "string";
        case K::BigInt: return "bigint";
        case K::Number: return "number";
        case K::Vector:
            if (order) return name + "<" + elem->str() + ", vector<" + elem->str() + ">, " + (order == 1 ? "greater<" + elem->str() + ">" : cmpT->str()) + ">";
            return (name.empty() ? "vector" : name) + "<" + elem->str() + ">";
        case K::Map: case K::Set: {
            std::string s = hash ? "unordered_" : "";
            s += k == K::Set ? "set<" + key->str() : "map<" + key->str() + ", " + elem->str();
            if (order) s += ", " + (order == 1 ? "greater<" + key->str() + ">" : cmpT->str());
            return s + ">";
        }
        case K::Struct: case K::Foreign: case K::Native: case K::Enum: case K::Stream: return name;
        case K::Pointer: return elem->str() + "*";
        case K::Error: return "error";
        case K::Channel: return "channel<" + elem->str() + ">";
        case K::Func: {
            std::string s = "func<" + elem->str();
            for (size_t i = 0; i < fields.size(); i++) s += ", " + fields[i]->str() + fieldNames[i];  // "&" marks references
            return s + ">";
        }
        case K::WaitGroup: return "wait_group";
        case K::Mutex: return "mutex";
        case K::Json: return "json::Value";
        case K::Null: return "nullptr";
    }
    return "?";
}

// ---------- ordering, hashing ----------
Slot userCall(int fn, std::initializer_list<Slot> args) {
    Ctx* c = currentCtx();
    Function* f = gProg->funcs[fn];
    Slot r[8] = {};
    size_t i = 0;
    for (Slot x : args) r[i++] = x;
    Slot* end = std::exchange(c->regsEnd, r);  // no room here, so ddakCall moves the arguments to a fresh register chunk
    int64_t line = c->line, file = c->file;
    ddakCall(c, f, r);
    c->regsEnd = end;
    c->line = line;
    c->file = file;
    return r[0];
}
// Parameters taken by value belong to the callee.
static Slot argFor(Function* f, int i, Type* t, Slot x) { return i < (int)f->refs.size() && f->refs[i] == 'v' ? deepCopy(t, x) : x; }
static bool userCmp(int fn, Type* t, Slot a, Slot b) { auto* f = gProg->funcs[fn]; return userCall(fn, {argFor(f, 0, t, a), argFor(f, 1, t, b)}).i != 0; }

int slotCmp(Type* t, Slot x, Slot y) {
    switch (t->k) {
        case K::String: {
            auto *p = (Str*)x.p, *q = (Str*)y.p;
            int r = std::memcmp(p->data, q->data, std::min(p->len, q->len));
            return r ? r : p->len < q->len ? -1 : p->len > q->len;
        }
        case K::Vector: {
            auto *p = (Vec*)x.p, *q = (Vec*)y.p;
            for (int64_t i = 0; i < std::min(p->len, q->len); i++) if (int r = slotCmp(t->elem, p->data[i], q->data[i])) return r;
            return p->len < q->len ? -1 : p->len > q->len;
        }
        case K::Struct:
            if (t->lessFn >= 0) return userCmp(t->lessFn, t, x, y) ? -1 : userCmp(t->lessFn, t, y, x);
            for (size_t i = 0; i < t->fields.size(); i++) if (int r = slotCmp(t->fields[i], ((StructObj*)x.p)->f[i], ((StructObj*)y.p)->f[i])) return r;
            return 0;
        case K::Double: return slotLess(t, x, y) ? -1 : slotLess(t, y, x);
        case K::ULong: return (uint64_t)x.i < (uint64_t)y.i ? -1 : x.i != y.i;
        case K::BigInt: return bigCmp(x, y);
        case K::Number: return numCmp(x, y);
        default: return x.i < y.i ? -1 : x.i > y.i;
    }
}
bool slotLess(Type* t, Slot x, Slot y) {
    switch (t->k) {
        case K::Double: return x.d < y.d || (y.d != y.d && x.d == x.d);  // NaN goes last, so the order stays consistent
        case K::ULong: return (uint64_t)x.i < (uint64_t)y.i;
        case K::Struct: if (t->lessFn >= 0) return userCmp(t->lessFn, t, x, y); [[fallthrough]];
        case K::String: case K::Vector: case K::BigInt: case K::Number: return slotCmp(t, x, y) < 0;
        default: return x.i < y.i;
    }
}
bool Order::operator()(const Slot& a, const Slot& b) const {
    Type* e = c->k == K::Vector ? c->elem : c->key;
    if (!c->order) return slotLess(e, a, b);
    if (c->order == 1) return slotLess(e, b, a);
    if (!c->cmpObj) { auto* o = (Slot*)GC_MALLOC_UNCOLLECTABLE(sizeof(Slot)); *o = defaultVal(c->cmpT); c->cmpObj = o; }
    int fn = c->cmpT->callFn;
    auto* f = gProg->funcs[fn];
    return userCall(fn, {*(Slot*)c->cmpObj, argFor(f, 1, e, a), argFor(f, 2, e, b)}).i != 0;
}
static size_t hashOf(Type* t, Slot s) {
    auto mix = [](size_t h, size_t x) { return (h ^ x) * 0x9E3779B97F4A7C15ull + (h >> 29); };
    switch (t->k) {
        case K::String: return std::hash<std::string_view>()({((Str*)s.p)->data, (size_t)((Str*)s.p)->len});
        case K::BigInt: return bigHash(s);
        case K::Number: return numHash(s);
        case K::Double: return s.d == 0 ? 0 : std::hash<double>()(s.d);
        case K::Vector: { size_t h = 1; for (int64_t i = 0; i < ((Vec*)s.p)->len; i++) h = mix(h, hashOf(t->elem, ((Vec*)s.p)->data[i])); return h; }
        case K::Struct: { size_t h = 2; for (size_t i = 0; i < t->fields.size(); i++) h = mix(h, hashOf(t->fields[i], ((StructObj*)s.p)->f[i])); return h; }
        default: { uint64_t x = s.i; x ^= x >> 32; return x * 0x9E3779B97F4A7C15ull >> 7; }
    }
}
size_t SlotHash::operator()(const Slot& a) const { return hashOf(t, a); }
bool SlotEq::operator()(const Slot& a, const Slot& b) const { return deepEq(t, a, b); }

// ---------- strings ----------
Str* mkStr(const char* s, size_t n) {
    auto* o = (Str*)GC_MALLOC(sizeof(Str));
    o->len = o->cap = (int64_t)n;
    o->data = (char*)GC_MALLOC_ATOMIC(n + 1);
    std::memcpy(o->data, s, n);
    o->data[n] = 0;
    return o;
}
void strAppend(Str* s, const char* d, size_t n) {
    if (s->len + (int64_t)n > s->cap) {
        int64_t cap = std::max<int64_t>(s->cap * 2, s->len + n);
        char* nd = (char*)GC_MALLOC_ATOMIC(cap + 1);
        std::memcpy(nd, s->data, s->len);
        std::memmove(nd + s->len, d, n);
        s->data = nd;
        s->cap = cap;
    } else std::memmove(s->data + s->len, d, n);
    s->len += n;
    s->data[s->len] = 0;
}

// ---------- vectors / structs ----------
Vec* mkVec(Type* t, int64_t n) {
    auto* v = (Vec*)GC_MALLOC(sizeof(Vec));
    v->t = t;
    v->len = v->cap = n;
    bool atomic = !t->elem->isObj() && (t->elem->k == K::Int || t->elem->k == K::ULong || t->elem->k == K::Enum || t->elem->k == K::Double || t->elem->k == K::Bool || t->elem->k == K::Char);
    v->data = n ? (Slot*)(atomic ? GC_MALLOC_ATOMIC(n * sizeof(Slot)) : GC_MALLOC(n * sizeof(Slot))) : nullptr;
    if (atomic && n) std::memset(v->data, 0, n * sizeof(Slot));
    return v;
}
void vecPush(Vec* v, Slot x) {
    if (v->len == v->cap) {
        int64_t cap = std::max<int64_t>(4, v->cap * 2);
        Vec* n = mkVec(v->t, cap);
        if (v->len) std::memcpy(n->data, v->data, v->len * sizeof(Slot));
        v->data = n->data;
        v->cap = cap;
        v->front = 0;
    }
    v->data[v->len++] = x;
}
StructObj* mkStruct(Type* t) {
    auto* o = (StructObj*)GC_MALLOC(sizeof(Type*) + sizeof(Slot) * std::max<size_t>(1, t->fields.size()));
    o->t = t;
    return o;
}

Slot defaultVal(Type* t) {
    switch (t->k) {
        case K::String: return SP(mkStr("", 0));
        case K::Vector: return SP(mkVec(t, 0));
        case K::Map: case K::Set: return t->hash ? SP(new (GC) HashObj(t)) : SP(new (GC) MapObj(t));
        case K::Stream: return SI(1);
        case K::Struct: {
            if (t->newFn >= 0) return userCall(t->newFn, {});
            if (t->rawFn >= 0) return userCall(t->rawFn, {});
            auto* o = mkStruct(t);
            for (size_t i = 0; i < t->fields.size(); i++) o->f[i] = defaultVal(t->fields[i]);
            return SP(o);
        }
        case K::Channel: return SP(mkChan(t, 0));
        case K::WaitGroup: return SP(mkWaitGroup());
        case K::Mutex: return SP(mkMutex());
        case K::Json: return SP(new (GC) JsonVal());
        default: return SI(0);
    }
}

Slot deepCopy(Type* t, Slot s) {
    switch (t->k) {
        case K::String: { auto* x = (Str*)s.p; return SP(mkStr(x->data, x->len)); }
        case K::Vector: {
            auto* v = (Vec*)s.p;
            Vec* n = mkVec(v->t, v->len);
            if (t->elem->isObj()) for (int64_t i = 0; i < v->len; i++) n->data[i] = deepCopy(t->elem, v->data[i]);
            else if (v->len) std::memcpy(n->data, v->data, v->len * sizeof(Slot));
            return SP(n);
        }
        case K::Map: case K::Set: {
            Slot n = defaultVal(*(Type**)s.p);
            onMaps(n.p, s.p, [&](auto& to, auto& from) {
                for (auto& [k, v] : from) to.emplace_hint(to.end(), deepCopy(t->key, k), deepCopy(t->elem, v));
            });
            return n;
        }
        case K::Struct: {
            auto* o = (StructObj*)s.p;
            auto* n = mkStruct(t);
            for (size_t i = 0; i < t->fields.size(); i++) n->f[i] = deepCopy(t->fields[i], o->f[i]);
            return SP(n);
        }
        default: return s;
    }
}

bool deepEq(Type* t, Slot a, Slot b) {
    switch (t->k) {
        case K::Double: return a.d == b.d;
        case K::BigInt: return bigCmp(a, b) == 0;
        case K::Number: return numEq(a, b);
        case K::String: {
            auto *x = (Str*)a.p, *y = (Str*)b.p;
            return x->len == y->len && std::memcmp(x->data, y->data, x->len) == 0;
        }
        case K::Vector: {
            auto *x = (Vec*)a.p, *y = (Vec*)b.p;
            if (x->len != y->len) return false;
            for (int64_t i = 0; i < x->len; i++) if (!deepEq(t->elem, x->data[i], y->data[i])) return false;
            return true;
        }
        case K::Map: case K::Set:
            return onMaps(a.p, b.p, [&](auto& x, auto& y) {
                if (x.size() != y.size()) return false;
                for (auto& [k, v] : x) { auto j = y.find(k); if (j == y.end() || !deepEq(t->elem, v, j->second)) return false; }
                return true;
            });
        case K::Struct: {
            if (t->eqFn >= 0) return userCmp(t->eqFn, t, a, b);
            auto *x = (StructObj*)a.p, *y = (StructObj*)b.p;
            for (size_t i = 0; i < t->fields.size(); i++) if (!deepEq(t->fields[i], x->f[i], y->f[i])) return false;
            return true;
        }
        case K::Native: if (isPython(t)) return a.i == b.i || gPython.equal(a, b); return a.i == b.i;
        default: return a.i == b.i;
    }
}

PythonHooks gPython;
NumFmt gNumFmt;
std::string display(Type* t, Slot s, bool nested) {
    char buf[64];
    switch (t->k) {
        case K::Bool: return nested ? (s.i ? "true" : "false") : (s.i ? "1" : "0");  // same as C++ cout
        case K::Char: return nested ? std::string("'") + char(s.i) + "'" : std::string(1, char(s.i));
        case K::Int: return std::to_string(s.i);
        case K::ULong: return std::to_string((uint64_t)s.i);
        case K::BigInt: return bigStr(s);
        case K::Number: {  // whole numbers in full; fixed and scientific treat every number alike
            if (int64_t v; numIsInt(s, &v) && gNumFmt.conv == 'g') return std::to_string(v);
            static Type real{K::Double};
            NumFmt old = gNumFmt;
            if (old.conv == 'g' && !old.set) gNumFmt.prec = 15;
            std::string o = display(&real, SD(numToD(s)));
            gNumFmt = old;
            return o;
        }
        case K::Double: {
            char f[] = {'%', '.', '*', gNumFmt.conv, 0}, big[512];
            snprintf(big, sizeof big, f, std::min(gNumFmt.prec, 100), s.d);
            return big;
        }
        case K::Enum:
            if (!t->uns) for (size_t i = 0; i < t->values.size(); i++) if (t->values[i] == s.i) return t->fieldNames[i];
            return std::to_string(s.i);
        case K::Set: {
            std::string o = "{";
            onMap(s.p, [&](auto& m) { for (auto& kv : m) o += (o.size() > 1 ? ", " : "") + display(t->key, kv.first, true); });
            return o + "}";
        }
        case K::String: return nested ? "\"" + toStd(s) + "\"" : toStd(s);
        case K::Vector: {
            auto* v = (Vec*)s.p;
            std::string o = "[";
            for (int64_t i = 0; i < v->len; i++) o += (i ? ", " : "") + display(t->elem, v->data[i], true);
            return o + "]";
        }
        case K::Map: {
            std::string o = "{";
            onMap(s.p, [&](auto& m) { for (auto& kv : m) o += (o.size() > 1 ? ", " : "") + display(t->key, kv.first, true) + ": " + display(t->elem, kv.second, true); });
            return o + "}";
        }
        case K::Struct: {
            auto* x = (StructObj*)s.p;
            std::string o = "{";
            for (size_t i = 0; i < t->fields.size(); i++)
                o += (i ? ", " : "") + t->fieldNames[i] + ": " + display(t->fields[i], x->f[i], true);
            return o + "}";
        }
        case K::Json: {
            auto* j = (JsonVal*)s.p;
            return j->t == JsonVal::Str && !nested ? std::string(j->s->data, j->s->len) : jsonDump(j, -1);
        }
        case K::Null: return "nullptr";
        case K::Void: return "void";
        case K::Error: return !s.p ? "nullptr" : nested ? "\"" + toStd(s) + "\"" : toStd(s);
        default:
            if (isPython(t)) return gPython.text(s, nested);
            if (!s.p) return "nullptr";
            snprintf(buf, sizeof buf, "%p", s.p);
            return t->str() + "@" + buf;
    }
}

Type* findType(K k, const std::string& name) {
    for (auto* t : gProg->types) if (t->k == k && t->name == name) return t;
    return nullptr;
}
Type* vecOf(K e) {
    for (auto* t : gProg->types) if (t->k == K::Vector && t->name.empty() && t->elem->k == e) return t;
    auto* el = new Type;
    el->k = e;
    if (e == K::Int) el->bits = 32;
    auto* v = new Type;
    v->k = K::Vector;
    v->elem = el;
    gProg->types.push_back(v);
    return v;
}

Type* vecOfInt(int bits, bool uns) {
    K k = bits == 8 ? K::Char : bits == 64 && uns ? K::ULong : K::Int;
    auto fits = [&](Type* e) { return e->k == k && (k == K::ULong || (e->uns == uns && (k == K::Char || e->bits == bits))); };
    for (auto* t : gProg->types) if (t->k == K::Vector && t->name.empty() && fits(t->elem)) return t;
    auto *el = new Type, *v = new Type;
    el->k = k; el->bits = bits; el->uns = uns;
    v->k = K::Vector; v->elem = el;
    gProg->types.push_back(v);
    return v;
}

// ---------- natives ----------
static std::unordered_map<std::string, Native>& natives() {
    static std::unordered_map<std::string, Native> m;
    return m;
}
void regNative(const char* name, Native f) { natives()[name] = f; }
Native findNative(const std::string& name) {
    auto it = natives().find(name);
    return it == natives().end() ? nullptr : it->second;
}

// ---------- serialization (used by `ddak build`) ----------
namespace {
struct W {
    std::string o;
    void n(int64_t v) { o.append((char*)&v, 8); }
    void s(const std::string& x) { n(x.size()); o += x; }
};
struct Rd {
    const std::string& b;
    size_t p = 0;
    int64_t n() { int64_t v; std::memcpy(&v, b.data() + p, 8); p += 8; return v; }
    std::string s() { size_t k = n(); std::string r = b.substr(p, k); p += k; return r; }
};
}
std::string serialize(const Program& p) {
    W w;
    w.n(p.types.size());
    auto tid = [&](Type* t) { return t ? t->id : -1; };
    for (auto* t : p.types) {
        w.n((int)t->k); w.n(tid(t->elem)); w.n(tid(t->key)); w.s(t->name);
        w.n(t->fields.size());
        for (auto* f : t->fields) w.n(tid(f));
        w.n(t->fieldNames.size());
        for (auto& f : t->fieldNames) w.s(f);
        w.n(t->values.size());
        for (auto v : t->values) w.n(v);
        w.n(tid(t->cmpT));
        for (int v : {t->bits, (int)t->uns, (int)t->hash, t->order, t->lessFn, t->eqFn, t->callFn, t->rawFn, t->newFn}) w.n(v);
    }
    auto strs = [&](const std::vector<std::string>& v) { w.n(v.size()); for (auto& s : v) w.s(s); };
    strs(p.strs); strs(p.natives); strs(p.modules); strs(p.files); strs(p.sources);
    w.n(p.funcs.size());
    for (auto* f : p.funcs) {
        w.s(f->name); w.s(f->refs); w.n(f->nparams); w.n(f->nregs); w.n(f->memo); w.n(f->hasLoop); w.n(f->retType);
        w.n(f->paramKinds.size());
        for (auto k : f->paramKinds) w.n((int)k);
        w.n(f->code.size());
        for (auto& i : f->code) { w.n(i.op); w.n(i.a); w.n(i.b); w.n(i.c); w.n(i.imm); w.n(i.line); w.n(i.file); }
    }
    w.n(p.initFuncs.size());
    for (int i : p.initFuncs) w.n(i);
    w.n(p.nglobals); w.n(p.mainFunc);
    return w.o;
}
Program* deserialize(const std::string& blob) {
    Rd r{blob};
    auto* p = new Program;
    size_t nt = r.n();
    for (size_t i = 0; i < nt; i++) { p->types.push_back(new Type); p->types[i]->id = (int)i; }
    auto ty = [&](int64_t i) { return i < 0 ? nullptr : p->types[i]; };
    for (auto* t : p->types) {
        t->k = (K)r.n(); t->elem = ty(r.n()); t->key = ty(r.n()); t->name = r.s();
        for (size_t n = r.n(); n--;) t->fields.push_back(ty(r.n()));
        for (size_t n = r.n(); n--;) t->fieldNames.push_back(r.s());
        for (size_t n = r.n(); n--;) t->values.push_back(r.n());
        t->cmpT = ty(r.n());
        t->bits = r.n(); t->uns = r.n(); t->hash = r.n(); t->order = r.n();
        for (int* v : {&t->lessFn, &t->eqFn, &t->callFn, &t->rawFn, &t->newFn}) *v = r.n();
    }
    auto strs = [&](std::vector<std::string>& v) { for (size_t n = r.n(); n--;) v.push_back(r.s()); };
    strs(p->strs); strs(p->natives); strs(p->modules); strs(p->files); strs(p->sources);
    for (size_t n = r.n(); n--;) {
        auto* f = new Function;
        f->name = r.s(); f->refs = r.s(); f->nparams = r.n(); f->nregs = r.n(); f->memo = r.n(); f->hasLoop = r.n(); f->retType = r.n();
        for (size_t k = r.n(); k--;) f->paramKinds.push_back((K)r.n());
        for (size_t k = r.n(); k--;) {
            Instr i;
            i.op = (Op)r.n(); i.a = r.n(); i.b = r.n(); i.c = r.n(); i.imm = r.n(); i.line = r.n(); i.file = r.n();
            f->code.push_back(i);
        }
        p->funcs.push_back(f);
    }
    for (size_t n = r.n(); n--;) p->initFuncs.push_back(r.n());
    p->nglobals = r.n(); p->mainFunc = r.n();
    return p;
}

// Normally in libgccpp, which would also replace the global operator new.
GC_API void GC_CALL GC_throw_bad_alloc() { fprintf(stderr, "메모리가 부족합니다\n"); _exit(1); }
