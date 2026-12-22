// Heap objects, printing, serialization, native registry.
#include "runtime.h"
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <unistd.h>
#include <iostream>

Program* gProg = nullptr;
bool gRewind = false;
void (*gJitHook)(Function*) = nullptr;
std::vector<std::string> gArgs;

std::string Type::str() const {
    switch (k) {
        case K::Void: return "void";
        case K::Bool: return "bool";
        case K::Char: return "char";
        case K::Int: return "int";
        case K::Double: return "double";
        case K::String: return "string";
        case K::Vector: return "vector<" + elem->str() + ">";
        case K::Map: return "map<" + key->str() + ", " + elem->str() + ">";
        case K::Struct: case K::Foreign: case K::Native: return name;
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

bool SlotLess::operator()(const Slot& a, const Slot& b) const {
    if (k == K::String) {
        auto *x = (Str*)a.p, *y = (Str*)b.p;
        int r = std::memcmp(x->data, y->data, std::min(x->len, y->len));
        return r ? r < 0 : x->len < y->len;
    }
    if (k == K::Double) return a.d < b.d;
    return a.i < b.i;
}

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
    bool atomic = !t->elem->isObj() && (t->elem->k == K::Int || t->elem->k == K::Double || t->elem->k == K::Bool || t->elem->k == K::Char);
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
        case K::Map: return SP(new (GC) MapObj(t));
        case K::Struct: {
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
        case K::Map: {
            auto* m = (MapObj*)s.p;
            auto* n = new (GC) MapObj(m->t);
            for (auto& [k, v] : m->m) n->m.emplace_hint(n->m.end(), deepCopy(t->key, k), deepCopy(t->elem, v));
            return SP(n);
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
        case K::Map: {
            auto *x = (MapObj*)a.p, *y = (MapObj*)b.p;
            if (x->m.size() != y->m.size()) return false;
            for (auto i = x->m.begin(), j = y->m.begin(); i != x->m.end(); ++i, ++j)
                if (!deepEq(t->key, i->first, j->first) || !deepEq(t->elem, i->second, j->second)) return false;
            return true;
        }
        case K::Struct: {
            auto *x = (StructObj*)a.p, *y = (StructObj*)b.p;
            for (size_t i = 0; i < t->fields.size(); i++) if (!deepEq(t->fields[i], x->f[i], y->f[i])) return false;
            return true;
        }
        default: return a.i == b.i;
    }
}

std::string display(Type* t, Slot s, bool nested) {
    char buf[64];
    switch (t->k) {
        case K::Bool: return nested ? (s.i ? "true" : "false") : (s.i ? "1" : "0");  // same as C++ cout
        case K::Char: return nested ? std::string("'") + char(s.i) + "'" : std::string(1, char(s.i));
        case K::Int: return std::to_string(s.i);
        case K::Double: snprintf(buf, sizeof buf, "%g", s.d); return buf;
        case K::String: return nested ? "\"" + toStd(s) + "\"" : toStd(s);
        case K::Vector: {
            auto* v = (Vec*)s.p;
            std::string o = "[";
            for (int64_t i = 0; i < v->len; i++) o += (i ? ", " : "") + display(t->elem, v->data[i], true);
            return o + "]";
        }
        case K::Map: {
            std::string o = "{";
            bool first = true;
            for (auto& [k, v] : ((MapObj*)s.p)->m) {
                if (!first) o += ", ";
                first = false;
                o += display(t->key, k, true) + ": " + display(t->elem, v, true);
            }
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
    for (auto* t : gProg->types) if (t->k == K::Vector && t->elem->k == e) return t;
    auto* el = new Type;
    el->k = e;
    auto* v = new Type;
    v->k = K::Vector;
    v->elem = el;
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
    }
    auto strs = [&](const std::vector<std::string>& v) { w.n(v.size()); for (auto& s : v) w.s(s); };
    strs(p.strs); strs(p.natives); strs(p.modules); strs(p.files); strs(p.sources);
    w.n(p.funcs.size());
    for (auto* f : p.funcs) {
        w.s(f->name); w.n(f->nparams); w.n(f->nregs); w.n(f->memo); w.n(f->hasLoop); w.n(f->retType);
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
    }
    auto strs = [&](std::vector<std::string>& v) { for (size_t n = r.n(); n--;) v.push_back(r.s()); };
    strs(p->strs); strs(p->natives); strs(p->modules); strs(p->files); strs(p->sources);
    for (size_t n = r.n(); n--;) {
        auto* f = new Function;
        f->name = r.s(); f->nparams = r.n(); f->nregs = r.n(); f->memo = r.n(); f->hasLoop = r.n(); f->retType = r.n();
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
