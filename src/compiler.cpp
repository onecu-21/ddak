// Type checking and bytecode generation in one pass over the AST.
#include "compiler.h"
#include "packages.h"
#include "parser.h"
#include "port.h"
#include <cerrno>
#include <cstdlib>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>
#include <utility>

namespace fs = std::filesystem;
SourceFiles gSources;

namespace {

struct Module;
struct FuncSym {
    FuncDecl* d = nullptr;
    Module* m = nullptr;
    Type* ret = nullptr;
    std::vector<Type*> params;
    std::vector<char> ref;     // 0 value, '&' reference, 'c' const reference
    int index = -1;
    std::string native;
    Type* self = nullptr;
    bool retRef = false;       // returns T&: the call leaves a Slot* behind
    FuncSym* next = nullptr;   // other functions of the same name
    size_t required() const { size_t n = 0; while (n < params.size() && !d->params[n].def) n++; return n; }
};
struct StructSym {
    StructDecl* d = nullptr;
    Module* m = nullptr;
    Type* t = nullptr;
    StructSym* base = nullptr;
    std::map<std::string, FuncSym*> methods;
    std::map<std::string, Type*> props;  // native classes
    FuncSym* ctors = nullptr;
};
struct GlobalSym { Stmt* d; Module* m; Type* t = nullptr; int index = 0; bool ready = false; bool isConst = false; };
struct Sym {
    FuncSym* f = nullptr;
    StructSym* s = nullptr;
    GlobalSym* g = nullptr;
    bool priv = false;
    Type* en = nullptr;              // enum, or the type of an enumerator when isVal
    bool isVal = false;
    int64_t val = 0;
    AliasDecl* alias = nullptr;
    Module* m = nullptr;             // where the alias was written
};

struct Module {
    std::string path, name;
    int file = 0;
    bool builtin = false;
    Unit unit;
    std::map<std::string, Sym> syms;
    std::vector<Module*> open;                 // import "x";
    std::map<std::string, Module*> named;      // import x; / import "x" as y;
    std::map<std::string, std::string> picked; // import name@x;  name -> "@x::name"
    bool foreign = false;
};

struct Val { Type* t = nullptr; int r = -1; bool owned = false; int ref = -1; };  // ref: register with the Slot* a T& function returned

struct Local {
    std::string name;
    Type* t;
    int r;
    bool mem = false;     // register holds a Slot* (reference or boxed variable)
    bool isRef = false;
    bool isConst = false;
    bool captured = false;
    bool shared = false;  // const reference parameter: object belongs to the caller
    bool watch = false;
};

struct LVal {
    enum Kind { Reg, Mem, Char, Deref, Prop, JsonIdx, PyAttr, PyItem } k = Reg;
    int r = -1, idx = -1;
    Type* t = nullptr;
    std::string prop;
    bool intKey = false;
};

struct Fn {
    Function* f;
    Fn* parent = nullptr;
    Module* m;
    std::deque<Local> locals;
    std::vector<size_t> scopes;
    int top = 0;
    Type* ret = nullptr;
    bool deduce = false;
    std::set<std::string> boxed;
    StructSym* self = nullptr;
    char capture = 0;
    std::vector<std::vector<int>*> breaks, continues;
    bool retRef = false;
    int tryErr = -1;             // `auto [v, err] = expr`: failing natives store here and jump out
    std::vector<int> tryJumps;
};

int editDistance(const std::string& a, const std::string& b) {
    std::vector<std::vector<int>> d(a.size() + 1, std::vector<int>(b.size() + 1));
    for (size_t i = 0; i <= a.size(); i++) for (size_t j = 0; j <= b.size(); j++) {
        if (!i || !j) { d[i][j] = int(i + j); continue; }
        d[i][j] = std::min({d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + (a[i - 1] != b[j - 1])});
        if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) d[i][j] = std::min(d[i][j], d[i - 2][j - 2] + 1);
    }
    return d[a.size()][b.size()];
}

struct Compiler {
    Program* P = new Program;
    FFI* ffi = nullptr;
    int ffiCount = 0;
    std::string rootDir;
    bool checkOnly = false;
    std::map<std::string, Module*> modules;
    std::vector<Module*> order;                // dependencies first
    std::map<std::string, Type*> interned;
    std::map<std::string, int> strIdx, natIdx;
    std::map<Type*, StructSym*> structOf;
    std::map<std::string, int> ffiMemo;
    std::map<std::string, FType> probeMemo;
    std::vector<std::string> foreignLines, links;
    Fn* F = nullptr;
    Pos at;
    std::map<FuncDecl*, FuncSym*> symOf;
    std::map<Type*, std::map<std::string, Sym>> enumItems;
    std::set<AliasDecl*> resolving;
    bool plainLong = false;                    // spell 64-bit integers `long` instead of `long long` in C++ code
    Type *tShort, *tLong, *tUShort, *tUInt, *tULong, *tUChar, *tFloat, *tBig, *tNum, *tOStream, *tIStream;
    Type *tVoid, *tBool, *tChar, *tInt, *tDouble, *tString, *tNull, *tJson, *tWG, *tMutex, *tError;

    // ---------- types ----------
    Type* add(Type* t) { t->id = (int)P->types.size(); P->types.push_back(t); return t; }
    Type* prim(K k) { auto* t = new Type; t->k = k; return add(t); }
    Type* primInt(K k, int bits, bool uns) { auto* t = prim(k); t->bits = bits; t->uns = uns; return t; }
    struct Extra { std::string name; bool hash = false; int order = 0; Type* cmpT = nullptr; };
    Type* compose(K k, Type* elem, Type* key = nullptr) { return compose(k, elem, key, Extra()); }
    Type* compose(K k, Type* elem, Type* key, const Extra& x) {
        std::string id = std::to_string((int)k) + ":" + std::to_string(elem->id) + ":" + (key ? std::to_string(key->id) : "");
        id += ":" + x.name + ":" + std::to_string(x.hash) + std::to_string(x.order) + (x.cmpT ? std::to_string(x.cmpT->id) : "");
        auto& t = interned[id];
        if (!t) {
            auto* n = new Type;
            n->k = k; n->elem = elem; n->key = key; n->name = x.name; n->hash = x.hash; n->order = x.order; n->cmpT = x.cmpT;
            t = add(n);
        }
        return t;
    }
    Type* vec(Type* e) { return compose(K::Vector, e); }
    Type* func(Type* ret, const std::vector<Type*>& ps, const std::vector<bool>& refs) {
        std::string id = "f" + std::to_string(ret->id);
        for (size_t i = 0; i < ps.size(); i++) id += "," + std::to_string(ps[i]->id) + (refs[i] ? "&" : "");
        auto& t = interned[id];
        if (!t) {
            auto* n = new Type;
            n->k = K::Func; n->elem = ret; n->fields = ps;
            for (bool r : refs) n->fieldNames.push_back(r ? "&" : "");
            t = add(n);
        }
        return t;
    }
    Type* pairOf(Type* a, Type* b) {
        std::string id = "p" + std::to_string(a->id) + "," + std::to_string(b->id);
        auto& t = interned[id];
        if (!t) {
            auto* n = new Type;
            n->k = K::Struct; n->name = "pair<" + a->str() + ", " + b->str() + ">";
            n->fields = {a, b}; n->fieldNames = {"first", "second"};
            t = add(n);
        }
        return t;
    }
    Type* foreignType(const FType& f) {
        switch (f.k) {
            case K::Void: return tVoid;
            case K::Bool: return tBool;
            case K::Char: return f.uns ? tUChar : tChar;
            case K::Int: return f.bits >= 64 ? tLong : f.bits == 16 ? f.uns ? tUShort : tShort : f.uns ? tUInt : tInt;
            case K::ULong: return tULong;
            case K::Double: return f.bits == 32 ? tFloat : tDouble;
            case K::String: return tString;
            case K::Null: return tNull;
            case K::Vector: { FType e; e.k = f.elem; e.bits = f.bits; e.uns = f.uns; return vec(foreignType(e)); }
            default: break;
        }
        auto& t = interned["F" + f.name];
        if (!t) { auto* n = new Type; n->k = K::Foreign; n->name = f.name; t = add(n); }
        return t;
    }
    static bool integral(Type* t) { return t->k == K::Int || t->k == K::ULong || t->k == K::Char || t->k == K::Bool || (t->k == K::Enum && t->uns); }
    static bool num(Type* t) { return integral(t) || t->k == K::Double; }
    static bool big(Type* t) { return t->k == K::BigInt; }
    static bool isNumber(Type* t) { return t->k == K::Number; }
    static bool numeric(Type* t) { return num(t) || big(t) || isNumber(t); }
    static bool seq(Type* t) { return t->k == K::Vector && (t->name.empty() || t->name == "deque"); }  // has v[i]
    // C++ rules: small integers become int; then the wider type wins, and unsigned wins a tie.
    Type* promote(Type* t) { return big(t) || isNumber(t) || t->k == K::Double || t->k == K::ULong || (t->k == K::Int && t->bits >= 32) ? t : tInt; }
    Type* common(Type* a, Type* b) {
        if (isNumber(a) || isNumber(b)) return tNum;
        if (big(a) || big(b)) return tBig;
        if (a->k == K::Double || b->k == K::Double) return a->k != K::Double ? b : b->k != K::Double ? a : a->bits == 32 ? b : a;
        a = promote(a); b = promote(b);
        if (a == b) return a;
        if (a->k == K::ULong || b->k == K::ULong) return tULong;
        return a->bits != b->bits ? (a->bits > b->bits ? a : b) : tUInt;
    }
    static bool fits(Type* f, Type* to) {  // every value of f is also a value of to, in the same representation
        if (!to->wrap() || f->k == K::Bool) return true;
        if (f->k == K::ULong) return false;
        int fb = f->k == K::Char ? 8 : f->k == K::Enum ? 32 : f->bits, tb = std::abs(to->wrap());
        bool fu = f->k != K::Enum && f->uns, tu = to->wrap() > 0;
        return fu == tu ? fb <= tb : fu && fb < tb;
    }
    bool hasLess(Type* t) { return t->lessFn != -1; }
    bool keyable(Type* t, bool hash) {
        if (numeric(t) || t->k == K::String || t->k == K::Enum || t->k == K::Pointer) return true;
        if (t->k == K::Vector) return keyable(t->elem, hash);
        if (t->k != K::Struct) return false;
        if (t->name.rfind("pair<", 0) == 0) return keyable(t->fields[0], hash) && keyable(t->fields[1], hash);
        return hash || hasLess(t);
    }

    static std::string spell(TypeNode* n) {
        std::string s = n->name;
        if (!n->args.empty()) {
            s += "<";
            for (size_t i = 0; i < n->args.size(); i++) s += (i ? ", " : "") + spell(n->args[i].get());
            s += ">";
        }
        for (int i = 0; i < n->pointer; i++) s += "*";
        return s;
    }
    Type* resolve(TypeNode* n, Module* m) {
        std::string s = full(n->name, m);
        static const std::set<std::string> own = {"std::string", "std::vector", "std::map", "std::pair"};
        if (own.count(s) || (!m->foreign && s.rfind("std::", 0) == 0)) s = s.substr(5);
        auto need = [&](size_t k) {
            if (n->args.size() != k) fail(n->pos, s + "에는 타입이 " + std::to_string(k) + "개 필요합니다: " + s + "<...>");
        };
        auto noPtr = [&](Type* t) {
            if (n->pointer) fail(n->pos, "포인터는 struct에만 쓸 수 있습니다. 값을 함수에서 바꾸려면 " + t->str() + "& 를 쓰세요");
            return t;
        };
        const std::map<std::string, Type*> nums = {
            {"int", tInt}, {"int32_t", tInt}, {"short", tShort}, {"int16_t", tShort}, {"int8_t", tChar},
            {"long", tLong}, {"long long", tLong}, {"int64_t", tLong}, {"ptrdiff_t", tLong}, {"ssize_t", tLong},
            {"unsigned int", tUInt}, {"uint32_t", tUInt}, {"unsigned short", tUShort}, {"uint16_t", tUShort}, {"unsigned char", tUChar}, {"uint8_t", tUChar},
            {"unsigned long", tULong}, {"unsigned long long", tULong}, {"uint64_t", tULong}, {"size_t", tULong},
            {"float", tFloat}, {"double", tDouble}};
        if (s == "void") return noPtr(tVoid);
        if (auto it = nums.find(s); it != nums.end() && !(m->foreign && n->pointer)) return noPtr(it->second);
        if (s == "bool") return noPtr(tBool);
        if (s == "char") {
            if (n->pointer) fail(n->pos, "char* 대신 string을 쓰세요");
            return tChar;
        }
        if (s == "string") return noPtr(tString);
        if (s == "wait_group") return noPtr(tWG);
        if (s == "mutex") return noPtr(tMutex);
        if (s == "vector") { need(1); return noPtr(vec(value(n->args[0].get(), m))); }
        if (s == "channel") { need(1); return noPtr(compose(K::Channel, value(n->args[0].get(), m))); }
        if (s == "pair") { need(2); return noPtr(pairOf(value(n->args[0].get(), m), value(n->args[1].get(), m))); }
        bool mine = n->args.empty() && m->syms.count(s);  // the program's own struct may use one of these names
        if (!mine && (s == "map" || s == "unordered_map" || s == "set" || s == "unordered_set")) {
            bool isMap = s.find("map") != std::string::npos, hash = s[0] == 'u';
            size_t want = isMap ? 2 : 1;
            if (n->args.size() != want && (hash || n->args.size() != want + 1)) need(want);
            Type* k = value(n->args[0].get(), m);
            Extra x;
            x.hash = hash;
            if (n->args.size() > want) ordering(n->args[want].get(), m, x);
            if (!keyable(k, hash || x.order == 2)) fail(n->args[0]->pos, k->k == K::Struct ? k->str() + "을(를) " + s + "의 키로 쓰려면 bool operator<(const " + k->str() + "& o) const 를 정의하세요" : k->str() + "은(는) " + s + "의 키로 쓸 수 없습니다");
            return noPtr(compose(isMap ? K::Map : K::Set, isMap ? value(n->args[1].get(), m) : tBool, k, x));
        }
        if (!mine && (s == "deque" || s == "stack" || s == "queue")) { need(1); Extra x; x.name = s; return noPtr(compose(K::Vector, value(n->args[0].get(), m), nullptr, x)); }
        if (!mine && s == "priority_queue") {
            if (n->args.size() != 1 && n->args.size() != 3) fail(n->pos, "priority_queue<T> 또는 priority_queue<T, vector<T>, greater<T>> 형태로 쓰세요");
            Type* e = value(n->args[0].get(), m);
            Extra x;
            x.name = s;
            if (n->args.size() == 3) ordering(n->args[2].get(), m, x);
            if (x.order != 2 && !sortable(e)) fail(n->args[0]->pos, e->str() + "은(는) 비교할 수 없습니다" + (e->k == K::Struct ? ". bool operator<(const " + e->str() + "& o) const 를 정의하세요" : ""));
            return noPtr(compose(K::Vector, e, nullptr, x));
        }
        if (s == "func") {
            if (n->args.empty()) fail(n->pos, "func<반환 타입, 인자 타입...> 형태로 쓰세요");
            std::vector<Type*> ps;
            std::vector<bool> refs;
            for (size_t i = 1; i < n->args.size(); i++) {
                ps.push_back(value(n->args[i].get(), m, true));
                refs.push_back(n->args[i]->ref && !n->args[i]->isConst);
            }
            return noPtr(func(resolve(n->args[0].get(), m), ps, refs));
        }
        if (s == "Value" && m->builtin && m->name == "json") return tJson;
        if (s == "auto") fail(n->pos, "여기에는 auto를 쓸 수 없습니다");
        if (!mine && s == "bigint") return noPtr(tBig);
        if (!mine && s == "number") return noPtr(tNum);
        if (s == "ostream") return noPtr(tOStream);
        if (s == "istream") return noPtr(tIStream);
        if (Sym* y = lookup(s, m, n->pos)) {
            if (y->alias) {
                if (!resolving.insert(y->alias).second) fail(n->pos, "'" + s + "'이(가) 자기 자신을 가리킵니다");
                Type* t = resolve(y->alias->type.get(), y->m);
                resolving.erase(y->alias);
                if (!n->pointer) return t;
                if (t->k != K::Struct || n->pointer > 1) return noPtr(t);
                return compose(K::Pointer, t);
            }
            if (y->en && !y->isVal) return noPtr(y->en);
            if (!y->s) fail(n->pos, "'" + s + "'는 타입이 아닙니다");
            Type* t = y->s->t;
            if (t->k == K::Native) return t;  // built-in classes are always handles
            if (n->pointer > 1) fail(n->pos, "이중 포인터는 지원하지 않습니다");
            return n->pointer ? compose(K::Pointer, t) : t;
        }
        if (s == "error") return noPtr(tError);
        size_t c = s.rfind("::");
        if (c != std::string::npos) {
            auto it = m->named.find(s.substr(0, c));
            if (it != m->named.end() && it->second->builtin && it->second->name == "json" && s.substr(c + 2) == "Value") return tJson;
        }
        if (m->foreign) {
            FType f;
            std::string err;
            if (ffi->probeType(spell(n), f, err)) return foreignType(f);
            fail(n->pos, "C/C++ 타입 '" + spell(n) + "'를 찾을 수 없습니다: " + err);
        }
        std::vector<std::string> names = {"int", "double", "bool", "char", "string", "vector", "map", "channel", "void", "error"};
        for (auto* x : {"long long", "bigint", "number", "unsigned", "size_t", "set", "unordered_map", "unordered_set", "deque", "stack", "queue", "priority_queue", "pair"}) names.push_back(x);
        for (auto& [k, v] : m->syms) if (v.s || v.en || v.alias) names.push_back(k);
        if (s == "tuple" || s == "optional" || s == "multiset" || s == "multimap" || s == "list" || s == "bitset") fail(n->pos, s + "은(는) 아직 없습니다");
        fail(n->pos, "'" + s + "'라는 타입이 없습니다" + suggest(s, names));
    }
    // The third argument of set, map and priority_queue.
    void ordering(TypeNode* n, Module* m, Extra& x) {
        std::string s = n->name.rfind("std::", 0) == 0 ? n->name.substr(5) : n->name;
        if (s == "less") return;
        if (s == "greater") { x.order = 1; return; }
        Type* t = resolve(n, m);
        bool ok = false;
        if (t->k == K::Struct && structOf.count(t)) for (auto& f : structOf[t]->d->methods) ok |= f->name == "operator()" && f->params.size() == 2;
        if (!ok) fail(n->pos, "비교 타입은 less, greater, 또는 bool operator()(a, b)가 있는 struct여야 합니다");
        checkCmp(t);
        x.order = 2;
        x.cmpT = t;
    }
    Type* value(TypeNode* n, Module* m, bool refOk = false) {
        if (n->ref && !refOk) fail(n->pos, "참조는 지역 변수와 매개변수에만 쓸 수 있습니다");
        Type* t = resolve(n, m);
        if (t->k == K::Void) fail(n->pos, "void는 값으로 쓸 수 없습니다");
        return t;
    }
    std::string suggest(const std::string& s, const std::vector<std::string>& names) {
        std::string best;
        int bd = 3;
        for (auto& n : names) {
            int d = editDistance(s, n);
            if (d < bd && d < (int)std::max<size_t>(s.size(), 2)) { bd = d; best = n; }
        }
        return best.empty() ? "" : ". 혹시 '" + best + "'?";
    }

    // ---------- symbols ----------
    static const std::string& full(const std::string& name, Module* m) {
        auto it = m->picked.find(name);
        return it == m->picked.end() ? name : it->second;
    }
    Sym* lookup(const std::string& written, Module* m, Pos pos) {
        const std::string& name = full(written, m);
        size_t c = name.rfind("::");
        if (c != std::string::npos) {
            std::string ns = name.substr(0, c), id = name.substr(c + 2);
            auto it = m->named.find(ns);
            if (it == m->named.end()) {
                if (Sym* e = ns == "std" ? nullptr : lookup(ns, m, pos)) {  // Color::Red
                    Type* t = e->alias ? resolve(e->alias->type.get(), e->m) : e->isVal ? nullptr : e->en;
                    if (t && t->k == K::Enum) {
                        auto& items = enumItems[t];
                        auto v = items.find(id);
                        if (v == items.end()) fail(pos, t->name + "에 '" + id + "'가 없습니다" + suggest(id, t->fieldNames));
                        return &v->second;
                    }
                }
                if (!m->foreign && modulePrelude(ns)) fail(pos, "'" + ns + "' 모듈을 쓰려면 파일 위에 import " + ns + "; 를 추가하세요");
                return nullptr;
            }
            auto s = it->second->syms.find(id);
            if (s == it->second->syms.end()) {
                if (it->second->builtin && it->second->name == "json" && id == "Value") return nullptr;
                std::vector<std::string> names;
                for (auto& [k, v] : it->second->syms) names.push_back(k);
                fail(pos, "'" + ns.substr(ns[0] == '@') + "'에 '" + id + "'가 없습니다" + suggest(id, names));
            }
            if (s->second.priv) fail(pos, "'" + id + "'는 private입니다");
            return &s->second;
        }
        auto it = m->syms.find(name);
        if (it != m->syms.end()) return &it->second;
        Sym* found = nullptr;
        Module* from = nullptr;
        for (auto* o : m->open) {
            auto s = o->syms.find(name);
            if (s == o->syms.end() || s->second.priv) continue;
            if (found && from != o)
                fail(pos, "'" + name + "'이(가) " + from->name + "와 " + o->name + " 양쪽에 있습니다. import \"" + o->name + "\" as 별칭; 을 쓰세요");
            found = &s->second;
            from = o;
        }
        return found;
    }

    Module* loadModule(const std::string& path, const std::string& name, Pos from) {
        std::string key = fs::weakly_canonical(path).string();
        if (modules.count(key)) return modules[key];
        std::ifstream in(path, std::ios::binary);
        if (!in || fs::is_directory(path)) fail(from, "파일을 열 수 없습니다: " + path);
        std::stringstream ss;
        ss << in.rdbuf();
        auto* m = modules[key] = new Module;
        m->path = path;
        m->name = name;
        load(m, ss.str(), path, false);
        return m;
    }
    void load(Module* m, const std::string& src, const std::string& label, bool prelude) {
        m->file = (int)gSources.names.size();
        gSources.names.push_back(label);
        gSources.texts.push_back(src);
        m->unit = parse(lex(src, m->file), prelude);
        for (auto& im : m->unit.imports) import(m, im);
        order.push_back(m);
    }
    void import(Module* m, Import& im) {
        std::string ext = fs::path(im.path).extension().string();
        bool header = im.angled || ext == ".h" || ext == ".hpp" || ext == ".hh" || ext == ".hxx";
        if (header) {
            m->foreign = true;
            std::string line;
            if (im.angled) line = "#include <" + im.path + ">";
            else {
                fs::path local = fs::path(m->path).parent_path() / im.path;
                line = fs::exists(local) ? "#include \"" + fs::absolute(local).string() + "\"" : "#include <" + im.path + ">";
            }
            if (!im.link.empty()) links.push_back(im.link);
            if (!ffi) {
                ffi = loadFFI(links, fs::path(m->path).parent_path().string());
                if (!ffi) fail(im.pos, std::string(platformName) == "windows" ? "Windows에서는 C/C++ 연동이 아직 안 됩니다" : "C/C++ 연동 플러그인(libddak_clang.so)을 불러올 수 없습니다");
            } else if (!im.link.empty()) loadFFI({im.link}, fs::path(m->path).parent_path().string());
            std::string err;
            if (std::find(foreignLines.begin(), foreignLines.end(), line) == foreignLines.end()) {
                if (!ffi->include(line, err)) fail(im.pos, "헤더를 읽을 수 없습니다: " + err);
                foreignLines.push_back(line);
            }
            return;
        }
        if (!im.quoted) {
            const std::string& name = im.path;
            const char* pre = modulePrelude(name);
            if (!pre && im.path == "fs") fail(im.pos, "파일 함수는 'os'에 있습니다. import os; 후 os.read(...)처럼 쓰세요");
            if (!pre) {
                std::string file = findModule(name, fs::path(m->path).parent_path().string());
                if (file.empty()) fail(im.pos, "'" + name + "'라는 모듈이 없습니다. 내 파일이라면 import \"" + name + "\"; 로 쓰고, 모듈로 쓰려면 ddak add로 추가하세요");
                Module* o = loadModule(file, name, im.pos);
                bind(m, im, name, o);
                return;
            }
            auto*& b = modules["<" + name + ">"];
            if (!b) {
                b = new Module;
                b->builtin = true;
                b->name = name;
                P->modules.push_back(name);
                load(b, pre, "<" + name + ">", true);
            }
            bind(m, im, name, b);
            return;
        }
        fs::path p = fs::path(m->path).parent_path() / im.path;
        if (p.extension() != ".ddak") p += ".ddak";
        Module* o = loadModule(p.string(), fs::path(im.path).filename().replace_extension().string(), im.pos);
        if (!im.names.empty()) bind(m, im, o->name, o);
        else if (im.alias.empty()) { if (o != m && std::find(m->open.begin(), m->open.end(), o) == m->open.end()) m->open.push_back(o); }
        else m->named[im.alias] = o;
    }

    void bind(Module* m, const Import& im, const std::string& name, Module* o) {
        if (im.names.empty()) { m->named[im.alias.empty() ? name : im.alias] = o; return; }
        m->named["@" + name] = o;
        for (auto& [n, as] : im.names) {
            if (n == "*") {
                if (o != m && std::find(m->open.begin(), m->open.end(), o) == m->open.end()) m->open.push_back(o);
                if (o->builtin && name == "json") m->picked["Value"] = "@json::Value";
                continue;
            }
            std::string to = "@" + name + "::" + n;
            if (auto it = m->picked.find(as); it != m->picked.end() && it->second != to) fail(im.pos, "'" + as + "'을(를) 두 번 가져왔습니다. 하나는 이름을 바꾸세요: import " + n + " as 이름@" + name + ";");
            m->picked[as] = to;
        }
    }
    void define(Module* m, const std::string& n, Sym s, Pos pos) {
        auto it = m->syms.find(n);
        if (it != m->syms.end()) {
            if (s.f && it->second.f) { overloadWith(it->second.f, s.f, pos); return; }
            fail(pos, "'" + n + "'이(가) 이미 정의되어 있습니다");
        }
        m->syms[n] = s;
    }
    void overloadWith(FuncSym*& head, FuncSym* f, Pos pos) {
        if (!head) { head = f; return; }
        for (FuncSym* o = head; o; o = o->next) {
            if (o->params != f->params) continue;
            if (o->self && o->d->isConst != f->d->isConst) {  // T& f() and const T& f() const: constness does not matter here
                if (f->d->isConst) return;
                f->next = o->next;
                if (head == o) head = f;
                else for (FuncSym* q = head; q; q = q->next) if (q->next == o) { q->next = f; break; }
                return;
            }
            fail(pos, "'" + f->d->name + "'이(가) 같은 인자로 이미 정의되어 있습니다");
        }
        if (!f->native.empty()) fail(pos, "'" + f->d->name + "'이(가) 이미 정의되어 있습니다");
        FuncSym** p = &head;
        while (*p) p = &(*p)->next;
        *p = f;
    }
    FuncSym* signature(FuncDecl* d, Module* m, Type* self) {
        auto* f = new FuncSym;
        f->d = d; f->m = m; f->self = self;
        f->ret = resolve(d->ret.get(), m);
        symOf[d] = f;
        f->retRef = d->ret->ref && f->ret->k != K::Stream;
        if (f->retRef && (f->ret->k == K::Void || d->memo)) fail(d->ret->pos, "여기에는 참조를 쓸 수 없습니다");
        for (auto& p : d->params) {
            Type* t = value(p.type.get(), m, true);
            f->params.push_back(t);
            f->ref.push_back(!p.type->ref || t->k == K::Stream ? 0 : p.type->isConst ? 'c' : '&');
            if (p.def && f->ref.back() == '&') fail(p.pos, "참조(&) 인자에는 기본값을 줄 수 없습니다");
        }
        if (d->name.rfind("operator", 0) == 0) checkOperator(f, self);
        if (d->memo) {
            if (self) fail(d->pos, "memo는 일반 함수에만 붙일 수 있습니다");
            if (f->ret->k == K::Void) fail(d->pos, "memo 함수는 값을 반환해야 합니다");
            for (size_t i = 0; i < f->params.size(); i++)
                if ((!numeric(f->params[i]) && f->params[i]->k != K::String) || f->ref[i] == '&')
                    fail(d->params[i].pos, "memo 함수의 매개변수는 숫자와 string만 됩니다");
        }
        if (d->body) {
            auto* fn = new Function;
            fn->name = self ? self->name + "." + d->name : d->name;
            fn->memo = d->memo;
            if (self) fn->refs = "s";
            for (char c : f->ref) fn->refs += c ? c : 'v';
            f->index = (int)P->funcs.size();
            P->funcs.push_back(fn);
        }
        return f;
    }
    void checkOperator(FuncSym* f, Type* self) {
        std::string o = f->d->name.substr(8);
        size_t n = f->params.size() + (self ? 1 : 0);
        if (o == "()") return;
        bool user = self;
        for (auto* t : f->params) user |= t->k == K::Struct || t->k == K::Enum;
        if (f->d->params.size() && isNd(f->params[0])) return;  // element by element, with arrays as results
        if (!user) fail(f->d->pos, "연산자는 struct나 enum에만 만들 수 있습니다");
        static const std::set<std::string> one = {"!", "~", "++", "--"}, both = {"+", "-", "*", "&"};
        size_t want = one.count(o) ? 1 : 2;
        if ((o == "++" || o == "--") && n == 2 && f->params.back() == tInt) return;  // postfix
        if (n != want && !(both.count(o) && n == 1)) fail(f->d->pos, "operator" + o + "의 인자 개수가 맞지 않습니다");
        // The runtime calls these when sorting, searching and comparing.
        if ((o == "<" || o == "==") && f->ret->k != K::Bool) fail(f->d->pos, "operator" + o + "은(는) bool을 반환해야 합니다");
        if (o == "<" || o == "==") for (char c : f->ref) if (c == '&') fail(f->d->pos, "operator" + o + "의 인자는 const T& 로 받으세요");
    }
    int64_t constant(ExprP e, Module* m, const std::map<std::string, Sym>& own) {
        auto sub = [&](int i) { return constant(e->a[i], m, own); };
        if (e->kind == Ex::Int) return literal(e).second;
        if (e->kind == Ex::Char) return (int8_t)e->text[0];
        if (e->kind == Ex::Name) {
            auto it = own.find(e->text);
            if (it != own.end()) return it->second.val;
            Sym* s = lookup(e->text, m, e->pos);
            if (s && s->isVal) return s->val;
        }
        if (e->kind == Ex::Unary && e->text == "-") return -sub(0);
        if (e->kind == Ex::Unary && e->text == "~") return ~sub(0);
        if (e->kind == Ex::Binary) {
            int64_t a = sub(0), b = sub(1);
            const std::string& o = e->text;
            if (o == "+") return a + b;
            if (o == "-") return a - b;
            if (o == "*") return a * b;
            if (o == "|") return a | b;
            if (o == "&") return a & b;
            if (o == "<<") return (int64_t)((uint64_t)a << (b & 63));
        }
        fail(e->pos, "enum의 값은 정수 상수여야 합니다");
    }
    void declareEnum(Module* m, EnumDecl& d) {
        Type* t = prim(K::Enum);
        t->name = d.name;
        t->uns = !d.scoped;
        Sym s;
        s.en = t; s.priv = d.isPrivate;
        define(m, d.name, s, d.pos);
        auto& items = enumItems[t];
        int64_t next = 0;
        for (auto& it : d.items) {
            if (it.def) next = constant(it.def, m, items);
            if (next != (int32_t)next) fail(it.pos, "enum 값이 int 범위를 벗어났습니다");
            if (items.count(it.name)) fail(it.pos, "'" + it.name + "'이(가) 두 번 선언되었습니다");
            Sym v;
            v.en = t; v.isVal = true; v.val = next++; v.priv = d.isPrivate;
            items[it.name] = v;
            t->fieldNames.push_back(it.name);
            t->values.push_back(v.val);
            if (!d.scoped) define(m, it.name, v, it.pos);
        }
    }
    void declare() {
        for (auto* m : order) for (auto& a : m->unit.aliases) {
            auto it = m->syms.find(a.name);
            if (it != m->syms.end() && it->second.alias && spell(it->second.alias->type.get()) == spell(a.type.get())) continue;  // written again in another function
            Sym s;
            s.alias = &a; s.m = m; s.priv = a.isPrivate;
            define(m, a.name, s, a.pos);
        }
        for (auto* m : order) for (auto& s : m->unit.structs) {
            auto* y = new StructSym;
            y->d = s.get(); y->m = m;
            y->t = new Type;
            y->t->k = s->isNative ? K::Native : K::Struct;
            y->t->name = m->builtin ? m->name + "::" + s->name : s->name;
            add(y->t);
            structOf[y->t] = y;
            define(m, s->name, {nullptr, y, nullptr, s->isPrivate}, s->pos);
        }
        for (auto* m : order) for (auto& e : m->unit.enums) declareEnum(m, e);
        // Which structs can be compared must be known before types like set<P> are used; -2 stands for "index still unknown".
        for (auto* m : order) {
            for (auto& s : m->unit.structs) for (auto& d : s->methods) if (d->name == "operator<") m->syms[s->name].s->t->lessFn = -2;
            for (auto& d : m->unit.funcs) if (d->name == "operator<" && d->params.size() == 2) resolve(d->params[0].type.get(), m)->lessFn = -2;
        }
        for (auto* m : order) for (auto& a : m->unit.aliases) resolve(a.type.get(), m);
        for (auto* m : order) for (auto& s : m->unit.structs) {
            auto* y = m->syms[s->name].s;
            if (!s->base.empty()) y->base = m->syms[s->base].s;
            for (auto& f : s->fields) {
                Type* t = value(f.type.get(), m);
                if (s->isNative) { y->props[f.name] = t; continue; }
                if (std::find(y->t->fieldNames.begin(), y->t->fieldNames.end(), f.name) != y->t->fieldNames.end())
                    fail(f.pos, "멤버 '" + f.name + "'이(가) 두 번 선언되었습니다");
                y->t->fields.push_back(t);
                y->t->fieldNames.push_back(f.name);
            }
            for (auto& d : s->methods) {
                auto* f = signature(d.get(), m, y->t);
                if (!d->body) f->native = m->name + "::" + s->name + "." + d->name;
                overloadWith(d->isCtor ? y->ctors : y->methods[d->name], f, d->pos);
                if (d->isCtor && f->params.size() == 1 && f->params[0] == y->t) fail(d->pos, "복사 생성자는 필요 없습니다. struct는 값으로 복사됩니다");
                if (d->name == "operator()" && d->params.size() == 2 && f->ret->k == K::Bool && f->ref[0] != '&' && f->ref[1] != '&') y->t->callFn = f->index;
                if (d->name == "operator<" && f->params[0] == y->t) y->t->lessFn = f->index;
                if (d->name == "operator==" && f->params[0] == y->t) y->t->eqFn = f->index;
            }
        }
        for (auto* m : order) for (auto& s : m->unit.structs) {
            std::set<Type*> path;
            checkRecursive(m->syms[s->name].s->t, path, s->pos);
        }
        for (auto* m : order) {
            for (auto& d : m->unit.funcs) {
                auto* f = signature(d.get(), m, nullptr);
                if (!d->body) f->native = m->name + "::" + d->name;
                if (d->name == "main" && f->retRef) fail(d->pos, "main은 int를 반환해야 합니다");
                if (f->params.size() == 2 && f->params[0] == f->params[1] && f->params[0]->k == K::Struct) {
                    if (d->name == "operator<") f->params[0]->lessFn = f->index;
                    if (d->name == "operator==") f->params[0]->eqFn = f->index;
                }
                define(m, d->name, {f, nullptr, nullptr, d->isPrivate}, d->pos);
            }
            for (auto& [st, priv] : m->unit.globals) {
                if (st->kind != St::Var) fail(st->pos, "전역에서는 쓸 수 없는 선언입니다");
                auto* g = new GlobalSym{st.get(), m};
                g->index = P->nglobals++;
                g->isConst = st->type->isConst;
                if (st->type->ref) fail(st->pos, "전역 참조는 쓸 수 없습니다");
                if (st->type->name != "auto") g->t = value(st->type.get(), m);
                define(m, st->name, {nullptr, nullptr, g, priv}, st->pos);
            }
        }
        for (auto* m : order) for (auto& im : m->unit.imports) for (auto& [n, as] : im.names) {
            if (n == "*") continue;
            const std::string& to = m->picked[as];
            if (m->syms.count(as)) fail(im.pos, "'" + as + "'이(가) 이 파일에도 있습니다. 이름을 바꿔 가져오세요: import " + n + " as 이름@" + im.path + ";");
            if (im.path != "math" || !sharedMath(n)) lookup(to, m, im.pos);
        }
        for (auto* t : P->types) if (t->lessFn == -2) t->lessFn = -1;
        declared = true;
        for (auto* t : P->types) if (t->order == 2) checkCmp(t->cmpT);
    }
    bool declared = false;
    void checkCmp(Type* t) {
        if (declared && t->callFn < 0)
            fail(structOf[t]->d->pos, t->name + "의 비교 함수는 bool operator()(const T& a, const T& b) const 형태여야 합니다");
    }
    void checkRecursive(Type* t, std::set<Type*>& path, Pos pos) {
        if (t->k != K::Struct) return;
        if (!path.insert(t).second) fail(pos, "struct가 자기 자신을 값으로 포함합니다. " + t->name + "* 포인터를 쓰세요");
        for (auto* f : t->fields) checkRecursive(f, path, pos);
        path.erase(t);
    }

    // ---------- emit ----------
    int emit(Op op, int a = 0, int b = 0, int c = 0, int64_t imm = 0) {
        Instr i;
        i.op = op; i.a = a; i.b = b; i.c = c; i.imm = imm; i.line = at.line; i.file = at.file;
        F->f->code.push_back(i);
        return (int)F->f->code.size() - 1;
    }
    int here() { return (int)F->f->code.size(); }
    void patch(int i) { F->f->code[i].imm = here(); }
    void emitNat(int base, int n, int id) {
        if (F->tryErr < 0) { emit(OP_CALLNAT, base, n, 0, id); return; }
        emit(OP_TRYNAT, base, n, F->tryErr, id);
        F->tryJumps.push_back(emit(OP_JNZ, F->tryErr));
    }
    int alloc() { int r = F->top++; F->f->nregs = std::max(F->f->nregs, F->top + 2); return r; }
    int str(const std::string& s) {
        auto it = strIdx.find(s);
        if (it != strIdx.end()) return it->second;
        P->strs.push_back(s);
        return strIdx[s] = (int)P->strs.size() - 1;
    }
    int nat(const std::string& s) {
        auto it = natIdx.find(s);
        if (it != natIdx.end()) return it->second;
        P->natives.push_back(s);
        return natIdx[s] = (int)P->natives.size() - 1;
    }
    void mov(int d, int s) { if (d != s) emit(OP_MOV, d, s); }
    int dstOr(int d) { return d >= 0 ? d : alloc(); }

    void pushScope() { F->scopes.push_back(F->locals.size()); }
    void popScope() { while (F->locals.size() > F->scopes.back()) F->locals.pop_back(); F->scopes.pop_back(); }
    Local* declareLocal(const std::string& n, Type* t, int r, Pos pos) {
        for (size_t i = F->scopes.back(); i < F->locals.size(); i++)
            if (F->locals[i].name == n && !n.empty()) fail(pos, "'" + n + "'이(가) 이미 선언되어 있습니다");
        F->locals.push_back({n, t, r});
        return &F->locals.back();
    }
    // The value already sits in register r; box it when a [&] lambda captures the name.
    Local* bindValue(const std::string& n, Type* t, int r, Pos pos) {
        Local* l = declareLocal(n, t, r, pos);
        if (F->boxed.count(n)) { emit(OP_BOX, r, r); l->mem = true; }
        return l;
    }
    Local* findLocal(const std::string& n) {
        for (size_t i = F->locals.size(); i--;) if (F->locals[i].name == n) return &F->locals[i];
        return nullptr;
    }

    // ---------- conversions ----------
    bool fallible(Type* t) { return t->k == K::Struct && t->fields.size() == 2 && t->fields[1] == tError && t->name.rfind("pair<", 0) == 0; }
    [[noreturn]] void mismatch(Type* from, Type* to, Pos pos) {
        std::string h;
        if (to->k == K::String && numeric(from)) h = ". to_string(...)을 쓰세요";
        else if (num(to) && from->k == K::String) h = to->k == K::Double ? ". stod(...)을 쓰세요" : to->k == K::Int && to->bits == 64 ? ". stoll(...)을 쓰세요" : ". stoi(...)을 쓰세요";
        if (to->k == K::Enum || (from->k == K::Enum && num(to))) h = ". " + to->str() + "(...)로 직접 바꾸세요";
        if (big(to) && from->k == K::String) h = ". bigint(...)로 직접 바꾸세요";
        if (big(to) && from->k == K::Double) h = ". 소수점 아래를 버리려면 bigint(...)로 직접 바꾸세요. pow는 pow(bigint(10), 20)처럼 쓰면 됩니다";
        if (isNumber(to) && (from->k == K::String || big(from))) h = ". number(...)로 직접 바꾸세요";
        if (big(to) && isNumber(from)) h = ". bigint(...)로 직접 바꾸세요";
        if (big(from) && num(to)) h = ". (" + to->str() + ")x 처럼 직접 바꾸세요";
        if (fallible(from)) h = ". auto [값, err] = ... 로 받으세요";
        fail(pos, from->str() + "을(를) " + to->str() + "(으)로 바꿀 수 없습니다" + h);
    }
    bool derives(Type* from, Type* to) {
        for (auto* s = structOf.count(from) ? structOf[from] : nullptr; s; s = s->base) if (s->t == to) return true;
        return false;
    }
    Val convert(Val v, Type* to, Pos pos, int dst = -1) {
        Type* f = v.t;
        if (f == to) return v;
        if (f->k == K::Void) fail(pos, "이 식은 값이 없습니다 (void)");
        if (fallible(to)) {  // return value;  return err;
            Val x = f == tError ? v : own(convert(v, to->fields[0], pos));
            int d = alloc(), e = alloc();
            if (f == tError) { emit(OP_DEFAULT, d, 0, 0, to->fields[0]->id); mov(e, x.r); }
            else { mov(d, x.r); emit(OP_CONSTI, e); }
            int r = dstOr(dst);
            emit(OP_NEWSTRUCT, r, d, 2, to->id);
            return {to, r, true};
        }
        if (num(f) && num(to) && to->k != K::Enum) {
            if (to->k == K::Double) {
                if (f->k == K::Double && to->bits != 32) return {to, v.r, v.owned};
                int r = dstOr(dst);
                if (f->k != K::Double) emit(f->k == K::ULong ? OP_U2F : OP_I2F, r, v.r);
                if (to->bits == 32) emit(OP_F32, r, f->k == K::Double ? v.r : r);
                return {to, r, true};
            }
            if (to->k == K::Bool) {
                int r = dstOr(dst), z = alloc();
                emit(OP_CONSTI, z);
                emit(f->k == K::Double ? OP_NEF : OP_NEI, r, v.r, z);
                return {to, r, true};
            }
            int s = v.r;
            if (f->k == K::Double) {
                int r = dstOr(dst), w = to->wrap();
                emit(OP_F2I, r, s, 0, to->k == K::ULong ? 2 : !w || w == 32 ? 0 : 1);
                s = r;
                if (w && w != -32) emit(OP_WRAP, r, r, 0, w);
            } else if (!fits(f, to)) { int r = dstOr(dst); emit(OP_WRAP, r, s, 0, to->wrap()); s = r; }
            return {to, s, v.owned};
        }
        if (isNumber(to) && num(f)) return callNat(f->k == K::Double ? "num.fromd" : f->k == K::ULong ? "num.fromu" : "num.from", {v.r}, tNum);
        if (isNumber(f) && num(to) && to->k != K::Enum) {  // like double to int: the fraction is dropped
            at = pos;
            if (to->k == K::Bool) return callNat("num.bool", {v.r}, tBool);
            if (to->k == K::Double) return convert(callNat("num.tod", {v.r}, tDouble), to, pos);
            return callNat("num.toi", {v.r, constI(to->id, tInt, -1).r}, to);
        }
        if (big(to) && integral(f)) return callNat(f->k == K::ULong ? "big.fromu" : "big.from", {v.r}, tBig);
        if (f->k == K::Null && (to->k == K::Pointer || to->k == K::Func || to->k == K::Native || to->k == K::Error || (to->k == K::Foreign && to->name.back() == '*')))
            return {to, v.r, true};
        if (isPy(to) || isPy(f)) {
            if (isPy(to) && f->k == K::Func) fail(pos, "람다는 파이썬으로 넘길 수 없습니다. python.eval(\"lambda x: x * 2\")처럼 파이썬 함수를 만드세요");
            if (isPy(to) ? !pyable(f, false) : !pyable(to, true)) mismatch(f, to, pos);
            Pos save = std::exchange(at, pos);
            Val o = callNat(isPy(to) ? "python::__of" : "python::__to", {v.r, constI((isPy(to) ? f : to)->id, tInt, -1).r}, to);
            at = save;
            return o;
        }
        if (to->k == K::Json) {
            if (f->k == K::Null || (f->k != K::Pointer && f->k != K::Error && f->k != K::Stream && f->k != K::Func && f->k != K::Native && f->k != K::Foreign && f->k != K::Channel)) {
                int r = dstOr(dst);
                emit(OP_T2JSON, r, v.r, 0, f->id);
                return {to, r, true};
            }
        }
        if (f->k == K::Json && (numeric(to) || to->isObj())) {
            if (F->tryErr >= 0) return callNat("json.to", {v.r, constI(to->id, tInt, -1).r}, to);  // so that err can receive it
            int r = dstOr(dst);
            emit(OP_JSON2T, r, v.r, 0, to->id);
            return {to, r, true};
        }
        if (f->k == K::Native && derives(f, to)) return {to, v.r, v.owned};
        if (isNd(to) && toNd(f)) return ndFrom(v, to, pos);
        if (isNd(f) && fromNd(to)) return ndTo(v, to, pos);
        if (to == tIStream && f->k == K::Bool) return constI(0, tIStream, dst);  // return is >> x;
        if (to->k == K::Struct && structOf.count(to)) {  // implicit constructor
            ExprP x = done(v, pos);
            if (FuncSym* c = f->k == K::Foreign ? nullptr : implicitCtor(x, f, to)) return construct1(to, c, {x}, pos);
        }
        if (to->k == K::Func && f->k == K::Struct && f->callFn >= 0) return functor(v, to, pos);
        if (f->k == K::Foreign) {
            std::string e = to->k == K::String ? "std::string($0)" : "static_cast<" + cppType(to, pos) + ">($0)";
            return convert(foreign(e, {{v}}, pos), to, pos);
        }
        if (to->k == K::Foreign) return foreignMake(to, {{v}}, pos);
        mismatch(f, to, pos);
    }
    Val own(Val v, int dst = -1) {
        if (!v.t->isObj() || v.owned) return v;
        int r = dstOr(dst);
        emit(OP_COPY, r, v.r, 0, v.t->id);
        return {v.t, r, true};
    }
    // Evaluate e as an owned value of type t into register dst.
    void into(ExprP e, Type* t, int dst) {
        Val v = expr(e, t, dst);
        v = own(convert(v, t, e->pos, dst), dst);
        mov(dst, v.r);
    }
    Val shared(ExprP e, Type* t) { return convert(expr(e, t), t, e->pos); }
    int cond(ExprP e) {
        return truth(expr(e, tBool), e->pos);
    }
    int truth(Val v, Pos pos) {
        if (v.t->k == K::Json || isNd(v.t) || isPy(v.t)) v = convert(v, tBool, pos);
        if (v.t->k == K::Foreign && v.t->name.back() != '*') return foreign("static_cast<bool>($0)", {{v}}, pos).r;
        if (v.t->k == K::Double) v = convert(v, tBool, pos);
        if (big(v.t)) return callNat("big.bool", {v.r}, tBool).r;
        if (isNumber(v.t)) return callNat("num.bool", {v.r}, tBool).r;
        if (v.t == tIStream) { int r = alloc(); emit(OP_EOFCHK, r); return r; }
        if (num(v.t) || v.t->k == K::Pointer || v.t->k == K::Error || v.t->k == K::Func || v.t->k == K::Native || v.t->k == K::Foreign) return v.r;
        fail(pos, "조건에는 bool이나 숫자, 포인터가 와야 하는데 " + v.t->str() + "입니다");
    }

    // ---------- C/C++ interop ----------
    struct FArg {
        Val v{};
        std::string text;     // literal spelled directly in the C++ code
        bool lvalue = false;  // v.r holds a Slot*
        bool addr = false;    // &x
    };
    std::string cppType(Type* t, Pos pos) {
        switch (t->k) {
            case K::Int: return t->bits == 64 ? plainLong ? "long" : "long long" : t->str();
            case K::Number: fail(pos, "number는 C/C++로 넘길 수 없습니다. (double)x 나 (long long)x로 바꿔서 넘기세요");
            case K::BigInt: fail(pos, "bigint는 C/C++로 넘길 수 없습니다. (long long)x 나 to_string(x)로 바꿔서 넘기세요");
            case K::ULong: return plainLong ? "unsigned long" : "unsigned long long";
            case K::Enum: if (t->uns) return "int"; fail(pos, t->str() + "은(는) int(...)로 바꿔서 넘기세요");
            case K::Double: return t->str();
            case K::Bool: return "bool";
            case K::Char: return t->str();
            case K::String: return "std::string";
            case K::Void: return "void";
            case K::Foreign: return t->name;
            case K::Vector: if (!t->name.empty()) fail(pos, t->str() + "은(는) C/C++로 넘길 수 없습니다"); return "std::vector<" + cppType(t->elem, pos) + ">";
            case K::Func: {
                std::string s = "std::function<" + cppType(t->elem, pos) + "(";
                for (size_t i = 0; i < t->fields.size(); i++) s += (i ? ", " : "") + cppType(t->fields[i], pos);
                return s + ")>";
            }
            default: fail(pos, t->str() + "은(는) C/C++로 넘길 수 없습니다");
        }
    }
    static std::string quote(const std::string& s) {
        std::string o = "\"";
        char b[8];
        for (unsigned char c : s) { snprintf(b, sizeof b, "\\%03o", c); o += (isalnum(c) || c == ' ') ? std::string(1, c) : b; }
        return o + "\"";
    }
    static std::string subst(const std::string& t, const std::function<std::string(int)>& f) {
        std::string o;
        for (size_t i = 0; i < t.size(); i++) {
            if (t[i] == '$') { int n = 0; while (i + 1 < t.size() && isdigit(t[i + 1])) n = n * 10 + (t[++i] - '0'); o += f(n); }
            else o += t[i];
        }
        return o;
    }
    // tmpl is C++ code with $0, $1 ... standing for the arguments
    Val foreign(const std::string& tmpl, std::vector<FArg> args, Pos pos, Type* force = nullptr) {
        Pos save = at;
        at = pos;
        FType ft;
        std::string err, firstErr;
        bool ok = false, cstr = false;
        bool anyStr = false, any64 = false;
        for (auto& a : args) if (a.text.empty()) {
            anyStr |= a.v.t->k == K::String;
            any64 |= a.v.t->k == K::ULong || (a.v.t->k == K::Int && a.v.t->bits == 64);
        }
        // C APIs differ in const char* or std::string and in long or long long, so try the combinations.
        for (int attempt = 0; attempt < 4 && !ok; attempt++) {
            cstr = attempt & 1;
            plainLong = attempt & 2;
            if ((cstr && !anyStr) || (plainLong && !any64)) continue;
            std::string probe = subst(tmpl, [&](int i) {
                auto& a = args[i];
                if (!a.text.empty()) return a.text;
                std::string s = (a.lvalue || a.v.t->k == K::Foreign ? "ddak_lv<" : "ddak_rv<") + cppType(a.v.t, pos) + ">()";
                if (a.addr) s = "&" + s;
                if (cstr && a.v.t->k == K::String && !a.addr) s += ".c_str()";
                return s;
            });
            auto it = probeMemo.find(probe);
            if (it != probeMemo.end()) { ft = it->second; ok = true; }
            else if (ffi->probe(probe, ft, err)) { probeMemo[probe] = ft; ok = true; }
            if (attempt == 0) firstErr = err;
        }
        struct Reset { bool& b; ~Reset() { b = false; } } reset{plainLong};
        if (!ok) fail(pos, "C/C++ 식이 맞지 않습니다: " + firstErr);
        Type* rt = force ? force : foreignType(ft);
        std::string pre, post;
        std::string body = subst(tmpl, [&](int i) {
            auto& a = args[i];
            if (!a.text.empty()) return a.text;
            std::string n = "a" + std::to_string(i);
            return (a.addr ? "&" : "") + n + (cstr && a.v.t->k == K::String && !a.addr ? ".c_str()" : "");
        });
        // C++ objects may keep pointers into a string argument (std::smatch does), so the string has to
        // live as long as the object it was passed along with.
        std::vector<std::string> kept, objs;
        for (size_t i = 0; i < args.size(); i++) if (args[i].text.empty() && args[i].v.t->k == K::Foreign && args[i].v.t->name.back() != '*') objs.push_back(std::to_string(i));
        for (size_t i = 0; i < args.size(); i++) {
            auto& a = args[i];
            if (!a.text.empty()) continue;
            std::string n = std::to_string(i), ct = cppType(a.v.t, pos);
            if (a.lvalue && a.v.t->k == K::String && !objs.empty()) {
                pre += "  DSlot* p" + n + " = (DSlot*)s[" + n + "].p; std::string& a" + n + " = *new (ddak_object(sizeof(std::string), [](void* p) { ((std::string*)p)->~basic_string(); })) std::string(ddak_from<std::string>(*p" + n + "));\n";
                post += "  ddak_back(*p" + n + ", a" + n + ");\n";
                kept.push_back(n);
            } else if (a.lvalue) {
                pre += "  DSlot* p" + n + " = (DSlot*)s[" + n + "].p; decltype(auto) a" + n + " = ddak_from<" + ct + ">(*p" + n + ");\n";
                post += "  ddak_back(*p" + n + ", a" + n + ");\n";
            } else pre += "  decltype(auto) a" + n + " = ddak_from<" + ct + ">(s[" + n + "]);\n";
        }
        if (!kept.empty()) for (auto& o : objs) {
            post += "  { void* k[] = {";
            for (auto& k : kept) post += "&a" + k + ", ";
            post += "nullptr}; ddak_keep((void*)&a" + o + ", k, " + std::to_string(kept.size()) + "); }\n";
        }
        std::string code = "(void*, DSlot* s) { try {\n" + pre + (rt->k == K::Void ? "  " + body + ";\n" : "  ddak_ret(s[0], " + body + ");\n") + post + "} catch (std::exception& e) { ddak_exception(e.what()); } catch (...) { ddak_exception(\"알 수 없는 예외\"); } }\n";
        auto it = ffiMemo.find(code);
        int id;
        if (it != ffiMemo.end()) id = it->second;
        else {
            id = ffiMemo[code] = ffiCount++;
            P->ffiSource += "extern \"C\" void ddak_ffi_" + std::to_string(id) + code;
        }
        int base = alloc();
        F->top = base;
        for (auto& a : args) { int r = alloc(); if (a.text.empty()) mov(r, a.v.r); }
        F->top = base;
        alloc();
        emitNat(base, (int)args.size(), nat("ffi:" + std::to_string(id)));
        at = save;
        return {rt, base, true};
    }
    FArg foreignArg(ExprP e) {
        FArg a;
        if (e->kind == Ex::Str) { a.text = quote(e->text); return a; }
        if (e->kind == Ex::Int) { a.text = e->text; return a; }
        if (e->kind == Ex::Null) { a.text = "nullptr"; return a; }
        bool addr = e->kind == Ex::Unary && e->text == "&";
        ExprP x = addr ? e->a[0] : e;
        if (x->kind == Ex::Name || addr) {
            bool isVar = findLocal(x->text) || addr;
            if (isVar && (addr || !constRoot(x))) {
                LVal l = lval(x);
                if (l.k == LVal::Reg || l.k == LVal::Mem) {
                    a.v = {l.t, addressOf(l, x->pos), false};
                    a.lvalue = true;
                    a.addr = addr;
                    return a;
                }
            }
            if (addr) fail(e->pos, "주소를 넘길 수 없는 식입니다");
        }
        a.v = expr(e);
        if (a.v.t->k == K::Void) fail(e->pos, "이 식은 값이 없습니다 (void)");
        if (a.v.t->k == K::Json || a.v.t->k == K::Null || a.v.t->k == K::Stream) fail(e->pos, a.v.t->str() + "은(는) C/C++로 넘길 수 없습니다");
        return a;
    }
    std::string foreignList(const std::vector<ExprP>& es, size_t from, std::vector<FArg>& args) {
        std::string s;
        for (size_t i = from; i < es.size(); i++) {
            args.push_back(foreignArg(es[i]));
            s += (i > from ? ", $" : "$") + std::to_string(args.size() - 1);
        }
        return s;
    }
    Val foreignMake(Type* t, std::vector<FArg> args, Pos pos) {
        std::string s;
        for (size_t i = 0; i < args.size(); i++) s += (i ? ", $" : "$") + std::to_string(i);
        if (t->name.back() == '*') return foreign("static_cast<" + t->name + ">(" + s + ")", args, pos, t);
        return foreign(t->name + "(" + s + ")", args, pos, t);
    }

    // ---------- lvalues ----------
    bool constRoot(ExprP e) {
        if (!constName(e)) return false;
        for (; e->kind == Ex::Member || e->kind == Ex::Index; e = e->a[0]) if (isPy(typeOf(e->a[0], nullptr))) return false;  // the object itself is not const
        return true;
    }
    bool constName(ExprP e) {
        while (true) {
            if (e->kind == Ex::Name) {
                if (Local* l = findLocal(e->text)) return l->isConst;
                if (F->self && !fieldOfSelf(e->text).empty()) return false;
                Sym* s = lookup(e->text, F->m, e->pos);
                return s && s->g && s->g->isConst;
            }
            if (e->kind == Ex::Member && !e->arrow) { e = e->a[0]; continue; }
            if (e->kind == Ex::Index) { e = e->a[0]; continue; }
            if (elementCall(e)) { e = e->a[0]->a[0]; continue; }
            return false;
        }
    }
    // v.back(), q.front(), s.top(), v.at(i): these name an element, so they can be assigned to
    static bool elementCall(ExprP e) {
        if (e->kind != Ex::Call || e->a[0]->kind != Ex::Member || e->a[0]->arrow) return false;
        const std::string& n = e->a[0]->text;
        return (e->a.size() == 1 && (n == "back" || n == "front" || n == "top")) || (e->a.size() == 2 && n == "at");
    }
    [[noreturn]] void constError(ExprP e) {
        ExprP r = e;
        while (r->kind == Ex::Member || r->kind == Ex::Index || elementCall(r)) r = r->kind == Ex::Call ? r->a[0]->a[0] : r->a[0];
        Local* l = findLocal(r->text);
        if (l && l->captured) fail(e->pos, "[=]로 캡처한 '" + r->text + "'은(는) 바꿀 수 없습니다. [&]를 쓰세요");
        fail(e->pos, "const인 '" + r->text + "'은(는) 바꿀 수 없습니다");
    }
    std::string fieldOfSelf(const std::string& n) {
        if (!F->self || F->self->t->k != K::Struct) return "";
        auto& v = F->self->t->fieldNames;
        return std::find(v.begin(), v.end(), n) != v.end() ? n : "";
    }
    int selfReg() {
        Local* l = findLocal("this");
        if (!l) fail(at, "여기에서는 this를 쓸 수 없습니다");
        if (!l->mem) return l->r;
        int r = alloc();
        emit(OP_LOAD, r, l->r);
        return r;
    }
    int fieldIndex(Type* t, const std::string& n, Pos pos) {
        for (size_t i = 0; i < t->fieldNames.size(); i++) if (t->fieldNames[i] == n) return (int)i;
        fail(pos, t->name + "에 '" + n + "' 멤버가 없습니다" + suggest(n, t->fieldNames));
    }
    Type* propType(Type* t, const std::string& n, std::string& owner) {
        for (auto* s = structOf[t]; s; s = s->base) {
            auto it = s->props.find(n);
            if (it != s->props.end()) { owner = s->t->name; return it->second; }
        }
        return nullptr;
    }
    LVal lval(ExprP e) {
        at = e->pos;
        LVal l;
        switch (e->kind) {
            case Ex::Name: {
                if (Local* v = findLocal(e->text)) { l.k = v->mem ? LVal::Mem : LVal::Reg; l.r = v->r; l.t = v->t; return l; }
                if (!fieldOfSelf(e->text).empty()) {
                    int i = fieldIndex(F->self->t, e->text, e->pos), s = selfReg();
                    l.k = LVal::Mem; l.r = alloc(); l.t = F->self->t->fields[i];
                    emit(OP_FIELDADDR, l.r, s, 0, i);
                    return l;
                }
                Sym* s = lookup(e->text, F->m, e->pos);
                if (s && s->g) {
                    if (!s->g->ready) fail(e->pos, "전역 변수 '" + e->text + "'이(가) 초기화되기 전에 사용되었습니다");
                    l.k = LVal::Mem; l.r = alloc(); l.t = s->g->t;
                    emit(OP_GLOBAL, l.r, 0, 0, s->g->index);
                    return l;
                }
                if (s) fail(e->pos, "'" + e->text + "'은(는) 변수가 아닙니다");
                unknownName(e);
            }
            case Ex::Member: {
                Val b = expr(e->a[0]);
                at = e->pos;
                Type* t = b.t->k == K::Pointer ? b.t->elem : b.t;
                checkArrow(e, b.t);
                if (isPy(t)) { l.k = LVal::PyAttr; l.r = b.r; l.t = t; l.idx = strReg(e->text); return l; }
                if (t->k == K::Native) {
                    std::string owner;
                    Type* p = propType(t, e->text, owner);
                    if (!p) fail(e->pos, t->name + "에 '" + e->text + "' 속성이 없습니다");
                    emit(OP_NULLCHK, b.r);
                    l.k = LVal::Prop; l.r = b.r; l.t = p; l.prop = owner + "." + e->text;
                    return l;
                }
                if (t->k != K::Struct) fail(e->pos, t->str() + "에는 바꿀 수 있는 멤버가 없습니다");
                int i = fieldIndex(t, e->text, e->pos);
                l.k = LVal::Mem; l.r = alloc(); l.t = t->fields[i];
                emit(OP_FIELDADDR, l.r, b.r, 0, i);
                return l;
            }
            case Ex::Index: {
                Val b = expr(e->a[0]);
                if (b.t->k == K::Struct) {
                    Val v = tryOperator("[]", {e->a[0], e->a[1]}, {b, {}}, e->pos);
                    if (v.t && v.ref >= 0) return refTo(v);
                    fail(e->pos, b.t->str() + (v.t ? "의 operator[]가 참조(T&)를 반환해야 값을 넣을 수 있습니다" : "에는 operator[]가 없습니다"));
                }
                if (isPy(b.t)) { l.k = LVal::PyItem; l.r = b.r; l.t = b.t; l.idx = pyKey(e->a[1], b.t).r; return l; }
                if (b.t->k == K::Json) {
                    Val k = expr(e->a[1]);
                    l.k = LVal::JsonIdx; l.r = b.r; l.t = tJson; l.intKey = integral(k.t); l.idx = k.r;
                    if (!l.intKey && k.t->k != K::String) fail(e->a[1]->pos, "json의 키는 string이나 int여야 합니다");
                    return l;
                }
                if (b.t->k == K::Map) {
                    int k = shared(e->a[1], b.t->key).r;
                    at = e->pos;
                    l.k = LVal::Mem; l.r = alloc(); l.t = b.t->elem;
                    emit(OP_MAPADDR, l.r, b.r, k);
                    return l;
                }
                int i = shared(e->a[1], tLong).r;
                at = e->pos;
                if (b.t->k == K::String) { l.k = LVal::Char; l.r = b.r; l.idx = i; l.t = tChar; return l; }
                if (!seq(b.t)) fail(e->pos, b.t->str() + "에는 []를 쓸 수 없습니다");
                l.k = LVal::Mem; l.r = alloc(); l.t = b.t->elem;
                emit(OP_VECADDR, l.r, b.r, i);
                return l;
            }
            case Ex::Call: {
                if (elementCall(e)) {
                    ExprP o = e->a[0]->a[0];
                    const std::string& n = e->a[0]->text;
                    Type* t = isStream(o, "cin") ? tVoid : typeOf(o, nullptr);
                    if (t->k == K::Vector && t->name != "priority_queue" && (seq(t) || n != "at")) {
                        Val b = expr(o);
                        int i = alloc();
                        if (n == "at") mov(i, shared(e->a[1], tLong).r);
                        else if (n == "front") { emit(OP_CONSTI, i); callNat("vector.front", {b.r}, t->elem); }
                        else { callNat("vector.back", {b.r}, t->elem); int one = constI(1, tLong, -1).r; emit(OP_LEN, i, b.r, 0, offsetof(Vec, len)); emit(OP_SUBI, i, i, one); }
                        l.k = LVal::Mem; l.r = alloc(); l.t = t->elem;
                        emit(OP_VECADDR, l.r, b.r, i);
                        return l;
                    }
                }
                Val v = expr(e);
                if (v.ref < 0) fail(e->pos, "값을 넣을 수 없는 식입니다. 함수라면 참조(T&)를 반환해야 합니다");
                return refTo(v);
            }
            case Ex::Unary:
                if (e->text == "*") {
                    Val v = expr(e->a[0]);
                    if (v.t->k != K::Pointer) fail(e->pos, "*는 포인터에만 쓸 수 있습니다");
                    at = e->pos;
                    emit(OP_NULLCHK, v.r);
                    l.k = LVal::Deref; l.r = v.r; l.t = v.t->elem;
                    return l;
                }
                [[fallthrough]];
            default: fail(e->pos, "값을 넣을 수 없는 식입니다");
        }
    }
    static LVal refTo(Val v) {
        LVal l;
        l.k = v.t->k == K::Struct ? LVal::Deref : LVal::Mem;
        l.r = l.k == LVal::Mem ? v.ref : v.r;
        l.t = v.t;
        return l;
    }
    int addressOf(const LVal& l, Pos pos) {
        if (l.k == LVal::Deref) { int r = alloc(); emit(OP_BOX, r, l.r); return r; }  // a new cell pointing at the same object
        if (l.k == LVal::Mem) return l.r;
        if (l.k != LVal::Reg) fail(pos, "이 값은 참조로 넘길 수 없습니다");
        int r = alloc();
        emit(OP_ADDR, r, l.r);
        return r;
    }
    Val loadL(const LVal& l) {
        if (l.k == LVal::Reg) return {l.t, l.r, false};
        if (l.k == LVal::Deref) return {l.t, l.r, false};
        int r = alloc();
        if (l.k == LVal::Mem) emit(OP_LOAD, r, l.r);
        else if (l.k == LVal::Char) emit(OP_SGETC, r, l.r, l.idx);
        else if (l.k == LVal::Prop) return callNat(l.prop.substr(0, l.prop.rfind('.')) + ".get_" + l.prop.substr(l.prop.rfind('.') + 1), {l.r}, l.t);
        else if (l.k == LVal::PyAttr || l.k == LVal::PyItem) return callNat(l.k == LVal::PyAttr ? "python::__attr" : "python::__item", {l.r, l.idx}, l.t);
        else return callNat(l.intKey ? "json.geti" : "json.getk", {l.r, l.idx}, tJson);
        return {l.t, r, false};
    }
    void storeL(const LVal& l, int v) {
        switch (l.k) {
            case LVal::Reg: mov(l.r, v); break;
            case LVal::Mem: emit(OP_STORE, l.r, v); break;
            case LVal::Char: emit(OP_SSETC, l.r, l.idx, v); break;
            case LVal::Deref: callNat("struct.assign", {l.r, v}, tVoid); break;
            case LVal::Prop: callNat(l.prop.substr(0, l.prop.rfind('.')) + ".set_" + l.prop.substr(l.prop.rfind('.') + 1), {l.r, v}, tVoid); break;
            case LVal::PyAttr: case LVal::PyItem: callNat(l.k == LVal::PyAttr ? "python::__setattr" : "python::__setitem", {l.r, l.idx, v}, tVoid); break;
            case LVal::JsonIdx: callNat(l.intKey ? "json.seti" : "json.setk", {l.r, l.idx, v}, tVoid); break;
        }
    }
    Val callNat(const std::string& n, const std::vector<int>& regs, Type* ret) {
        int base = F->top;
        for (int r : regs) { int d = alloc(); mov(d, r); }
        if (regs.empty()) alloc();
        F->top = base + 1;
        emitNat(base, (int)regs.size(), nat(n));  // b = argument count, for the LLVM backend
        return {ret, base, true};
    }
    // watch and --rewind support
    void changed(ExprP e) {
        while (e->kind == Ex::Member || e->kind == Ex::Index || elementCall(e)) {
            if (e->kind == Ex::Member && e->arrow) return;
            e = e->kind == Ex::Call ? e->a[0]->a[0] : e->a[0];
        }
        if (e->kind != Ex::Name) return;
        if (Local* l = findLocal(e->text)) { note(*l); return; }
        if (!gRewind) return;
        Sym* s = lookup(e->text, F->m, e->pos);
        if (s && s->g) noteGlobal(s->g);
    }
    void noteGlobal(GlobalSym* g) {
        if (!g->d->watch && !gRewind) return;
        int save = F->top, a = alloc(), r = alloc();
        emit(OP_GLOBAL, a, 0, 0, g->index);
        emit(OP_LOAD, r, a);
        if (g->d->watch) emit(OP_WATCH, r, 0, g->t->id, str(g->d->name));
        if (gRewind) emit(OP_TRACE, r, 0, g->t->id, str("전역\n" + g->d->name));
        F->top = save;
    }
    void note(const Local& l) {
        if ((!l.watch && !gRewind) || l.name.empty() || l.name == "this") return;
        int save = F->top, r = l.r;
        if (l.mem) { r = alloc(); emit(OP_LOAD, r, l.r); }
        if (l.watch) emit(OP_WATCH, r, 0, l.t->id, str(l.name));
        if (gRewind) emit(OP_TRACE, r, 0, l.t->id, str(F->f->name + "\n" + l.name));
        F->top = save;
    }

    // ---------- expressions ----------
    [[noreturn]] void unknownName(ExprP e) {
        std::vector<std::string> names = {"cout", "cin", "endl", "cerr", "sort", "swap", "to_string", "stoi", "stod", "getline", "min", "max", "abs"};
        for (auto& l : F->locals) names.push_back(l.name);
        for (auto& [k, v] : F->m->syms) names.push_back(k);
        for (auto* o : F->m->open) for (auto& [k, v] : o->syms) if (!v.priv) names.push_back(k);
        if (F->self) for (auto& n : F->self->t->fieldNames) names.push_back(n);
        std::string cap;
        for (Fn* p = F->parent; p; p = p->parent) for (auto& l : p->locals) if (l.name == e->text) cap = ". 바깥 변수를 쓰려면 [&]나 [=]로 캡처하세요";
        fail(e->pos, "'" + e->text + "'라는 이름이 없습니다" + (cap.empty() ? suggest(e->text, names) : cap));
    }
    static std::string plain(const std::string& n) {
        static const std::set<std::string> s = {"std::cout", "std::cin", "std::cerr", "std::endl"};
        return s.count(n) ? n.substr(5) : n;
    }
    bool isStream(ExprP e, const char* n) { return e->kind == Ex::Name && plain(e->text) == n && !findLocal(n); }

    void checkArrow(ExprP e, Type* t) {
        if (e->arrow && t->k != K::Pointer && t->k != K::Native && t->k != K::Foreign) fail(e->pos, t->str() + "은(는) 포인터가 아닙니다. '.'을 쓰세요");
        if (e->arrow && isPy(t)) fail(e->pos, "파이썬 값의 멤버는 '.'으로 접근하세요");
        if (!e->arrow && t->k == K::Pointer) fail(e->pos, "포인터의 멤버는 '->'로 접근하세요");
    }

    Val constI(int64_t v, Type* t, int dst) { int r = dstOr(dst); emit(OP_CONSTI, r, 0, 0, v); return {t, r, true}; }

    Val expr(ExprP e, Type* want = nullptr, int dst = -1) {
        Pos save = at;
        at = e->pos;
        Val v = expr2(e, want, dst);
        at = save;
        return v;
    }
    // The type of an integer literal is the first of int, long long, unsigned long long that holds it.
    std::pair<Type*, int64_t> literal(ExprP e) {
        std::string d = e->text;
        bool uns = false, lng = false;
        while (!d.empty() && (d.back() == 'l' || d.back() == 'u')) { (d.back() == 'u' ? uns : lng) = true; d.pop_back(); }
        int base = d.size() > 1 && d[0] == '0' ? tolower(d[1]) == 'x' ? 16 : tolower(d[1]) == 'b' ? 2 : 8 : 10;
        const char* p = d.c_str() + (base == 16 || base == 2 ? 2 : 0);
        char* end;
        errno = 0;
        uint64_t v = strtoull(p, &end, base);
        if (*end || !*p) fail(e->pos, base == 8 ? "0으로 시작하는 정수는 8진수입니다. 8과 9는 쓸 수 없습니다" : "잘못된 정수입니다");
        if (errno == ERANGE || (base == 10 && !uns && v > INT64_MAX)) fail(e->pos, "정수가 너무 큽니다");
        if (!lng) {
            if (!uns && v <= INT32_MAX) return {tInt, (int64_t)v};
            if ((uns || base != 10) && v <= UINT32_MAX) return {tUInt, (int64_t)v};
        }
        return {uns || v > INT64_MAX ? tULong : tLong, (int64_t)v};
    }
    // An integer literal without a suffix that no built-in type can hold is a bigint.
    static bool hugeLiteral(ExprP e) {
        const std::string& d = e->text;
        if (d.size() < 19 || d.back() == 'l' || d.back() == 'u') return false;
        int base = d[0] == '0' ? tolower(d[1]) == 'x' ? 16 : tolower(d[1]) == 'b' ? 2 : 8 : 10;
        char* end;
        errno = 0;
        uint64_t v = strtoull(d.c_str() + (base == 16 || base == 2 ? 2 : 0), &end, base);
        return base != 8 && !*end && (errno == ERANGE || (base == 10 && v > INT64_MAX));
    }
    ExprP done(Val v, Pos pos) {
        auto e = std::make_shared<Expr>();
        e->kind = Ex::Done; e->pos = pos; e->reg = v.r; e->vtype = v.t; e->owned = v.owned;
        return e;
    }
    Val expr2(ExprP e, Type* want, int dst) {
        switch (e->kind) {
            case Ex::Done: return {(Type*)e->vtype, e->reg, e->owned};
            case Ex::Int: {
                if (want && integral(want) && hugeLiteral(e)) fail(e->pos, "정수가 너무 커서 " + want->str() + "에 안 들어갑니다. bigint를 쓰세요");
                if (hugeLiteral(e) && !(want && (want->k == K::Double || isNumber(want)))) {
                    int r = alloc();
                    emit(OP_CONSTS, r, 0, 0, str(e->text));
                    return callNat("big.parse", {r}, tBig);
                }
                if (hugeLiteral(e)) { Slot s = SD(strtod(e->text.c_str(), nullptr)); return constI(s.i, tDouble, dst); }
                auto [t, v] = literal(e);
                if (want && isNumber(want) && t->k != K::ULong && std::abs(v) < 1LL << 62) return constI(numFix(v).i, tNum, dst);
                if (want && want->k == K::Double) {
                    Slot s = SD(t->k == K::ULong ? (double)(uint64_t)v : (double)v);
                    if (want->bits == 32) s.d = (float)s.d;
                    int r = dstOr(dst);
                    emit(OP_CONSTI, r, 0, 0, s.i);
                    return {want, r, true};
                }
                return constI(v, t, dst);
            }
            case Ex::Float: {
                bool f = e->text.back() == 'f' || (want && want->k == K::Double && want->bits == 32);
                Slot s = SD(strtod(e->text.c_str(), nullptr));
                if (Slot n; want && isNumber(want) && !f && numConst(s.d, &n)) return constI(n.i, tNum, dst);
                if (f) s.d = (float)s.d;
                int r = dstOr(dst);
                emit(OP_CONSTI, r, 0, 0, s.i);
                return {f ? tFloat : tDouble, r, true};
            }
            case Ex::Char: return constI((int8_t)e->text[0], tChar, dst);
            case Ex::Bool: return constI(e->text == "true", tBool, dst);
            case Ex::Null: return constI(0, tNull, dst);
            case Ex::Str: { int r = dstOr(dst); emit(OP_CONSTS, r, 0, 0, str(e->text)); return {tString, r, true}; }
            case Ex::Fmt: fail(e->pos, "서식(:.2)은 cout << 안에서만 쓸 수 있습니다");
            case Ex::Name: return name(e, want);
            case Ex::Member: return member(e);
            case Ex::Index: {
                Val b = expr(e->a[0]);
                if (b.t->k == K::Struct) {
                    Val v = tryOperator("[]", {e->a[0], e->a[1]}, {b, {}}, e->pos);
                    if (!v.t) fail(e->pos, b.t->str() + "에는 operator[]가 없습니다");
                    return v;
                }
                if (isNd(b.t)) { std::vector<ExprP> items; ndItems(e->a[1], items); return ndIndex(b, items, e->pos); }
                if (isPy(b.t)) { int k = pyKey(e->a[1], b.t).r; at = e->pos; return callNat("python::__item", {b.r, k}, b.t); }
                if (seq(b.t)) {
                    int i = shared(e->a[1], tLong).r, r = dstOr(dst);
                    at = e->pos;
                    emit(OP_VECGET, r, b.r, i);
                    return {b.t->elem, r, false};
                }
                if (b.t->k == K::Foreign) {
                    std::vector<FArg> as = {{b}};
                    as.push_back(foreignArg(e->a[1]));
                    return foreign("$0[$1]", as, e->pos);
                }
                F->top = std::max(F->top, b.r + 1);
                return loadL(lval(e));
            }
            case Ex::Slice: fail(e->pos, "a[1:3] 같은 슬라이스는 numddak와 sycl의 배열, 파이썬 값에만 쓸 수 있습니다");
            case Ex::Unary: return unary(e, dst);
            case Ex::Postfix: {
                if (constRoot(e->a[0])) constError(e->a[0]);
                LVal l = lval(e->a[0]);
                if (l.t->k == K::Struct) {
                    Val old = own(loadL(l));
                    if (!tryOperator(e->text, {e->a[0]}, {loadL(l)}, e->pos).t) fail(e->pos, l.t->str() + "에는 operator" + e->text + "가 없습니다");
                    changed(e->a[0]);
                    return old;
                }
                if (!isPy(l.t) && (!numeric(l.t) || l.t->k == K::Bool || l.t->k == K::Enum)) fail(e->pos, e->text + "는 숫자에만 쓸 수 있습니다");
                Val v = loadL(l);
                int old = alloc();
                mov(old, v.r);
                bump(l, v, e->text == "++" ? 1 : -1);
                changed(e->a[0]);
                return {l.t, old, true};
            }
            case Ex::Binary: return binary(e, dst);
            case Ex::Assign: return assign(e);
            case Ex::Ternary: {
                int r = alloc();
                int j = emit(OP_JZ, cond(e->a[0]));
                Val a = expr(e->a[1], want);
                Type* t = a.t;
                bool nullA = t->k == K::Null;
                // Type of the other arm decides int/double and nullptr cases, so look at it first.
                Type* u = typeOf(e->a[2], want);
                if (t != u) {
                    if (numeric(t) && numeric(u)) t = common(t, u);
                    else if (nullA || (isPy(u) && pyable(t, false))) t = u;
                }
                if (t->k == K::Void && u->k == K::Void) {
                    int k = emit(OP_JMP);
                    patch(j);
                    expr(e->a[2]);
                    patch(k);
                    return {tVoid, -1, true};
                }
                mov(r, own(convert(a, t, e->a[1]->pos)).r);
                int k = emit(OP_JMP);
                patch(j);
                into(e->a[2], t, r);
                patch(k);
                return {t, r, true};
            }
            case Ex::Call: return call(e);
            case Ex::New: return newExpr(e);
            case Ex::Init: return init(e, want, dst);
            case Ex::Lambda: return lambda(e, want);
        }
        fail(e->pos, "내부 오류");
    }
    // Type of an expression without keeping the generated code.
    Type* typeOf(ExprP e, Type* want) {
        size_t n = F->f->code.size();
        size_t nf = P->funcs.size();
        int top = F->top;
        size_t jumps = F->tryJumps.size();
        std::string ffs = P->ffiSource;
        auto memo = ffiMemo;
        int cnt = ffiCount;
        Type* t = expr(e, want).t;
        F->f->code.resize(n);
        P->funcs.resize(nf);
        F->tryJumps.resize(jumps);
        F->top = top;
        P->ffiSource = ffs;
        ffiMemo = memo;
        ffiCount = cnt;
        return t;
    }
    void bump(const LVal& l, Val v, int d) {
        if (big(l.t) || isNumber(l.t) || isPy(l.t)) { storeL(l, arith("+", v, constI(d, tInt, -1), at, -1).r); return; }
        int w = l.t->wrap();
        if (l.k == LVal::Reg && l.t->k != K::Double && (!w || w == -32)) { emit(w ? OP_INCW : OP_INC, l.r, 0, 0, d); return; }
        int c = alloc(), r = alloc();
        Slot s;
        if (l.t->k == K::Double) s.d = d; else s.i = d;
        emit(OP_CONSTI, c, 0, 0, s.i);
        emit(l.t->k == K::Double ? OP_ADDF : OP_ADDI, r, v.r, c);
        if (w) emit(OP_WRAP, r, r, 0, w);
        if (l.t->k == K::Double && l.t->bits == 32) emit(OP_F32, r, r);
        storeL(l, r);
    }

    Val name(ExprP e, Type* want = nullptr) {
        const std::string& n = e->text;
        if (n == "this") {
            int r = selfReg();
            return {compose(K::Pointer, F->self->t), r, false};
        }
        if (Local* l = findLocal(n)) {
            if (!l->mem) return {l->t, l->r, false};
            int r = alloc();
            emit(OP_LOAD, r, l->r);
            return {l->t, r, false};
        }
        if (!fieldOfSelf(n).empty()) {
            int i = fieldIndex(F->self->t, n, e->pos), s = selfReg(), r = alloc();
            emit(OP_FIELD, r, s, 0, i);
            return {F->self->t->fields[i], r, false};
        }
        Sym* s = lookup(n, F->m, e->pos);
        if (s && s->g) return loadL(lval(e));
        if (s && s->f) {
            FuncSym* f = s->f;
            auto typeOfF = [&](FuncSym* f) {
                std::vector<bool> refs;
                for (char c : f->ref) refs.push_back(c == '&');
                return func(f->ret, f->params, refs);
            };
            if (f->next) {
                while (f && (!want || typeOfF(f) != want)) f = f->next;
                if (!f) fail(e->pos, "'" + n + "'은(는) 여러 개라서 어느 것인지 알 수 없습니다. 람다로 감싸세요");
            }
            if (f->index < 0) fail(e->pos, "내장 함수는 값으로 쓸 수 없습니다. 람다로 감싸세요");
            if (f->retRef) fail(e->pos, "참조를 반환하는 함수는 값으로 쓸 수 없습니다. 람다로 감싸세요");
            int r = alloc();
            emit(OP_CLOSURE, r, 0, 0, f->index);
            return {typeOfF(f), r, true};
        }
        if (s && s->isVal) return constI(s->val, s->en, -1);
        if (s) fail(e->pos, "'" + n + "'은(는) 타입입니다. 값이 필요합니다");
        if (n == "string::npos" || n == "std::string::npos") return constI(-1, tLong, -1);
        const std::map<std::string, std::pair<Type*, int64_t>> limits = {
            {"INT_MAX", {tInt, INT32_MAX}}, {"INT_MIN", {tInt, INT32_MIN}}, {"UINT_MAX", {tUInt, UINT32_MAX}},
            {"LLONG_MAX", {tLong, INT64_MAX}}, {"LLONG_MIN", {tLong, INT64_MIN}}, {"LONG_MAX", {tLong, INT64_MAX}}, {"LONG_MIN", {tLong, INT64_MIN}},
            {"INT64_MAX", {tLong, INT64_MAX}}, {"INT64_MIN", {tLong, INT64_MIN}}, {"INT32_MAX", {tInt, INT32_MAX}}, {"INT32_MIN", {tInt, INT32_MIN}},
            {"ULLONG_MAX", {tULong, -1}}, {"UINT64_MAX", {tULong, -1}}, {"SIZE_MAX", {tULong, -1}}, {"SHRT_MAX", {tInt, INT16_MAX}}, {"SHRT_MIN", {tInt, INT16_MIN}}, {"CHAR_BIT", {tInt, 8}}};
        if (auto it = limits.find(n); it != limits.end()) return constI(it->second.second, it->second.first, -1);
        if (n == "M_PI") { Slot s = SD(M_PI); return constI(s.i, tDouble, -1); }
        if (plain(n) == "cout" || plain(n) == "cerr") return constI(plain(n) == "cerr" ? 2 : 1, tOStream, -1);
        if (plain(n) == "cin" && want == tIStream) return constI(0, tIStream, -1);
        if (n == "cin") { int r = alloc(); emit(OP_EOFCHK, r); return {tBool, r, true}; }
        if (F->m->foreign) return foreign(n, {}, e->pos);
        unknownName(e);
    }
    // *s.begin(), m.rbegin()->first: the one thing iterators are handy for that has no other name
    bool edge(ExprP e, Val& out) {
        if (e->kind != Ex::Call || e->a.size() != 1 || e->a[0]->kind != Ex::Member) return false;
        const std::string& n = e->a[0]->text;
        if (n != "begin" && n != "rbegin") return false;
        Val b = expr(e->a[0]->a[0]);
        Type* t = b.t;
        at = e->pos;
        if (seq(t)) { out = callNat(n == "begin" ? "vector.front" : "vector.back", {b.r}, t->elem); out.owned = false; return true; }
        if ((t->k != K::Set && t->k != K::Map) || (t->hash && n == "rbegin")) return false;
        Type* p = t->k == K::Map ? pairOf(t->key, t->elem) : t->key;
        out = callNat(n == "begin" ? "map.first" : "map.last", {b.r, constI(p->id, tInt, -1).r}, p);
        return true;
    }
    Val member(ExprP e) {
        Val b;
        if (e->arrow && edge(e->a[0], b)) { auto x = std::make_shared<Expr>(*e); x->arrow = false; x->a = {done(b, e->pos)}; return member(x); }
        b = expr(e->a[0]);
        if (b.t->k == K::Bool && e->text == "second" && e->a[0]->kind == Ex::Call && e->a[0]->a[0]->kind == Ex::Member && e->a[0]->a[0]->text == "insert") return b;  // s.insert(x).second
        at = e->pos;
        if (b.t->k == K::Foreign) return foreign("$0" + std::string(b.t->name.back() == '*' ? "->" : ".") + e->text, {{b}}, e->pos);
        checkArrow(e, b.t);
        if (isPy(b.t)) return callNat("python::__attr", {b.r, strReg(e->text)}, b.t);
        Type* t = b.t->k == K::Pointer ? b.t->elem : b.t;
        if (t->k == K::Struct) {
            auto* s = structOf.count(t) ? structOf[t] : nullptr;
            if (s && s->methods.count(e->text)) fail(e->pos, "메서드는 호출해야 합니다: " + e->text + "()");
            int i = fieldIndex(t, e->text, e->pos), r = alloc();
            emit(OP_FIELD, r, b.r, 0, i);
            return {t->fields[i], r, false};
        }
        if (t->k == K::Native) {
            std::string owner;
            Type* p = propType(t, e->text, owner);
            if (!p) {
                std::vector<std::string> ns;
                for (auto* s = structOf[t]; s; s = s->base) { for (auto& [k, v] : s->props) ns.push_back(k); for (auto& [k, v] : s->methods) ns.push_back(k); }
                fail(e->pos, t->name + "에 '" + e->text + "'이(가) 없습니다" + suggest(e->text, ns));
            }
            if (p->k == K::Func) fail(e->pos, "이벤트는 읽을 수 없습니다. 함수를 대입하세요");
            emit(OP_NULLCHK, b.r);
            return callNat(owner + ".get_" + e->text, {b.r}, p);
        }
        fail(e->pos, t->str() + "에는 '" + e->text + "' 멤버가 없습니다");
    }
    Val unary(ExprP e, int dst) {
        const std::string& o = e->text;
        if (o == "++" || o == "--") {
            if (constRoot(e->a[0])) constError(e->a[0]);
            LVal l = lval(e->a[0]);
            if (l.t->k == K::Struct) {
                Val v = tryOperator(o, {e->a[0]}, {loadL(l)}, e->pos);
                if (!v.t) fail(e->pos, l.t->str() + "에는 operator" + o + "가 없습니다");
                changed(e->a[0]);
                return v;
            }
            if (!isPy(l.t) && (!numeric(l.t) || l.t->k == K::Bool || l.t->k == K::Enum)) fail(e->pos, o + "는 숫자에만 쓸 수 있습니다");
            bump(l, loadL(l), o == "++" ? 1 : -1);
            changed(e->a[0]);
            return loadL(l);
        }
        if (o == "&") fail(e->pos, "주소 연산자 &는 없습니다. 참조(T&)나 new를 쓰세요");
        if (o == "*") {
            Val v;
            if (edge(e->a[0], v)) return v;
            v = expr(e->a[0]);
            if (v.t->k == K::Struct) if (Val u = tryOperator(o, {e->a[0]}, {v}, e->pos); u.t) return u;
            if (v.t->k != K::Pointer) fail(e->pos, "*는 포인터에만 쓸 수 있습니다");
            at = e->pos;
            emit(OP_NULLCHK, v.r);
            return {v.t->elem, v.r, false};
        }
        if (o == "!") {
            Val v = expr(e->a[0], tBool);
            if (v.t->k == K::Struct) if (Val u = tryOperator(o, {e->a[0]}, {v}, e->pos); u.t) return u;
            if (isNd(v.t)) { at = e->pos; return callNat(ndMod(v.t) + "__not", {v.r}, v.t); }
            int c = truth(v, e->pos), r = dstOr(dst);
            emit(OP_NOT, r, c);
            return {tBool, r, true};
        }
        if (o == "<-") {
            Val c = expr(e->a[0]);
            if (c.t->k != K::Channel) fail(e->pos, "<-는 channel에만 쓸 수 있습니다");
            int r = alloc();
            at = e->pos;
            emit(OP_RECV, r, c.r, -1);
            return {c.t->elem, r, true};
        }
        Val v = expr(e->a[0]);
        if (v.t->k == K::Json) v = convert(v, tDouble, e->pos);
        if (isPy(v.t)) { at = e->pos; return callNat("python::__unary", {v.r, constI(o[0], tInt, -1).r}, v.t); }
        if (v.t->k == K::Foreign) return foreign(o + "$0", {{v}}, e->pos);
        if (v.t->k == K::Struct || v.t->k == K::Enum) if (Val u = tryOperator(o, {e->a[0]}, {v}, e->pos); u.t) return u;
        if (isNumber(v.t) && o != "~") return o == "+" ? v : callNat("num.neg", {v.r}, tNum);
        if (isNd(v.t) && o != "~") { at = e->pos; return o == "+" ? v : callNat(ndMod(v.t) + "__neg", {v.r}, v.t); }
        if (big(v.t)) return o == "+" ? v : callNat(o == "-" ? "big.neg" : "big.not", {v.r}, tBig);
        if (!num(v.t)) fail(e->pos, v.t->str() + "에는 " + o + "를 쓸 수 없습니다");
        Type* t = promote(v.t);
        if (o == "+") return {t, v.r, v.owned};
        int r = dstOr(dst);
        if (o == "~") {
            if (!integral(v.t)) fail(e->pos, "~는 정수에만 쓸 수 있습니다");
            emit(OP_INVI, r, v.r);
            if (t->wrap() > 0) emit(OP_WRAP, r, r, 0, t->wrap());
            return {t, r, true};
        }
        emit(t->k == K::Double ? OP_NEGF : OP_NEGI, r, v.r);
        if (t->wrap()) emit(OP_WRAP, r, r, 0, t->wrap());
        return {t, r, true};
    }

    Val arith(const std::string& o, Val a, Val b, Pos pos, int dst) {
        at = pos;
        auto bad = [&]() {
            std::string h = (a.t->k == K::String) != (b.t->k == K::String) && o == "+" ? ". 숫자는 to_string(...)으로 바꿔 붙이세요" : "";
            fail(pos, a.t->str() + " " + o + " " + b.t->str() + " 계산은 할 수 없습니다" + h);
        };
        if (a.t->k == K::Void || b.t->k == K::Void) fail(pos, "값이 없는 식(void)을 계산에 쓸 수 없습니다");
        if (isPy(a.t) || isPy(b.t)) return pyBinary(o, a, b, pos);
        if (a.t->k == K::Foreign || b.t->k == K::Foreign) return foreign("($0 " + o + " $1)", {{a}, {b}}, pos);
        if (a.t->k == K::Json && b.t->k != K::Json && b.t->k != K::Null) a = convert(a, b.t, pos);
        else if (b.t->k == K::Json && a.t->k != K::Json && a.t->k != K::Null) b = convert(b, a.t, pos);
        bool cmp = o == "==" || o == "!=" || o == "<" || o == ">" || o == "<=" || o == ">=";
        if (o == "+" && (a.t->k == K::String || b.t->k == K::String)) {
            auto s = [&](Val v) {
                if (v.t->k == K::Char) { int r = alloc(); emit(OP_TOSTR, r, v.r, 0, tChar->id); return r; }
                if (v.t->k != K::String) bad();
                return v.r;
            };
            int x = s(a), y = s(b), r = dstOr(dst);
            emit(OP_CONCAT, r, x, y);
            return {tString, r, true};
        }
        if (isNumber(a.t) || isNumber(b.t)) {
            static const std::map<std::string, const char*> ops = {{"+", "num.add"}, {"-", "num.sub"}, {"*", "num.mul"}, {"/", "num.div"}, {"%", "num.mod"}};
            if (big(a.t) || big(b.t)) fail(pos, a.t->str() + " " + o + " " + b.t->str() + " 계산은 할 수 없습니다. number(x)나 bigint(x)로 한쪽을 맞추세요");
            if (!numeric(a.t) || !numeric(b.t)) bad();
            if (!cmp && !ops.count(o)) fail(pos, o + "는 정수에만 쓸 수 있습니다. (long long)x 로 바꿔서 쓰세요");
            a = convert(a, tNum, pos); b = convert(b, tNum, pos);
            at = pos;
            if (!cmp) return callNat(ops.at(o), {a.r, b.r}, tNum);
            if (o == ">" || o == ">=") std::swap(a, b);
            Val v = callNat(o == "==" || o == "!=" ? "num.eq" : o == "<" || o == ">" ? "num.lt" : "num.le", {a.r, b.r}, tBool);
            if (o == "!=") emit(OP_NOT, v.r, v.r);
            return v;
        }
        if (big(a.t) || big(b.t)) {
            static const std::map<std::string, const char*> ops = {{"+", "add"}, {"-", "sub"}, {"*", "mul"}, {"/", "div"}, {"%", "mod"}, {"&", "and"}, {"|", "or"}, {"^", "xor"}, {"<<", "shl"}, {">>", "shr"}};
            bool shift = o == "<<" || o == ">>";
            if (a.t->k == K::Double || b.t->k == K::Double) fail(pos, a.t->str() + " " + o + " " + b.t->str() + " 계산은 할 수 없습니다. (double)x 나 bigint(x)로 한쪽을 맞추세요");
            if (!numeric(a.t) || !numeric(b.t) || (shift && big(b.t))) bad();
            if (!shift) { a = convert(a, tBig, pos); b = convert(b, tBig, pos); }
            at = pos;
            if (!cmp) return callNat(std::string("big.") + ops.at(o), {a.r, b.r}, tBig);
            Val c = callNat("big.cmp", {a.r, b.r}, tInt);
            return arith(o, c, constI(0, tInt, -1), pos, dst);
        }
        if (num(a.t) && num(b.t)) {
            bool shift = o == "<<" || o == ">>";
            Type* t = shift ? promote(a.t) : common(a.t, b.t);  // a shift keeps the type of its left side
            bool d = t->k == K::Double, u = t->k == K::ULong;
            if (shift && (d || !integral(b.t))) bad();
            if (!shift) { a = convert(a, t, pos); b = convert(b, t, pos); }
            int r = dstOr(dst), w = t->wrap();
            if (cmp) {
                bool swap = o == ">" || o == ">=";
                Op op = o == "==" ? (d ? OP_EQF : OP_EQI) : o == "!=" ? (d ? OP_NEF : OP_NEI)
                      : o == "<" || o == ">" ? (d ? OP_LTF : u ? OP_LTU : OP_LTI) : (d ? OP_LEF : u ? OP_LEU : OP_LEI);
                emit(op, r, swap ? b.r : a.r, swap ? a.r : b.r);
                return {tBool, r, true};
            }
            Op op = OP_NOP;
            bool cut = w;  // may the result leave the range of t?
            if (o == "+") op = d ? OP_ADDF : w == -32 ? OP_ADDW : OP_ADDI;
            else if (o == "-") op = d ? OP_SUBF : w == -32 ? OP_SUBW : OP_SUBI;
            else if (o == "*") op = d ? OP_MULF : w == -32 ? OP_MULW : OP_MULI;
            else if (o == "/") op = d ? OP_DIVF : u ? OP_DIVU : OP_DIVI;
            else if (!d) {
                op = o == "%" ? (u ? OP_MODU : OP_MODI) : o == "&" ? OP_ANDI : o == "|" ? OP_ORI : o == "^" ? OP_XORI
                   : o == "<<" ? OP_SHLI : o == ">>" ? (u ? OP_SHRU : OP_SHRI) : OP_NOP;
                cut = w && o == "<<";
            }
            if (op == OP_NOP) bad();
            emit(op, r, a.r, b.r);
            if (cut && op != OP_ADDW && op != OP_SUBW && op != OP_MULW) emit(OP_WRAP, r, r, 0, w);
            if (d && t->bits == 32) emit(OP_F32, r, r);
            return {t, r, true};
        }
        if (cmp) {
            bool eq = o == "==" || o == "!=";
            if (a.t->k == K::Null && b.t->k != K::Null) std::swap(a, b);
            if (b.t->k == K::Null && a.t->k == K::Json) { if (!eq) bad(); b = convert(b, tJson, pos); }
            bool ptr = a.t->k == K::Pointer || a.t->k == K::Error || a.t->k == K::Func || a.t->k == K::Native || a.t->k == K::Channel || a.t->k == K::Null;
            if (!(a.t == b.t || (ptr && b.t->k == K::Null))) bad();
            int r = dstOr(dst);
            if (eq) {
                if (ptr || a.t->k == K::Enum) emit(o == "==" ? OP_EQI : OP_NEI, r, a.r, b.r);
                else if (a.t->k == K::Json) { Val v = callNat("json.eq", {a.r, b.r}, tBool); if (o == "==") return v; emit(OP_NOT, r, v.r); }
                else { emit(OP_EQ, r, a.r, b.r, a.t->id); if (o == "!=") emit(OP_NOT, r, r); }
                return {tBool, r, true};
            }
            if (a.t->k == K::Enum) {
                bool sw = o == ">" || o == ">=";
                emit(o == "<" || o == ">" ? OP_LTI : OP_LEI, r, sw ? b.r : a.r, sw ? a.r : b.r);
                return {tBool, r, true};
            }
            if (sortable(a.t) && a.t->isObj() && a.t->k != K::String && !(a.t->k == K::Struct && hasLess(a.t))) {  // pair, vector: element by element
                bool sw = o == ">" || o == "<=";
                Val v = callNat("less", {sw ? b.r : a.r, sw ? a.r : b.r, constI(a.t->id, tInt, -1).r}, tBool);
                if (o == "<" || o == ">") return v;
                emit(OP_NOT, r, v.r);
                return {tBool, r, true};
            }
            if (a.t->k == K::String) {
                bool sw = o == ">" || o == "<=";
                emit(OP_SLT, r, sw ? b.r : a.r, sw ? a.r : b.r);
                if (o == "<=" || o == ">=") emit(OP_NOT, r, r);
                return {tBool, r, true};
            }
        }
        bad();
        return {};
    }
    Val binary(ExprP e, int dst) {
        const std::string& o = e->text;
        if (o == ",") { expr(e->a[0]); return expr(e->a[1]); }
        if (o == "<<" || o == ">>") {
            ExprP root = e;
            while (root->kind == Ex::Binary && root->text == o) root = root->a[0];
            if (o == "<<" && (isStream(root, "cout") || isStream(root, "cerr"))) { print(e, isStream(root, "cerr") ? 2 : 1); return {tVoid, -1, true}; }
            Local* l = root->kind == Ex::Name ? findLocal(root->text) : nullptr;
            if (o == "<<" && l && l->t == tOStream) {
                int r = alloc();
                mov(r, name(root).r);
                print(e, -r - 1);
                return {tOStream, r, true};
            }
            if (o == ">>" && (isStream(root, "cin") || (l && l->t == tIStream))) { read(e); int r = alloc(); emit(OP_EOFCHK, r); return {tBool, r, true}; }
        }
        if (o == "&&" || o == "||") {
            int r = alloc();
            boolInto(e->a[0], r);
            int j = emit(o == "&&" ? OP_JZ : OP_JNZ, r);
            F->top = r + 1;
            boolInto(e->a[1], r);
            patch(j);
            return {tBool, r, true};
        }
        if (o == "<-") {
            Val c = expr(e->a[0]);
            if (c.t->k == K::Channel) {
                int v = alloc();
                into(e->a[1], c.t->elem, v);
                at = e->pos;
                emit(OP_SEND, c.r, v);
                return {tVoid, -1, true};
            }
            Val v = expr(e->a[1]);  // a<-b written without spaces
            if (!num(c.t) || !num(v.t)) fail(e->pos, "<-는 channel에만 쓸 수 있습니다");
            int n = alloc();
            emit(v.t->k == K::Double ? OP_NEGF : OP_NEGI, n, v.r);
            return arith("<", c, {promote(v.t), n, true}, e->pos, dst);
        }
        Val a = expr(e->a[0]);
        // Foreign operands keep literals and references as written.
        if (a.t->k == K::Foreign) {
            std::vector<FArg> as = {{a}};
            as.push_back(foreignArg(e->a[1]));
            return foreign("($0 " + o + " $1)", as, e->pos);
        }
        Val b = expr(e->a[1], a.t->k == K::Double ? a.t->bits == 32 ? nullptr : tDouble : isNumber(a.t) && o != "<<" && o != ">>" ? tNum : nullptr);
        if (Val v = userBinary(o, e->a[0], e->a[1], a, b, e->pos); v.t) return v;
        return arith(o, a, b, e->pos, dst);
    }
    // ---------- python ----------
    static bool isPy(Type* t) { return t && isPython(t); }
    int strReg(const std::string& s) { int r = alloc(); emit(OP_CONSTS, r, 0, 0, str(s)); return r; }
    // Can the values be turned into those of Python, or back?
    bool pyable(Type* t, bool back) { std::set<Type*> seen; return pyable(t, back, seen); }
    bool pyable(Type* t, bool back, std::set<Type*>& seen) {
        if (!seen.insert(t).second) return true;
        switch (t->k) {
            case K::Bool: case K::Char: case K::Int: case K::ULong: case K::Double: case K::BigInt: case K::Number: case K::String: case K::Json: return true;
            case K::Enum: case K::Null: return !back;
            case K::Native: return isPy(t);
            case K::Vector: return t->name != "priority_queue" && pyable(t->elem, back, seen);
            case K::Set: return pyable(t->key, back, seen);
            case K::Map: return pyable(t->key, back, seen) && pyable(t->elem, back, seen);
            case K::Struct: for (auto* f : t->fields) if (!pyable(f, back, seen)) return false; return true;
            default: return false;
        }
    }
    // Natives take a value for Python as two registers: what it is in Ddak, and its type.
    void pyArg(ExprP x, Type* P, std::vector<int>& r) {
        Val v;
        if (x->kind == Ex::Init && !x->type) v = pyLiteral(x, P);
        else if (x->kind == Ex::Lambda) convert({func(tVoid, {}, {}), 0, true}, P, x->pos);
        else v = expr(x);
        pyVal(v, x->pos, r);
    }
    void pyVal(Val v, Pos pos, std::vector<int>& r) {
        if (v.t->k == K::Void) fail(pos, "이 식은 값이 없습니다 (void)");
        if (!pyable(v.t, false)) fail(pos, v.t->str() + "은(는) 파이썬으로 넘길 수 없습니다");
        int d = alloc();
        mov(d, v.r);
        r.push_back(d);
        r.push_back(constI(v.t->id, tInt, -1).r);
    }
    // {1, 2} is a list and {{"a", 1}, {"b", 2}} a dict, as in json
    Val pyLiteral(ExprP e, Type* P) {
        bool dict = !e->a.empty();
        for (auto& x : e->a) dict &= x->kind == Ex::Init && !x->type && x->a.size() == 2 && x->a[0]->kind == Ex::Str;
        std::vector<int> r;
        if (!dict) r.push_back(constI(0, tInt, -1).r);
        r.push_back(constI((int64_t)e->a.size(), tInt, -1).r);
        for (auto& x : e->a) if (dict) { pyArg(x->a[0], P, r); pyArg(x->a[1], P, r); } else pyArg(x, P, r);
        at = e->pos;
        return callNat(dict ? "python::__dict" : "python::__list", r, P);
    }
    Val pyKey(ExprP e, Type* P) {  // a[i], a[1:3], a[1:3, 0]
        std::vector<ExprP> items;
        ndItems(e, items);
        std::vector<int> r = {constI(1, tInt, -1).r, constI((int64_t)items.size(), tInt, -1).r};
        for (auto& x : items) {
            if (x->kind != Ex::Slice) { pyArg(x, P, r); continue; }
            std::vector<int> s;
            for (char part : {'f', 't', 's'}) {
                size_t i = x->text.find(part);
                if (i != std::string::npos) pyArg(x->a[i], P, s); else pyVal(constI(0, tNull, -1), x->pos, s);
            }
            pyVal(callNat("python::__slice", s, P), x->pos, r);
        }
        at = e->pos;
        return items.size() == 1 ? callNat("python::__of", {r[2], r[3]}, P) : callNat("python::__list", r, P);
    }
    // name: of the method, or empty. An argument like by = "x" is a named one.
    Val pyCall(Val f, const std::string& name, const std::vector<ExprP>& args, Pos pos) {
        std::vector<int> r = {f.r, name.empty() ? constI(0, tNull, -1).r : strReg(name)}, named;
        int64_t n = 0, k = 0;
        for (auto& x : args) {
            if (x->kind == Ex::Assign && x->text == "=" && x->a[0]->kind == Ex::Name) { named.push_back(strReg(x->a[0]->text)); pyArg(x->a[1], f.t, named); k++; continue; }
            if (k) fail(x->pos, "이름 있는 인자 뒤에는 이름 없는 인자를 쓸 수 없습니다");
            if (!n++) { r.push_back(alloc()); r.push_back(alloc()); }
            pyArg(x, f.t, r);
        }
        if (!n) { r.push_back(alloc()); r.push_back(alloc()); }
        emit(OP_CONSTI, r[2], 0, 0, n);
        emit(OP_CONSTI, r[3], 0, 0, k);
        r.insert(r.end(), named.begin(), named.end());
        at = pos;
        return callNat("python::__call", r, f.t);
    }
    Val pyBinary(const std::string& o, Val a, Val b, Pos pos, bool inPlace = false) {
        static const std::vector<std::string> ops = {"+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>"}, cmps = {"<", "<=", "==", "!=", ">", ">="};  // as in python.cpp
        if ((o == "==" || o == "!=") && (a.t->k == K::Null || b.t->k == K::Null)) {
            at = pos;
            Val v = callNat("python::__isnone", {a.t->k == K::Null ? b.r : a.r}, tBool);
            if (o == "!=") emit(OP_NOT, v.r, v.r);
            return v;
        }
        auto i = std::find(ops.begin(), ops.end(), o), j = std::find(cmps.begin(), cmps.end(), o);
        if (i == ops.end() && j == cmps.end()) fail(pos, "파이썬 값에는 " + o + "를 쓸 수 없습니다");
        std::vector<int> r = {constI(i == ops.end() ? 32 + (j - cmps.begin()) : (i - ops.begin()) + (inPlace ? 16 : 0), tInt, -1).r};
        pyVal(a, pos, r);
        pyVal(b, pos, r);
        at = pos;
        return callNat("python::__op", r, isPy(a.t) ? a.t : b.t);
    }
    Val pyPart(Val list, int i) { return callNat("python::__part", {list.r, constI(i, tInt, -1).r}, list.t); }

    static bool custom(Type* t) { return t->k == K::Struct || t->k == K::Enum || isNd(t); }
    // ---------- arrays of numddak and sycl ----------
    static bool isNd(Type* t) { return t && t->k == K::Native && (t->name == "numddak::Array" || t->name == "sycl::Array"); }
    static std::string ndMod(Type* t) { return t->name.substr(0, t->name.size() - 5); }  // "numddak::"
    static Type* leaf(Type* t) { while (t->k == K::Vector && t->name.empty()) t = t->elem; return t; }
    static bool toNd(Type* f) {  // numbers, vectors of them and arrays of the other module
        if (!f) return false;
        if (f->k == K::Vector) { Type* l = leaf(f); return l->k == K::Bool || l->k == K::Int || l->k == K::Double; }
        return (num(f) && f->k != K::Enum) || isNumber(f) || isNd(f);
    }
    static bool fromNd(Type* t) { return (num(t) && t->k != K::Enum) || (t->k == K::Vector && toNd(t)); }
    Val ndFrom(Val v, Type* to, Pos pos) {
        Type* f = v.t;
        at = pos;
        if (isNd(f)) return callNat(ndMod(to) == "numddak::" ? "sycl::__tonp" : "sycl::__fromnp", {v.r}, to);
        if (f->k == K::Vector) return callNat(ndMod(to) + "__fromvec", {v.r, constI(f->id, tInt, -1).r}, to);
        if (isNumber(f)) v = convert(v, tDouble, pos);
        if (v.t->k == K::Bool) return callNat(ndMod(to) + "__fromb", {v.r}, to);
        if (v.t->k == K::Double) return callNat(ndMod(to) + "__fromd", {v.r}, to);
        return callNat(ndMod(to) + "__fromi", {v.r}, to);
    }
    Val ndTo(Val v, Type* to, Pos pos) {
        at = pos;
        std::string m = ndMod(v.t);
        if (to->k == K::Vector) return callNat(m + "__tovec", {v.r, constI(to->id, tInt, -1).r}, to);
        if (to->k == K::Bool) return callNat(m + "__tob", {v.r}, tBool);
        if (to->k == K::Double) return convert(callNat(m + "__tod", {v.r}, tDouble), to, pos);
        return convert(callNat(m + "__toi", {v.r}, tLong), to, pos);
    }
    // {{1, 2}, {3, 4}} where an array is wanted
    Val ndLiteral(ExprP e, Type* want) {
        bool d = false;
        size_t depth = 0;
        for (ExprP x = e; x->kind == Ex::Init && !x->type; x = x->a.empty() ? std::make_shared<Expr>() : x->a[0]) depth++;
        std::function<void(ExprP, size_t)> look = [&](ExprP x, size_t k) {
            if (x->kind == Ex::Init && !x->type) {
                if (k == depth) fail(x->pos, "안쪽 { }의 깊이가 서로 다릅니다");
                for (auto& y : x->a) look(y, k + 1);
                return;
            }
            if (k != depth) fail(x->pos, "안쪽 { }의 깊이가 서로 다릅니다");
            Type* t = typeOf(x, nullptr);
            if (!num(t) && !isNumber(t) && !isNd(t)) fail(x->pos, "배열에는 숫자만 넣을 수 있는데 " + t->str() + "입니다");
            d |= t->k == K::Double || isNumber(t) || isNd(t);
        };
        look(e, 0);
        Type* t = d ? tDouble : tLong;
        for (size_t i = 0; i < depth; i++) t = compose(K::Vector, t);
        return ndFrom(braces(t, e->a, e->pos, -1), want, e->pos);
    }
    static void ndItems(ExprP e, std::vector<ExprP>& out) {
        if (e->kind == Ex::Binary && e->text == ",") { ndItems(e->a[0], out); ndItems(e->a[1], out); } else out.push_back(e);
    }
    // a[...] = v when v is there, otherwise a[...]
    Val ndIndex(Val b, const std::vector<ExprP>& items, Pos pos, int v = -1) {
        std::string m = ndMod(b.t);
        if (items.size() == 1 && items[0]->kind != Ex::Slice) {
            Val i = expr(items[0]);
            if (isNd(i.t) || i.t->k == K::Vector) {
                i = convert(i, b.t, items[0]->pos);
                at = pos;
                return v < 0 ? callNat(m + "__take", {b.r, i.r}, b.t) : callNat(m + "__puta", {b.r, i.r, v}, tVoid);
            }
        }
        std::vector<int> r = {b.r};
        if (v >= 0) r.push_back(v);
        r.push_back(constI((int64_t)items.size(), tLong, -1).r);
        int zero = constI(0, tLong, -1).r;
        for (auto& x : items) {
            if (x->kind != Ex::Slice) { r.insert(r.end(), {zero, shared(x, tLong).r, zero, zero}); continue; }
            int kind = 1, part[3] = {zero, zero, zero};
            for (size_t i = 0; i < x->text.size(); i++) {
                int k = x->text[i] == 'f' ? 0 : x->text[i] == 't' ? 1 : 2;
                kind |= 2 << k;
                part[k] = shared(x->a[i], tLong).r;
            }
            r.insert(r.end(), {constI(kind, tLong, -1).r, part[0], part[1], part[2]});
        }
        at = pos;
        return callNat(m + (v < 0 ? "__get" : "__put"), r, v < 0 ? b.t : tVoid);
    }
    Val ndAssign(ExprP e) {
        ExprP l = e->a[0], base = l->a[0];
        std::vector<ExprP> items;
        ndItems(l->a[1], items);
        while (base->kind == Ex::Index && isNd(typeOf(base->a[0], nullptr))) {  // a[0][1] = v means a[0, 1] = v
            std::vector<ExprP> outer;
            ndItems(base->a[1], outer);
            for (auto& x : outer) if (x->kind == Ex::Slice || !num(typeOf(x, nullptr))) fail(l->pos, "잘라낸 배열은 복사본입니다. a[1:3, 0] = v 처럼 한 번에 쓰세요");
            items.insert(items.begin(), outer.begin(), outer.end());
            base = base->a[0];
        }
        Val b = expr(base);
        if (e->text != "=") {  // what the indexes contain is evaluated once
            for (auto& x : items) {
                if (x->kind != Ex::Slice) { x = done(own(expr(x)), x->pos); continue; }
                auto y = std::make_shared<Expr>(*x);
                for (auto& z : y->a) z = done(own(expr(z)), z->pos);
                x = y;
            }
        }
        Val v = convert(expr(e->a[1], b.t), b.t, e->a[1]->pos);
        if (e->text != "=") {
            Val old = ndIndex(b, items, l->pos);
            std::string o = e->text.substr(0, e->text.size() - 1);
            Val x = tryOperator(o, {done(old, l->pos), done(v, l->pos)}, {old, v}, e->pos);
            if (!x.t) fail(e->pos, "배열에는 " + e->text + "를 쓸 수 없습니다");
            v = x;
        }
        ndIndex(b, items, l->pos, v.r);
        return v;
    }
    Val userBinary(const std::string& o, ExprP ea, ExprP eb, Val a, Val b, Pos pos) {
        if (!a.t || !b.t || (!custom(a.t) && !custom(b.t))) return {};
        if ((isNd(a.t) && b.t->k == K::Null) || (isNd(b.t) && a.t->k == K::Null)) return {};
        if (Val v = tryOperator(o, {ea, eb}, {a, b}, pos); v.t) return v;
        auto flip = [&](Val v) { int r = alloc(); emit(OP_NOT, r, v.r); return Val{tBool, r, true}; };
        if (o == "!=") if (Val v = tryOperator("==", {ea, eb}, {a, b}, pos); v.t) return flip(v);
        // One operator< is enough for all four comparisons.
        if (o == ">" || o == "<=") if (Val v = tryOperator("<", {eb, ea}, {b, a}, pos); v.t) return o == ">" ? v : flip(v);
        if (o == ">=") if (Val v = tryOperator("<", {ea, eb}, {a, b}, pos); v.t) return flip(v);
        return {};
    }
    void boolInto(ExprP e, int r) {
        Val v = expr(e, tBool);
        if (v.t->k == K::Bool) { mov(r, v.r); return; }
        if (num(v.t) || v.t->k == K::Json || isNd(v.t) || isPy(v.t)) { mov(r, convert(v, tBool, e->pos).r); return; }
        if (big(v.t) || isNumber(v.t)) { mov(r, truth(v, e->pos)); return; }
        int c = v.r;
        if (v.t->k == K::Foreign && v.t->name.back() != '*') c = foreign("static_cast<bool>($0)", {{v}}, e->pos).r;
        else if (v.t->k != K::Pointer && v.t->k != K::Error && v.t->k != K::Func && v.t->k != K::Native && v.t->k != K::Foreign)
            fail(e->pos, "조건에는 bool이나 숫자, 포인터가 와야 하는데 " + v.t->str() + "입니다");
        emit(OP_NOT, r, c);
        emit(OP_NOT, r, r);
    }
    // fixed, setprecision(2), setw(8) ... numbers match enum Manip in vm.cpp
    bool manipulator(ExprP x, int stream) {
        static const std::map<std::string, int> plainOnes = {{"defaultfloat", 0}, {"fixed", 1}, {"scientific", 2}, {"left", 6}, {"right", 7}, {"dec", 8}, {"hex", 9}, {"oct", 10},
            {"boolalpha", 11}, {"noboolalpha", 12}, {"flush", 13}};
        static const std::map<std::string, int> withArg = {{"setprecision", 3}, {"setw", 4}, {"setfill", 5}};
        bool call = x->kind == Ex::Call && x->a[0]->kind == Ex::Name && x->a.size() == 2;
        if (!call && x->kind != Ex::Name) return false;
        std::string n = call ? x->a[0]->text : x->text;
        if (n.rfind("std::", 0) == 0) n = n.substr(5);
        auto& table = call ? withArg : plainOnes;
        auto it = table.find(n);
        if (it == table.end() || findLocal(n) || lookup(n, F->m, x->pos)) return false;
        manip(stream, it->second, call ? shared(x->a[1], n == "setfill" ? tChar : tInt).r : constI(0, tInt, -1).r);
        return true;
    }
    void manip(int stream, int which, int value) {
        callNat("ostream.manip", {stream < 0 ? -stream - 1 : constI(stream, tInt, -1).r, constI(which, tInt, -1).r, value}, tVoid);
    }
    // stream: 1 cout, 2 cerr, below 0 the register -stream - 1 holding one of them
    void print(ExprP e, int stream) {
        if (e->kind == Ex::Name) return;
        print(e->a[0], stream);
        ExprP x = e->a[1];
        int fmt = -1;
        at = x->pos;
        if (x->kind == Ex::Fmt) {
            const std::string& f = x->text;
            size_t dots = std::count(f.begin(), f.end(), '.');
            if (dots > 1 || f.size() > 12 || f.back() == '.' || f.find_first_not_of("0123456789.") != std::string::npos) fail(x->pos, "서식은 :.2, :8, :08, :8.2 형태로 쓰세요");
            fmt = str(f);
            x = x->a[0];
        }
        if (isStream(x, "endl")) { emit(OP_ENDL, 0, stream); return; }
        int save = F->top;
        if (fmt < 0 && manipulator(x, stream)) { F->top = save; return; }
        Val v = expr(x);
        if (v.t == tOStream) fail(x->pos, "출력 식을 다시 출력할 수 없습니다. << 로 이어서 쓰세요");
        if (isNd(v.t)) {
            Val f = constI(0, tInt, -1);
            f = {tString, alloc(), true};
            emit(OP_CONSTS, f.r, 0, 0, fmt < 0 ? str("") : fmt);
            v = callNat(ndMod(v.t) + "__str", {v.r, f.r}, tString);
            fmt = -1;
        }
        if (custom(v.t) && fmt < 0) {
            Val out = stream < 0 ? Val{tOStream, -stream - 1, true} : constI(stream, tOStream, -1);
            if (tryOperator("<<", {done(out, x->pos), x}, {out, v}, x->pos).t) { F->top = save; return; }
        }
        if (v.t->k == K::Void) fail(x->pos, "값이 없는 식(void)은 출력할 수 없습니다");
        if (v.t->k == K::Foreign) v = foreign("ddak_str($0)", {{v}}, x->pos);
        if (fmt >= 0 && P->strs[fmt].find('.') != std::string::npos) {
            if (v.t->k == K::Json || isPy(v.t)) v = convert(v, tDouble, x->pos);
            if (!num(v.t) && !isNumber(v.t)) fail(x->pos, "소수점 서식은 숫자에만 쓸 수 있습니다");
            v = convert(v, tDouble, x->pos);
        }
        emit(OP_PRINT, v.r, stream, fmt, v.t->id);
        F->top = save;
    }
    void read(ExprP e) {
        if (e->kind == Ex::Name) return;
        read(e->a[0]);
        readInto(e->a[1]);
    }
    void readInto(ExprP x) {
        int save = F->top;
        if (constRoot(x)) constError(x);
        LVal l = lval(x);
        at = x->pos;
        if (custom(l.t)) {
            Val in = constI(0, tIStream, -1);
            if (!tryOperator(">>", {done(in, x->pos), x}, {in, loadL(l)}, x->pos).t) fail(x->pos, l.t->str() + "을(를) cin으로 읽으려면 istream& operator>>(istream& is, " + l.t->str() + "& x)를 만드세요");
            changed(x);
            F->top = save;
            return;
        }
        if (!numeric(l.t) && l.t->k != K::String && l.t->k != K::Vector) fail(x->pos, l.t->str() + "은(는) cin으로 읽을 수 없습니다");
        if (l.k == LVal::Reg || l.k == LVal::Mem) emit(OP_READ, addressOf(l, x->pos), -1, 0, l.t->id);
        else {
            int t = alloc(), p = alloc();
            mov(t, loadL(l).r);
            emit(OP_ADDR, p, t);
            emit(OP_READ, p, -1, 0, l.t->id);
            storeL(l, t);
        }
        changed(x);
        F->top = save;
    }
    Val assign(ExprP e) {
        ExprP l = e->a[0], r = e->a[1];
        if (constRoot(l)) constError(l);
        if (l->kind == Ex::Index && isNd(typeOf(l->a[0], nullptr))) return ndAssign(e);
        if (e->text == "=") {
            if (l->kind == Ex::Name) if (Local* v = findLocal(l->text)) if (!v->mem) {
                if (v->t->k == K::Foreign || r->kind == Ex::Ternary) { int t = alloc(); into(r, v->t, t); mov(v->r, t); }
                else into(r, v->t, v->r);
                changed(l);
                return {v->t, v->r, false};
            }
            // The target type is needed to evaluate the right side; C++17 evaluates the right side first.
            Type* t = lvalType(l);
            int v = alloc();
            into(r, t, v);
            LVal lv = lval(l);
            at = e->pos;
            storeL(lv, v);
            changed(l);
            return {t, v, false};
        }
        std::string o = e->text.substr(0, e->text.size() - 1);
        Val b = expr(r);
        LVal lv = lval(l);
        Val a = loadL(lv);
        at = e->pos;
        if (custom(lv.t) || custom(b.t)) {
            if (Val v = tryOperator(e->text, {l, r}, {a, b}, e->pos); v.t) { changed(l); return {lv.t, a.r, false}; }
            if (Val v = userBinary(o, l, r, a, b, e->pos); v.t) { v = own(convert(v, lv.t, e->pos)); storeL(lv, v.r); changed(l); return {lv.t, v.r, false}; }
        }
        if (isPy(lv.t)) { Val v = pyBinary(o, a, b, e->pos, true); storeL(lv, v.r); changed(l); return v; }
        if (lv.t->k == K::String && o == "+") {
            if (b.t->k == K::Json || isPy(b.t)) b = convert(b, tString, r->pos);
            if (b.t->k == K::Char) emit(OP_APPEND, a.r, b.r, 0, 1);
            else if (b.t->k == K::String) emit(OP_APPEND, a.r, b.r, 0, 0);
            else mismatch(b.t, tString, r->pos);
            changed(l);
            return {lv.t, a.r, false};
        }
        Val v = convert(arith(o, a, b, e->pos, lv.k == LVal::Reg && b.r != lv.r ? lv.r : -1), lv.t, e->pos);
        storeL(lv, v.r);
        changed(l);
        return {lv.t, v.r, false};
    }
    Type* lvalType(ExprP e) {
        size_t n = F->f->code.size();
        int top = F->top;
        size_t jumps = F->tryJumps.size();
        Type* t = lval(e).t;
        F->f->code.resize(n);
        F->tryJumps.resize(jumps);
        F->top = top;
        return t;
    }

    // ---------- construction ----------
    Val init(ExprP e, Type* want, int dst) {
        if (e->type && (e->type->name == "greater" || e->type->name == "less" || e->type->name == "std::greater" || e->type->name == "std::less")) {  // sort(v, greater<int>())
            if (!e->a.empty()) fail(e->pos, "greater<T>() 형태로 쓰세요");
            auto l = std::make_shared<Expr>(), x = std::make_shared<Expr>();
            auto ty = std::make_shared<TypeNode>();
            ty->pos = e->pos;
            ty->name = "auto";
            if (!e->type->args.empty()) ty = e->type->args[0];
            else if (!want) fail(e->pos, "greater<T>() 처럼 타입을 쓰세요");
            l->kind = Ex::Lambda; l->pos = e->pos;
            l->params = {{ty, "a", e->pos, nullptr}, {ty, "b", e->pos, nullptr}};
            x->kind = Ex::Binary; x->pos = e->pos; x->text = e->type->name.find("greater") != std::string::npos ? ">" : "<";
            x->a = {nameExpr("a", e->pos), nameExpr("b", e->pos)};
            l->body = std::make_shared<Stmt>();
            l->body->kind = St::Block; l->body->pos = e->pos;
            auto r = std::make_shared<Stmt>();
            r->kind = St::Return; r->pos = e->pos; r->expr = x;
            l->body->body.push_back(r);
            return lambda(l, want);
        }
        Type* t = e->type ? (e->type->name == "auto" ? want : resolve(e->type.get(), F->m)) : want;
        if (!t) fail(e->pos, "{...}의 타입을 알 수 없습니다. 타입 이름을 앞에 쓰세요");
        if (isNd(t) && !e->type) return ndLiteral(e, t);
        if (isPy(t) && (!e->type || e->braces)) return pyLiteral(e, t);
        if (e->type && !e->braces) return construct(t, e->a, e->pos, dst);
        return braces(t, e->a, e->pos, dst);
    }
    Val braces(Type* t, std::vector<ExprP> a, Pos pos, int dst) {
        if (t->k == K::Struct) if (Val v = structNew(t, a, pos); v.t) return v;
        int save = F->top;
        if (t->k == K::Struct) {
            if (a.size() > t->fields.size()) fail(pos, t->name + "의 멤버는 " + std::to_string(t->fields.size()) + "개인데 값이 " + std::to_string(a.size()) + "개입니다");
            int base = F->top;
            for (size_t i = 0; i < a.size(); i++) { int r = alloc(); into(a[i], t->fields[i], r); F->top = r + 1; }
            at = pos;
            F->top = save;
            int r = dstOr(dst);
            emit(OP_NEWSTRUCT, r, base, (int)a.size(), t->id);
            return {t, r, true};
        }
        if (t->k == K::Vector) {
            int base = F->top;
            for (size_t i = 0; i < a.size(); i++) { int r = alloc(); into(a[i], t->elem, r); F->top = r + 1; }
            at = pos;
            F->top = save;
            int r = dstOr(dst);
            emit(OP_NEWVEC, r, base, (int)a.size(), t->id);
            if (t->name == "priority_queue") callNat("pq.make", {r}, tVoid);
            return {t, r, true};
        }
        if (t->k == K::Set) {
            int m = alloc();
            emit(OP_DEFAULT, m, 0, 0, t->id);
            for (auto& x : a) {
                int k = alloc();
                into(x, t->key, k);
                callNat("set.insert", {m, k}, tBool);
                F->top = m + 1;
            }
            return {t, m, true};
        }
        if (t->k == K::Map) {
            int m = alloc();
            emit(OP_DEFAULT, m, 0, 0, t->id);
            for (auto& x : a) {
                if (x->kind != Ex::Init || x->a.size() != 2) fail(x->pos, "map은 {{키, 값}, ...} 형태로 초기화하세요");
                int v = alloc(), p = alloc();
                into(x->a[1], t->elem, v);
                int k = shared(x->a[0], t->key).r;
                emit(OP_MAPADDR, p, m, k);
                emit(OP_STORE, p, v);
                F->top = m + 1;
            }
            return {t, m, true};
        }
        if (t->k == K::Json) {
            int j = callNat(a.empty() || a[0]->kind == Ex::Init ? "json.object" : "json.array", {}, t).r;
            for (auto& x : a) {
                if (x->kind == Ex::Init && x->a.size() == 2) {
                    int k = shared(x->a[0], tString).r;
                    int v = convert(expr(x->a[1], tJson), tJson, x->pos).r;
                    callNat("json.setk", {j, k, v}, tVoid);
                } else callNat("json.push", {j, convert(expr(x, tJson), tJson, x->pos).r}, tVoid);
                F->top = j + 1;
            }
            return {t, j, true};
        }
        if ((big(t) || isNumber(t)) && a.size() == 1) return construct(t, a, pos, dst);
        if (a.size() == 1 && t->k != K::Foreign && t->k != K::Error && t->k != K::Enum) return own(convert(expr(a[0], t), t, pos), dst);
        return construct(t, a, pos, dst);
    }
    FuncSym* defaultCtor(StructSym* s) { for (auto* c = s->ctors; c; c = c->next) if (!c->required()) return c; return nullptr; }
    void needDefault(Type* t, Pos pos) {
        if (t->k != K::Struct || !structOf.count(t) || !structOf[t]->ctors || defaultCtor(structOf[t])) return;
        fail(pos, t->name + "에는 기본 생성자가 없습니다. 인자를 넘기세요: " + signatureText(structOf[t]->ctors));
    }
    std::string signatureText(FuncSym* f) {
        std::string s = f->d->name + "(";
        for (size_t i = 0; i < f->params.size(); i++) s += (i ? ", " : "") + f->params[i]->str() + (f->ref[i] == '&' ? "&" : "");
        return s + ")";
    }
    // Copies and constructors; no type back means a plain aggregate.
    Val structNew(Type* t, std::vector<ExprP>& a, Pos pos) {
        auto* s = structOf.count(t) ? structOf[t] : nullptr;
        if (a.size() == 1 && !untyped(a[0])) {
            bool byRef = false;
            for (auto* c = s ? s->ctors : nullptr; c; c = c->next) byRef |= !c->ref.empty() && c->ref[0] == '&';
            if (!byRef) {
                Val v = expr(a[0], s && s->ctors ? nullptr : t->fields.empty() ? nullptr : t->fields[0]);
                if (v.t == t) return own(v);
                if (v.t->k == K::Void) fail(a[0]->pos, "이 식은 값이 없습니다 (void)");
                a[0] = done(v, a[0]->pos);
            }
        }
        if (!s || !s->ctors) return {};
        if (a.empty()) needDefault(t, pos);
        return construct1(t, choose(s->ctors, a, pos), a, pos);
    }
    Val construct1(Type* t, FuncSym* ctor, const std::vector<ExprP>& a, Pos pos) {
        int r = alloc();
        at = pos;
        emit(OP_NEWSTRUCT, r, 0, 0, t->id);
        callOne(ctor, a, pos, r, true);
        F->top = r + 1;
        return {t, r, true};
    }
    // struct with operator()(a, b) used where a function is expected
    Val functor(Val v, Type* to, Pos pos) {
        int r = alloc();
        mov(r, own(v).r);
        F->locals.push_back({"#f", v.t, r});
        auto l = std::make_shared<Expr>(), c = std::make_shared<Expr>();
        l->kind = Ex::Lambda; l->pos = pos; l->capture = '=';
        c->kind = Ex::Call; c->pos = pos;
        c->a = {nameExpr("#f", pos)};
        for (size_t i = 0; i < to->fields.size(); i++) {
            auto ty = std::make_shared<TypeNode>();
            ty->pos = pos;
            ty->name = "auto";
            std::string n = "#" + std::to_string(i);
            l->params.push_back({ty, n, pos, nullptr});
            c->a.push_back(nameExpr(n, pos));
        }
        l->body = std::make_shared<Stmt>();
        l->body->kind = St::Block; l->body->pos = pos;
        auto st = std::make_shared<Stmt>();
        st->kind = to->elem->k == K::Void ? St::Expr : St::Return; st->pos = pos; st->expr = c;
        l->body->body.push_back(st);
        Val f = lambda(l, to);
        F->locals.pop_back();
        return f;
    }
    // T(args) and `T name(args)`
    Val construct(Type* t, const std::vector<ExprP>& a, Pos pos, int dst) {
        at = pos;
        if (t->k == K::Foreign) {
            std::vector<FArg> as;
            for (auto& x : a) as.push_back(foreignArg(x));
            return foreignMake(t, as, pos);
        }
        if (isPy(t)) {
            if (a.size() > 1) fail(pos, "python.Value(값) 형태로 쓰세요");
            return a.empty() ? constI(0, t, dst) : convert(expr(a[0], t), t, pos);
        }
        if (t->k == K::Native) return nativeNew(t, a, pos);
        if (t->k == K::Error && a.size() == 1) {
            Val m = expr(a[0], tString);
            if (m.t == tError || m.t->k == K::Null) return {tError, m.r, true};
            int r = alloc();
            mov(r, own(convert(m, tString, a[0]->pos), r).r);
            return {tError, r, true};
        }
        if (a.empty()) { needDefault(t, pos); int r = dstOr(dst); emit(OP_DEFAULT, r, 0, 0, t->id); return {t, r, true}; }
        if (a.size() == 1 && (t->k == K::Enum || (num(t) && !untyped(a[0]) && typeOf(a[0], nullptr)->k == K::Enum))) {  // explicit conversion
            Val v = expr(a[0]);
            if (v.t == t) return v;
            if (v.t->k == K::Enum) v.t = tInt;
            if (!num(v.t)) mismatch(v.t, t, pos);
            if (t->k != K::Enum) return convert(v, t, pos, dst);
            v = convert(v, tInt, pos, dst);
            v.t = t;
            return v;
        }
        if (a.size() == 1 && !untyped(a[0]) && numeric(t)) {  // explicit conversions to and from bigint
            Type* u = typeOf(a[0], big(t) ? nullptr : t);
            if (isNumber(t) && (u->k == K::String || big(u))) { int r = expr(a[0], t).r; at = pos; return callNat(big(u) ? "num.fromb" : "num.parse", {r}, tNum); }
            if (big(t) && isNumber(u)) { int r = expr(a[0]).r, k = constI(u->id, tInt, -1).r; at = pos; return callNat("num.tob", {r, k}, tBig); }
            if (big(t) && u->k == K::String) { int r = expr(a[0]).r; at = pos; return callNat("big.parse", {r}, tBig); }
            if (big(t) && u->k == K::Double) { int r = expr(a[0]).r, k = constI(u->id, tInt, -1).r; at = pos; return callNat("big.fromd", {r, k}, tBig); }
            if (big(u) && num(t)) {
                int r = expr(a[0], t).r;
                at = pos;
                if (t->k == K::Bool) return callNat("big.bool", {r}, tBool);
                if (t->k == K::Double) return convert(callNat("big.tod", {r}, tDouble), t, pos);
                return callNat("big.toi", {r, constI(t->id, tInt, -1).r}, t);
            }
        }
        if (Val v = fromRange(t, a, pos); v.t) return v;
        if (t->k == K::Set || (t->k == K::Vector && !seq(t))) {
            Type* u = a.size() == 1 && !untyped(a[0]) ? typeOf(a[0], nullptr) : nullptr;
            if (u && u == t) return own(expr(a[0]), dst);
            if (u && u == t->cmpT) { int r = dstOr(dst); emit(OP_DEFAULT, r, 0, 0, t->id); return {t, r, true}; }  // the comparison object carries no state
            fail(pos, t->str() + "을(를) 이렇게 만들 수 없습니다. {값, ...} 또는 (v.begin(), v.end()) 를 쓰세요");
        }
        if (t->k == K::Vector) {
            Val n = expr(a[0]);
            if (n.t == t && a.size() == 1) return own(n, dst);
            if (!num(n.t) && !isNumber(n.t)) fail(a[0]->pos, n.t->str() + "에서 " + t->str() + "을(를) 만들 수 없습니다. " + t->str() + "(v.begin(), v.end()) 를 쓰세요");
            if (a.size() > 2) fail(pos, "vector<T>(크기) 또는 vector<T>(크기, 값) 형태로 쓰세요");
            int nr = convert(n, tLong, a[0]->pos).r, v = alloc(), f = alloc();
            if (a.size() == 1) needDefault(t->elem, pos);
            if (a.size() == 2) into(a[1], t->elem, f);
            else emit(OP_DEFAULT, f, 0, 0, t->elem->id);
            emit(OP_DEFAULT, v, 0, 0, t->id);
            at = pos;
            callNat("vector.resize", {v, nr, f}, tVoid);
            return {t, v, true};
        }
        if (t->k == K::Channel) {
            if (a.size() != 1) fail(pos, "channel<T>(크기) 형태로 쓰세요");
            int n = shared(a[0], tInt).r, r = alloc();
            emit(OP_NEWCHAN, r, n, 0, t->id);
            return {t, r, true};
        }
        if (t->k == K::String && a.size() == 2) return callNat("string.fill", {shared(a[0], tLong).r, shared(a[1], tChar).r}, tString);
        if (t->k == K::Struct) return braces(t, a, pos, dst);
        if (a.size() != 1) fail(pos, t->str() + "을(를) 이렇게 만들 수 없습니다");
        return own(convert(expr(a[0], t), t, a[0]->pos), dst);
    }
    // set<int> s(v.begin(), v.end());
    Val fromRange(Type* t, const std::vector<ExprP>& a, Pos pos) {
        auto is = [&](ExprP e, const char* n) { return e->kind == Ex::Call && e->a.size() == 1 && e->a[0]->kind == Ex::Member && e->a[0]->text == n; };
        if (a.size() != 2) return {};
        bool back = is(a[0], "rbegin") && is(a[1], "rend");
        if (!back && !(is(a[0], "begin") && is(a[1], "end"))) return {};
        Val v = expr(a[0]->a[0]->a[0]);
        Type* u = v.t;
        if (u->k == K::Foreign) return {};
        Type* from = u->k == K::String ? tChar : seq(u) ? u->elem : u->k == K::Set ? u->key : u->k == K::Map ? pairOf(u->key, u->elem) : nullptr;
        Type* to = t->k == K::String ? tChar : t->k == K::Vector ? t->elem : t->k == K::Set ? t->key : t->k == K::Map ? pairOf(t->key, t->elem) : nullptr;
        if (!from || from != to) fail(pos, u->str() + "의 원소로 " + t->str() + "을(를) 만들 수 없습니다. 원소 타입이 같아야 합니다");
        int r = alloc();
        emit(OP_DEFAULT, r, 0, 0, t->id);
        at = pos;
        callNat("collect", {r, v.r, constI(u->id, tInt, -1).r, constI(back, tBool, -1).r, constI(from->id, tInt, -1).r}, tVoid);
        F->top = std::max(F->top, r + 1);
        return {t, r, true};
    }
    Val nativeNew(Type* t, const std::vector<ExprP>& a, Pos pos) {
        StructSym* s = structOf[t];
        auto it = s->methods.find("init");
        if (it == s->methods.end()) fail(pos, t->name + "은(는) 직접 만들 수 없습니다");
        FuncSym* f = it->second;
        FuncSym* addM = findMethod(t, "add");
        size_t n = std::min(a.size(), f->params.size());
        // Row(a, b, ...) : arguments beyond the constructor's own are added as children
        if (a.size() > f->params.size() && !addM) fail(pos, "인자가 너무 많습니다");
        Val o = callSym(f, std::vector<ExprP>(a.begin(), a.begin() + n), pos, -1, false);
        o.t = t;
        for (size_t i = n; i < a.size(); i++) {
            int save = F->top;
            callSym(addM, {a[i]}, pos, o.r, true);
            F->top = save;
        }
        return o;
    }
    Val newExpr(ExprP e) {
        Type* t = resolve(e->type.get(), F->m);
        if (t->k == K::Native) return nativeNew(t, e->a, e->pos);
        if (t->k == K::Foreign) {
            std::vector<FArg> as;
            std::string s = foreignList(e->a, 0, as);
            return foreign("new " + t->name + "(" + s + ")", as, e->pos);
        }
        if (t->k != K::Struct) fail(e->pos, "new는 struct에만 쓸 수 있습니다. " + t->str() + "은(는) 그냥 변수로 선언하세요");
        Val v = braces(t, e->a, e->pos, -1);
        return {compose(K::Pointer, t), v.r, true};
    }

    // ---------- lambdas ----------
    static void names(const ExprP& e, std::set<std::string>& out, bool onlyRef) {
        if (!e) return;
        if (e->kind == Ex::Lambda) {
            bool r = onlyRef && e->capture != '&';
            std::set<std::string> in;
            names(e->body, in, r);
            out.insert(in.begin(), in.end());
            return;
        }
        if (e->kind == Ex::Name && !onlyRef) out.insert(e->text);
        for (auto& x : e->a) names(x, out, onlyRef);
    }
    static void names(const StmtP& s, std::set<std::string>& out, bool onlyRef) {
        if (!s) return;
        for (auto& x : s->body) names(x, out, onlyRef);
        for (auto* x : {&s->init, &s->cond, &s->then, &s->other}) names(*x, out, onlyRef);
        for (auto* x : {&s->expr, &s->expr2, &s->step}) names(*x, out, onlyRef);
        for (auto& x : s->args) names(x, out, onlyRef);
        for (auto& c : s->cases) {
            names(c.chan, out, onlyRef);
            names(c.value, out, onlyRef);
            names(c.body, out, onlyRef);
            if (!c.name.empty() && !onlyRef) out.insert(c.name);
        }
    }
    // Names used inside [&] lambdas: those variables live in heap cells.
    static void collectBoxed(const StmtP& body, std::set<std::string>& out) { names(body, out, true); }

    Val lambda(ExprP e, Type* want) {
        if (want && want->k != K::Func) want = nullptr;
        if (want && want->fields.size() != e->params.size())
            fail(e->pos, "이 자리의 함수는 인자가 " + std::to_string(want->fields.size()) + "개여야 하는데 " + std::to_string(e->params.size()) + "개입니다");
        std::set<std::string> used;
        names(e->body, used, false);
        used.insert("this");
        struct Cap { Local* from; bool byRef; };
        std::vector<Cap> caps;
        std::set<std::string> seen;
        if (e->capture) for (size_t i = F->locals.size(); i--;) {
            Local& l = F->locals[i];
            if (l.name.empty() || !used.count(l.name) || !seen.insert(l.name).second) continue;
            caps.push_back({&l, e->capture == '&' && l.mem && l.name != "this"});
        }
        if (caps.size() > 60) fail(e->pos, "람다가 변수를 너무 많이 캡처합니다");
        int base = F->top;
        for (auto& c : caps) {
            int r = alloc();
            if (c.byRef) mov(r, c.from->r);
            else if (c.from->name == "this") { if (c.from->mem) emit(OP_LOAD, r, c.from->r); else mov(r, c.from->r); }
            else {
                Val v{c.from->t, c.from->r, false};
                if (c.from->mem) { emit(OP_LOAD, r, c.from->r); v.r = r; }
                mov(r, own(v, r).r);
            }
        }
        auto* fn = new Function;
        fn->name = F->f->name + "::람다";
        int index = (int)P->funcs.size();
        P->funcs.push_back(fn);
        Fn in;
        in.f = fn; in.parent = F; in.m = F->m; in.self = e->capture ? F->self : nullptr; in.capture = e->capture;
        std::vector<Type*> ps;
        std::vector<bool> refs;
        for (size_t i = 0; i < e->params.size(); i++) {
            auto& p = e->params[i];
            ps.push_back(p.type->name == "auto" && want ? want->fields[i] : value(p.type.get(), F->m, true));
            refs.push_back(p.type->ref && !p.type->isConst);
            if (want && want->fields[i] != ps[i]) fail(p.pos, "매개변수 타입은 " + want->fields[i]->str() + "이어야 합니다");
            if (want && (want->fieldNames[i] == "&") != refs[i]) fail(p.pos, want->fieldNames[i] == "&" ? "참조(&) 매개변수여야 합니다" : "여기에는 참조(&)를 쓸 수 없습니다. const T&나 값으로 받으세요");
        }
        if (e->retType) in.ret = resolve(e->retType.get(), F->m);
        else if (want) in.ret = want->elem;
        else in.deduce = true;
        Fn* outer = F;
        Pos saveAt = at;
        F = &in;
        collectBoxed(e->body, in.boxed);
        pushScope();
        for (size_t i = 0; i < ps.size(); i++) {
            int r = alloc();
            Local* l = declareLocal(e->params[i].name, ps[i], r, e->params[i].pos);
            l->mem = l->isRef = refs[i];
            l->isConst = e->params[i].type->isConst;
            l->shared = l->isConst && e->params[i].type->ref;
        }
        for (auto& c : caps) {
            int r = alloc();
            bool clash = false;
            for (auto& p : e->params) clash |= p.name == c.from->name;
            in.locals.push_back({clash ? "" : c.from->name, c.from->t, r});
            Local& l = in.locals.back();
            l.mem = l.isRef = c.byRef;
            l.watch = c.byRef && c.from->watch;
            l.isConst = !c.byRef || c.from->isConst;
            l.captured = !c.byRef;
            l.shared = true;
        }
        fn->nparams = (int)(ps.size() + caps.size());
        for (int i = 0; i < fn->nparams; i++) {
            Local& l = in.locals[i];
            if (!l.mem && !l.name.empty() && l.name != "this" && in.boxed.count(l.name)) { emit(OP_BOX, l.r, l.r); l.mem = true; }
        }
        body(e->body);
        Type* ret = in.ret ? in.ret : tVoid;
        F = outer;
        at = saveAt;
        F->top = base;
        int r = alloc();
        emit(OP_CLOSURE, r, base, (int)caps.size(), index);
        return {func(ret, ps, refs), r, true};
    }
    void body(const StmtP& b) {
        pushScope();
        for (auto& s : b->body) stmt(s);
        popScope();
        if (!F->ret || F->ret->k == K::Void) emit(OP_RET);
        else if (F->f->name == "main" && !F->parent) { emit(OP_CONSTI, 0); emit(OP_RET); }
        else { at = b->pos; emit(OP_NORETURN, 0, 0, 0, str(F->f->name)); emit(OP_RET); }
        F->f->nregs = std::max(F->f->nregs, F->f->nparams + 2);
    }

    // ---------- calls ----------
    FuncSym* findMethod(Type* t, const std::string& n) {
        for (auto* s = structOf.count(t) ? structOf[t] : nullptr; s; s = s->base) {
            auto it = s->methods.find(n);
            if (it != s->methods.end()) return it->second;
        }
        return nullptr;
    }
    void arg(ExprP x, Type* t, char ref) {
        int r = alloc();
        if (ref == '&') {
            if (constRoot(x)) constError(x);
            LVal l = lval(x);
            if (l.t != t) fail(x->pos, "참조로 넘기려면 타입이 같아야 합니다: " + t->str() + "& 자리에 " + l.t->str());
            mov(r, addressOf(l, x->pos));
        } else if (ref == 'c') mov(r, shared(x, t).r);
        else into(x, t, r);
        F->top = r + 1;
    }
    // An argument whose type depends on the parameter it goes to.
    static bool untyped(ExprP e) { return e->kind == Ex::Lambda || (e->kind == Ex::Init && (!e->type || e->type->name == "greater" || e->type->name == "less")); }
    FuncSym* implicitCtor(ExprP x, Type* from, Type* to) {
        for (auto* c = structOf[to]->ctors; c; c = c->next)
            if (!c->d->isExplicit && !c->params.empty() && c->required() <= 1 && rank(x, from, c->params[0], c->ref[0], false) >= 0) return c;
        return nullptr;
    }
    // How well an argument fits a parameter: 0 exactly, then promotion, conversion, user conversion; -1 not at all. from is null for untyped ones.
    int rank(ExprP x, Type* from, Type* to, char ref, bool user = true) {
        if (ref == '&') {
            bool lv = x->kind == Ex::Name || x->kind == Ex::Member || x->kind == Ex::Index || (x->kind == Ex::Unary && x->text == "*") || x->kind == Ex::Call;
            return from == to && lv && !constRoot(x) ? 0 : -1;
        }
        if (!from) {
            if (x->kind == Ex::Lambda) return to->k == K::Func && to->fields.size() == x->params.size() ? 1 : -1;
            if (x->type) return to->k == K::Func ? 1 : -1;
            return (to->isObj() && to != tString) || isNd(to) ? 1 : to->k == K::Json || isPy(to) ? 2 : -1;
        }
        if (from == to) return 0;
        if (num(from) && num(to) && to->k != K::Enum) return (from->k == K::Double ? to == tDouble : to == promote(from)) ? 1 : 2;
        if (big(to) && integral(from)) return 2;
        if (isNumber(to) && num(from)) return 2;
        if (isNumber(from) && num(to) && to->k != K::Enum) return to == tDouble ? 1 : 2;
        if (from->k == K::Null) return to->k == K::Pointer || to->k == K::Func || to->k == K::Native || to->k == K::Error ? 1 : -1;
        if (from->k == K::Native && derives(from, to)) return 1;
        if ((isNd(to) && toNd(from)) || (isNd(from) && fromNd(to))) return 4;
        if (isPy(to) || isPy(from)) return (isPy(to) ? pyable(from, false) : pyable(to, true)) ? 4 : -1;
        if (from->k == K::Foreign || to->k == K::Foreign) return 3;
        if (to->k == K::Json) return from->isObj() || numeric(from) ? 3 : -1;
        if (from->k == K::Json) return numeric(to) || to->isObj() ? 3 : -1;
        if (user && to->k == K::Struct && structOf.count(to) && implicitCtor(x, from, to)) return 4;
        return -1;
    }
    struct Cand { FuncSym* f; bool member; };  // member: the first argument is the object itself
    // Evaluates every argument once (they come back as Done), except where a reference or an untyped argument needs the original.
    FuncSym* choose(FuncSym* head, std::vector<ExprP>& args, Pos pos) {
        if (!head->next) return head;
        std::vector<Cand> cs;
        for (auto* f = head; f; f = f->next) cs.push_back({f, false});
        std::vector<Type*> ts;
        for (size_t i = 0; i < args.size(); i++) {
            auto& x = args[i];
            bool byRef = false;
            for (auto& c : cs) byRef |= i < c.f->ref.size() && c.f->ref[i] == '&';
            if (untyped(x)) { ts.push_back(nullptr); continue; }
            if (byRef) { ts.push_back(typeOf(x, nullptr)); continue; }
            Val v = expr(x);
            if (v.t->k == K::Void) fail(x->pos, "이 식은 값이 없습니다 (void)");
            ts.push_back(v.t);
            x = done(v, x->pos);
        }
        int k = pick(cs, args, ts, pos, head->d->name);
        if (k < 0) {
            std::string got;
            for (auto* t : ts) got += (got.empty() ? "" : ", ") + (t ? t->str() : std::string("{...}"));
            fail(pos, "'" + head->d->name + "'에 (" + got + ")을(를) 받는 것이 없습니다. 있는 것: " + listOf(cs));
        }
        return cs[k].f;
    }
    std::string listOf(const std::vector<Cand>& cs) { std::string s; for (auto& c : cs) s += (s.empty() ? "" : ", ") + signatureText(c.f); return s; }
    int pick(const std::vector<Cand>& cs, const std::vector<ExprP>& args, const std::vector<Type*>& ts, Pos pos, const std::string& name) {
        std::vector<std::vector<int>> score(cs.size());
        std::vector<int> ok;
        for (size_t c = 0; c < cs.size(); c++) {
            FuncSym* f = cs[c].f;
            size_t off = cs[c].member ? 1 : 0, n = args.size() - off;
            if (n > f->params.size() || n < f->required()) continue;
            bool fine = true;
            for (size_t i = 0; fine && i < args.size(); i++) {
                int r = i < off ? 0 : rank(args[i], ts[i], f->params[i - off], f->ref[i - off]);
                fine = r >= 0;
                score[c].push_back(r);
            }
            if (fine) ok.push_back((int)c);
        }
        for (int c : ok) {
            bool best = true;
            for (int o : ok) if (o != c) {
                bool noWorse = true, better = false;
                for (size_t i = 0; i < args.size(); i++) { noWorse &= score[c][i] <= score[o][i]; better |= score[c][i] < score[o][i]; }
                best &= noWorse && better;
            }
            if (best) return c;
        }
        if (ok.empty()) return -1;
        std::vector<Cand> amb;
        for (int c : ok) amb.push_back(cs[c]);
        fail(pos, "'" + name + "' 호출이 애매합니다. 후보: " + listOf(amb));
    }
    // User-defined operator for already evaluated operands; an operand without a type is still to be evaluated. No type back: there is none.
    Val tryOperator(const std::string& o, std::vector<ExprP> es, std::vector<Val> vs, Pos pos) {
        std::string n = "operator" + o;
        std::vector<Cand> cs;
        if (vs[0].t->k == K::Struct) for (auto* f = findMethod(vs[0].t, n); f; f = f->next) cs.push_back({f, true});
        for (auto* m : order) {
            auto it = m->syms.find(n);
            if (it != m->syms.end() && it->second.f && (m == F->m || !it->second.priv)) for (auto* f = it->second.f; f; f = f->next) cs.push_back({f, false});
        }
        // x++ calls the prefix version unless the postfix one, with its extra int, is all there is
        if (cs.empty()) return {};
        std::vector<ExprP> args;
        std::vector<Type*> ts;
        for (size_t i = 0; i < es.size(); i++) {
            if (!vs[i].t && !untyped(es[i])) vs[i] = expr(es[i]);
            ts.push_back(vs[i].t);
            args.push_back(es[i]);
        }
        int k = pick(cs, args, ts, pos, n);
        if (k < 0) return {};
        FuncSym* f = cs[k].f;
        size_t off = cs[k].member ? 1 : 0;
        for (size_t i = 0; i < args.size(); i++) if (vs[i].t && (i < off || f->ref[i - off] != '&')) args[i] = done(vs[i], es[i]->pos);
        int self = off ? vs[0].r : -1;
        return callOne(f, std::vector<ExprP>(args.begin() + off, args.end()), pos, self, off);
    }
    // Built-in modules may declare variants of a native as name__2, name__3 ...; pick by argument types.
    FuncSym* overload(FuncSym* f, const std::vector<ExprP>& args) {
        if (f->native.empty()) return f;
        auto sibling = [&](int k) -> FuncSym* {
            std::string n = f->d->name + "__" + std::to_string(k);
            if (f->self) return findMethod(f->self, n);
            auto it = f->m->syms.find(n);
            return it == f->m->syms.end() ? nullptr : it->second.f;
        };
        if (!sibling(2)) return f;
        std::vector<Type*> ts;
        for (auto& a : args) ts.push_back(a->kind == Ex::Init && !a->type ? nullptr : typeOf(a, nullptr));
        int k = 1;
        for (FuncSym* c = f; c; c = sibling(++k)) {
            bool ok = args.size() <= c->params.size();
            for (size_t i = 0; ok && i < ts.size(); i++) ok = !ts[i] ? (c->params[i]->isObj() && c->params[i] != tString) || isNd(c->params[i])
                                                                       : ts[i] == c->params[i] || (num(ts[i]) && num(c->params[i])) || (isNd(c->params[i]) && toNd(ts[i])) || (isNd(ts[i]) && fromNd(c->params[i]));
            if (ok) return c;
        }
        return f;
    }
    Val callSym(FuncSym* f, std::vector<ExprP> args, Pos pos, int self, bool hasSelf) {
        if (f->native.empty()) f = choose(f, args, pos);
        else f = overload(f, args);
        return callOne(f, args, pos, self, hasSelf);
    }
    // A default argument sees the names of the file the function is in, not those of the caller.
    void defaultArg(FuncSym* f, size_t i) {
        auto locals = std::move(F->locals);
        auto scopes = std::move(F->scopes);
        F->locals.clear();
        F->scopes = {0};
        Module* m = std::exchange(F->m, f->m);
        StructSym* self = std::exchange(F->self, nullptr);
        arg(f->d->params[i].def, f->params[i], f->ref[i]);
        F->locals = std::move(locals);
        F->scopes = std::move(scopes);
        F->m = m;
        F->self = self;
    }
    Val callOne(FuncSym* f, const std::vector<ExprP>& args, Pos pos, int self, bool hasSelf) {
        const std::string& nm = f->d->name;
        size_t np = f->params.size(), need = f->required();
        if (args.size() > np || (args.size() < need && f->native.empty()))
            fail(pos, nm + "은(는) 인자가 " + std::to_string(need) + (need < np ? "~" + std::to_string(np) : "") + "개 필요한데 " + std::to_string(args.size()) + "개를 받았습니다");
        int base = F->top;
        if (hasSelf) { int r = alloc(); mov(r, self); }
        for (size_t i = 0; i < np; i++) {
            if (i < args.size()) arg(args[i], f->params[i], f->ref[i]);
            else if (f->native.empty()) defaultArg(f, i);
            else { int r = alloc(); emit(OP_DEFAULT, r, 0, 0, f->params[i]->id); }
        }
        if (F->top == base) alloc();
        at = pos;
        if (!f->native.empty()) emitNat(base, F->top - base, nat(f->native));
        else emit(OP_CALL, base, 0, 0, f->index);
        F->top = base + 1;
        if (f->retRef) {
            int r = alloc();
            emit(OP_LOAD, r, base);
            return {f->ret, r, false, base};
        }
        return {f->ret, base, true};
    }
    Val callValue(Val f, const std::vector<ExprP>& args, Pos pos) {
        if (f.t->k == K::Struct) if (FuncSym* m = findMethod(f.t, "operator()")) return callSym(m, args, pos, f.r, true);
        if (isPy(f.t)) return pyCall(f, "", args, pos);
        if (f.t->k != K::Func) fail(pos, f.t->str() + "은(는) 호출할 수 없습니다");
        if (args.size() != f.t->fields.size()) fail(pos, "인자가 " + std::to_string(f.t->fields.size()) + "개 필요한데 " + std::to_string(args.size()) + "개를 받았습니다");
        int keep = alloc();
        mov(keep, f.r);
        int base = F->top;
        for (size_t i = 0; i < args.size(); i++) arg(args[i], f.t->fields[i], f.t->fieldNames[i] == "&" ? '&' : 0);
        if (args.empty()) alloc();
        at = pos;
        emit(OP_CALLV, base, keep, (int)args.size());
        F->top = base + 1;
        return {f.t->elem, base, true};
    }
    // math::sqrt and the like are the functions that also work without the import.
    static bool sharedMath(const std::string& n) {  // names of math that are there without it
        static const std::set<std::string> ids = {"sqrt", "floor", "ceil", "round", "sin", "cos", "tan", "asin", "acos", "atan", "exp", "log", "log2", "log10", "fabs",
                                                  "pow", "atan2", "hypot", "fmod", "abs", "min", "max", "clamp", "gcd", "lcm"};
        return ids.count(n);
    }
    bool mathShared(const std::string& n) {
        size_t c = n.rfind("::");
        if (c == std::string::npos || !sharedMath(n.substr(c + 2))) return false;
        auto it = F->m->named.find(n.substr(0, c));
        return it != F->m->named.end() && it->second->builtin && it->second->name == "math";
    }
    Val call(ExprP e) {
        ExprP c = e->a[0];
        std::vector<ExprP> args(e->a.begin() + 1, e->a.end());
        if (c->kind == Ex::Member) return method(e, c, args);
        if (c->kind == Ex::Name && !findLocal(c->text)) {
            const std::string n = full(c->text, F->m);
            if (F->self) {
                if (FuncSym* f = findMethod(F->self->t, n)) return callSym(f, args, e->pos, selfReg(), true);
                if (!fieldOfSelf(n).empty()) return callValue(expr(c), args, e->pos);
            }
            if (Val v; mathShared(n) && builtin(n.substr(n.rfind(':') + 1), e, args, v)) return v;
            Sym* s = lookup(n, F->m, c->pos);
            if (s && s->f) return callSym(s->f, args, e->pos, -1, false);
            if (s && s->s) return construct(s->s->t, args, e->pos, -1);
            if (s && (s->alias || s->en) && !s->isVal) {
                TypeNode ty;
                ty.pos = c->pos;
                ty.name = n;
                return construct(resolve(&ty, F->m), args, e->pos, -1);
            }
            if (!s) {
                Val v;
                bool std = n.rfind("std::", 0) == 0;
                bool cinLine = (n == "std::getline" && !args.empty() && isStream(args[0], "cin")) || n == "std::to_string";
                if ((!std || !F->m->foreign || cinLine) && builtin(cinLine || std ? n.substr(5) : n, e, args, v)) return v;
                if (F->m->foreign) {
                    std::vector<FArg> as;
                    std::string l = foreignList(args, 0, as);
                    return foreign(n + "(" + l + ")", as, e->pos);
                }
                if (std::string(modulePrelude("math")).find(" " + n + "(") != std::string::npos) fail(c->pos, "'" + n + "'은(는) math 모듈에 있습니다. import math; 후 math." + n + "(...)처럼 쓰세요");
                std::vector<std::string> ns = {"sort", "swap", "min", "max", "abs", "to_string", "stoi", "stod", "sqrt", "pow", "getline", "reverse", "exit", "assert", "close", "join", "lower_bound", "upper_bound", "accumulate", "max_element", "min_element", "unique", "next_permutation", "count", "find", "fill", "remove", "rotate", "gcd", "lcm", "clamp", "sum", "make_pair", "stoll"};
                for (auto& [k, y] : F->m->syms) if (y.f) ns.push_back(k);
                for (auto* o : F->m->open) for (auto& [k, y] : o->syms) if (y.f && !y.priv) ns.push_back(k);
                size_t q = n.find("::");  // as it was written: os.reed
                bool dot = q != std::string::npos && F->m->named.count(n.substr(0, q));
                fail(c->pos, "'" + (dot ? n.substr(0, q) + "." + n.substr(q + 2) : n) + "'라는 함수가 없습니다" + suggest(n, ns));
            }
        }
        return callValue(expr(c), args, e->pos);
    }

    struct Sig { std::vector<Type*> ps; Type* ret; bool mut; std::string nat; size_t opt = 0; };
    bool sig(Type* t, const std::string& n, Sig& s) {
        if (t->k == K::Error) { if (n != "what") return false; s = {{}, tString, false, "error.what"}; return true; }
        auto is = [&](const char* x) { return n == x; };
        if (t->k == K::String) {
            if (is("substr")) s = {{tLong, tLong}, tString, false, "string.substr", 1};
            else if (is("find")) s = {{tString, tLong}, tLong, false, "string.find", 1};
            else if (is("rfind")) s = {{tString}, tLong, false, "string.rfind"};
            else if (is("split")) s = {{tString}, vec(tString), false, "string.split", 1};
            else if (is("trim")) s = {{}, tString, false, "string.trim"};
            else if (is("chars")) s = {{}, vec(tString), false, "string.chars"};
            else if (is("bytes")) s = {{}, vec(tInt), false, "string.bytes"};
            else if (is("join")) s = {{vec(tString)}, tString, false, "string.join"};
            else if (is("replace")) s = {{tString, tString}, tString, false, "string.replace"};
            else if (is("upper")) s = {{}, tString, false, "string.upper"};
            else if (is("lower")) s = {{}, tString, false, "string.lower"};
            else if (is("starts_with")) s = {{tString}, tBool, false, "string.starts_with"};
            else if (is("ends_with")) s = {{tString}, tBool, false, "string.ends_with"};
            else if (is("contains")) s = {{tString}, tBool, false, "string.contains"};
            else if (is("push_back")) s = {{tChar}, tVoid, true, "string.push_back"};
            else if (is("pop_back")) s = {{}, tVoid, true, "string.pop_back"};
            else if (is("clear")) s = {{}, tVoid, true, "string.clear"};
            else if (is("back")) s = {{}, tChar, false, "string.back"};
            else if (is("front")) s = {{}, tChar, false, "string.front"};
            else return false;
            return true;
        }
        if (t->k == K::Vector) {
            Type* E = t->elem;
            const std::string& k = t->name;
            if (k == "priority_queue") {
                if (is("push")) s = {{E}, tVoid, true, "pq.push"};
                else if (is("pop")) s = {{}, tVoid, true, "pq.pop"};
                else if (is("top")) s = {{}, E, false, "vector.front"};
                else return false;
                return true;
            }
            if (k == "stack" || k == "queue") {
                if (is("push")) s = {{E}, tVoid, true, "vector.push_back"};
                else if (is("pop")) s = {{}, tVoid, true, k == "stack" ? "vector.pop_back" : "vector.pop_front"};
                else if (is("top") && k == "stack") s = {{}, E, false, "vector.back"};
                else if (is("front") && k == "queue") s = {{}, E, false, "vector.front"};
                else if (is("back") && k == "queue") s = {{}, E, false, "vector.back"};
                else return false;
                return true;
            }
            if (is("push_front") && k == "deque") s = {{E}, tVoid, true, "vector.push_front"};
            else if (is("pop_front") && k == "deque") s = {{}, tVoid, true, "vector.pop_front"};
            else if (is("push_back")) s = {{E}, tVoid, true, "vector.push_back"};
            else if (is("pop_back")) s = {{}, tVoid, true, "vector.pop_back"};
            else if (is("clear")) s = {{}, tVoid, true, "vector.clear"};
            else if (is("back")) s = {{}, E, false, "vector.back"};
            else if (is("front")) s = {{}, E, false, "vector.front"};
            else if (is("insert")) s = {{tLong, E}, tVoid, true, "vector.insert"};
            else if (is("erase")) s = {{tLong, tLong}, tVoid, true, "vector.erase", 1};
            else if (is("resize")) s = {{tLong, E}, tVoid, true, "vector.resize", 1};
            else if (is("assign")) s = {{tLong, E}, tVoid, true, "vector.assign"};
            else if (is("reserve")) s = {{tLong}, tVoid, true, "noop"};
            else if (is("contains")) s = {{E}, tBool, false, "vector.contains"};
            else if (is("find")) s = {{E}, tLong, false, "vector.find"};
            else if (is("join") && E->k == K::String) s = {{tString}, tString, false, "vector.join"};
            else return false;
            return true;
        }
        if (t->k == K::Map || t->k == K::Set) {
            if (is("size")) s = {{}, tLong, false, "map.size"};
            else if (is("count")) s = {{t->key}, tLong, false, "map.contains"};
            else if (is("contains")) s = {{t->key}, tBool, false, "map.contains"};
            else if (is("erase")) s = {{t->key}, tLong, true, "map.erase"};
            else if (is("clear")) s = {{}, tVoid, true, "map.clear"};
            else if (is("reserve") && t->hash) s = {{tLong}, tVoid, true, "noop"};
            else if (is("insert") && t->k == K::Set) s = {{t->key}, tBool, true, "set.insert"};
            else if (is("at") && t->k == K::Map) s = {{t->key}, t->elem, false, "map.at"};
            else return false;
            return true;
        }
        if (t->k == K::Channel) {
            if (is("close")) s = {{}, tVoid, false, "channel.close"};
            else if (is("size")) s = {{}, tLong, false, "channel.size"};
            else return false;
            return true;
        }
        if (t->k == K::WaitGroup) {
            if (is("add")) s = {{tInt}, tVoid, false, "wait_group.add"};
            else if (is("done")) s = {{}, tVoid, false, "wait_group.done"};
            else if (is("wait")) s = {{}, tVoid, false, "wait_group.wait"};
            else return false;
            return true;
        }
        if (t->k == K::Mutex) {
            if (is("lock")) s = {{}, tVoid, false, "mutex.lock"};
            else if (is("unlock")) s = {{}, tVoid, false, "mutex.unlock"};
            else if (is("try_lock")) s = {{}, tBool, false, "mutex.try_lock"};
            else return false;
            return true;
        }
        if (t->k == K::Json) {
            if (is("size")) s = {{}, tLong, false, "json.size"};
            else if (is("contains")) s = {{tString}, tBool, false, "json.contains"};
            else if (is("keys")) s = {{}, vec(tString), false, "json.keys"};
            else if (is("push_back")) s = {{tJson}, tVoid, false, "json.push"};
            else if (is("is_null")) s = {{}, tBool, false, "json.is_null"};
            else if (is("dump")) s = {{tInt}, tString, false, "json.dump", 1};
            else return false;
            return true;
        }
        return false;
    }
    Val method(ExprP e, ExprP c, const std::vector<ExprP>& args) {
        ExprP o = c->a[0];
        if (isStream(o, "cin")) {
            const std::string& m = c->text;
            at = e->pos;
            if ((m == "fail" || m == "eof" || m == "good" || m == "clear") && args.empty()) return callNat("cin." + m, {}, m == "clear" ? tVoid : tBool);
            if (m == "ignore" && args.size() < 3) {
                int n = args.empty() ? constI(1, tInt, -1).r : shared(args[0], tInt).r;
                int d = args.size() < 2 ? constI(-1, tInt, -1).r : convert(expr(args[1]), tInt, e->pos).r;
                return callNat("cin.ignore", {n, d}, tVoid);
            }
            if (m == "tie") return {tVoid, -1, true};  // nothing to untie
            fail(c->pos, "cin에 '" + m + "'가 없습니다" + suggest(m, {"fail", "eof", "good", "clear", "ignore"}));
        }
        if (isStream(o, "cout") || isStream(o, "cerr")) {
            const std::string& m = c->text;
            int stream = isStream(o, "cerr") ? 2 : 1;
            at = e->pos;
            if (m == "tie") return {tVoid, -1, true};
            if (m == "flush" && args.empty()) manip(stream, 13, constI(0, tInt, -1).r);
            else if ((m == "precision" || m == "width") && args.size() == 1) manip(stream, m == "width" ? 4 : 3, shared(args[0], tInt).r);
            else fail(c->pos, "cout에 '" + m + "'가 없습니다" + suggest(m, {"flush", "precision", "width"}));
            return {tVoid, -1, true};
        }
        Val b = expr(o);
        const std::string& n = c->text;
        if (b.t->k == K::Foreign) {
            std::vector<FArg> as = {{b}};
            std::string l = foreignList(args, 0, as);
            return foreign("$0" + std::string(b.t->name.back() == '*' || c->arrow ? "->" : ".") + n + "(" + l + ")", as, e->pos);
        }
        checkArrow(c, b.t);
        if (isPy(b.t)) return pyCall(b, n, args, e->pos);
        Type* t = b.t->k == K::Pointer ? b.t->elem : b.t;
        if (t->k == K::Struct || t->k == K::Native) {
            FuncSym* f = findMethod(t, n);
            at = c->pos;
            if (!f) {
                auto& fn = t->fieldNames;
                if (std::find(fn.begin(), fn.end(), n) != fn.end()) return callValue(expr(c), args, e->pos);
                std::vector<std::string> ns;
                for (auto* s = structOf.count(t) ? structOf[t] : nullptr; s; s = s->base) for (auto& [k, v] : s->methods) ns.push_back(k);
                fail(c->pos, t->name + "에 '" + n + "' 메서드가 없습니다" + suggest(n, ns));
            }
            if (b.t->k != K::Struct) emit(OP_NULLCHK, b.r);
            if (t->k == K::Native && n == "add" && args.size() > 1) {  // win->add(a, b, c)
                for (auto& a : args) { int save = F->top; callSym(f, {a}, e->pos, b.r, true); F->top = save; }
                return {tVoid, -1, true};
            }
            Val v = callSym(f, args, e->pos, b.r, true);
            if (b.t->k == K::Struct) changed(o);
            return v;
        }
        at = e->pos;
        if (Val v; containerMethod(b, t, n, o, args, e->pos, v)) return v;
        bool sv = t->k == K::String || t->k == K::Vector;
        if (sv && (n == "size" || n == "length" || n == "empty") && args.empty()) {
            int r = alloc();
            emit(OP_LEN, r, b.r, 0, t->k == K::String ? offsetof(Str, len) : offsetof(Vec, len));
            if (n != "empty") return {tLong, r, true};
            emit(OP_NOT, r, r);
            return {tBool, r, true};
        }
        if ((t->k == K::Map || t->k == K::Set) && n == "empty" && args.empty()) { Val v = callNat("map.size", {b.r}, tInt); emit(OP_NOT, v.r, v.r); return {tBool, v.r, true}; }
        Sig s;
        if (!sig(t, n, s)) {
            if (n == "begin" || n == "end" || n == "rbegin" || n == "rend") fail(c->pos, "반복자는 없습니다. for (auto x : v), 인덱스, *s.begin()처럼 바로 값을 꺼내는 형태만 됩니다");
            if (n == "find" && (t->k == K::Map || t->k == K::Set)) fail(c->pos, "반복자가 없어서 find 대신 contains를 씁니다: if (s.contains(x))");
            if (n == "emplace") fail(c->pos, t->str() + "에는 m[키] = 값 을 쓰세요");
            fail(c->pos, t->str() + "에 '" + n + "' 메서드가 없습니다");
        }
        if (n == "resize" && args.size() == 1) needDefault(t->elem, e->pos);
        if (s.mut && constRoot(o)) constError(o);
        if (args.size() > s.ps.size() || args.size() + s.opt < s.ps.size())
            fail(e->pos, n + "의 인자 개수가 맞지 않습니다 (" + std::to_string(s.ps.size()) + "개 필요)");
        std::vector<int> rs = {b.r};
        for (size_t i = 0; i < s.ps.size(); i++) {
            if (i < args.size()) { int r = alloc(); into(args[i], s.ps[i], r); rs.push_back(r); }
            else {
                int r = alloc();
                if (n == "substr") emit(OP_CONSTI, r, 0, 0, INT64_MAX);
                else if (n == "erase") emit(OP_CONSTI, r, 0, 0, INT64_MIN);
                else if (n == "dump") emit(OP_CONSTI, r, 0, 0, -1);
                else emit(OP_DEFAULT, r, 0, 0, s.ps[i]->id);
                rs.push_back(r);
            }
        }
        at = e->pos;
        Val v = callNat(s.nat, rs, s.ret);
        if (n == "back" || n == "front" || n == "top" || n == "at") v.owned = false;
        if (s.mut) changed(o);
        return v;
    }

    // The methods that do not fit the simple table in sig().
    bool containerMethod(Val b, Type* t, const std::string& n, ExprP o, const std::vector<ExprP>& args, Pos pos, Val& out) {
        bool tree = t->k == K::Map || t->k == K::Set;
        if (t->k == K::Vector && (n == "emplace_back" || n == "emplace_front" || n == "emplace")) {
            std::string push = seq(t) ? n == "emplace" ? "" : n == "emplace_front" ? "push_front" : "push_back" : n == "emplace" ? "push" : "";
            if (push.empty()) return false;
            Val v = construct(t->elem, args, pos, -1);
            Sig s;
            if (!sig(t, push, s)) return false;
            if (constRoot(o)) constError(o);
            at = pos;
            out = callNat(s.nat, {b.r, own(convert(v, t->elem, pos)).r}, tVoid);
            changed(o);
            return true;
        }
        if (t->k == K::Set && n == "emplace") {
            if (constRoot(o)) constError(o);
            Val v = construct(t->key, args, pos, -1);
            out = callNat("set.insert", {b.r, own(convert(v, t->key, pos)).r}, tBool);
            int keep = out.r;
            changed(o);
            out.r = keep;
            return true;
        }
        if (n == "at" && (seq(t) || t->k == K::String)) {
            if (args.size() != 1) fail(pos, "at은 인자가 1개 필요합니다");
            int i = shared(args[0], tLong).r, r = alloc();
            at = pos;
            emit(t->k == K::String ? OP_SGETC : OP_VECGET, r, b.r, i);
            out = {t->k == K::String ? tChar : t->elem, r, false};
            return true;
        }
        if (tree && !t->hash && (n == "lower_bound" || n == "upper_bound")) {
            if (args.size() != 1) fail(pos, n + "은(는) 인자가 1개 필요합니다");
            Type* p = t->k == K::Map ? pairOf(t->key, t->elem) : t->key;
            int k = shared(args[0], t->key).r;
            at = pos;
            out = callNat("map." + n, {b.r, k, constI(p->id, tInt, -1).r}, p);
            return true;
        }
        auto isBegin = [](ExprP x) { return x->kind == Ex::Call && x->a.size() == 1 && x->a[0]->kind == Ex::Member && x->a[0]->text == "begin"; };
        if (tree && n == "erase" && args.size() == 1 && isBegin(args[0])) {  // s.erase(s.begin())
            if (constRoot(o)) constError(o);
            at = pos;
            out = callNat("map.erase_first", {b.r}, tVoid);
            changed(o);
            return true;
        }
        return false;
    }

    bool builtin(const std::string& n, ExprP e, const std::vector<ExprP>& a, Val& out) {
        auto need = [&](size_t k) {
            if (a.size() != k) fail(e->pos, n + "은(는) 인자가 " + std::to_string(k) + "개 필요합니다");
        };
        static const std::set<std::string> math1 = {"sqrt", "floor", "ceil", "round", "sin", "cos", "tan", "asin", "acos", "atan", "exp", "log", "log2", "log10", "fabs"};
        if (n == "sqrt" && a.size() == 1 && !untyped(a[0]) && big(typeOf(a[0], nullptr))) { int r = expr(a[0]).r; at = e->pos; out = callNat("big.sqrt", {r}, tBig); return true; }
        if ((n == "floor" || n == "ceil" || n == "round") && a.size() == 1 && !untyped(a[0]) && isNumber(typeOf(a[0], nullptr))) { out = callNat("num." + n, {expr(a[0]).r}, tNum); return true; }
        if (n == "pow" && a.size() == 2 && !untyped(a[0]) && !untyped(a[1])) {
            Type *x = typeOf(a[0], nullptr), *y = typeOf(a[1], nullptr);
            if ((isNumber(x) || isNumber(y)) && !big(x) && !big(y)) {
                int p = shared(a[0], tNum).r, q = shared(a[1], tNum).r;
                out = callNat("num.pow", {p, q}, tNum);
                return true;
            }
        }
        if (n == "is_int" && a.size() == 1) {  // does this number hold a whole number right now?
            Val v = expr(a[0]);
            if (!isNumber(v.t)) fail(e->pos, "is_int는 number에만 쓸 수 있는데 " + v.t->str() + "입니다");
            out = callNat("num.isint", {v.r}, tBool);
            return true;
        }
        if (n == "pow" && a.size() == 3) {  // pow(b, e, m) = b^e mod m
            int r[3];
            bool any = false;
            for (int i = 0; i < 3; i++) {
                Val v = expr(a[i]);
                any |= big(v.t);
                r[i] = convert(v, tBig, a[i]->pos).r;
            }
            if (!any) fail(e->pos, "pow(밑, 지수, 나눌 수)는 bigint로 계산합니다. pow(bigint(a), b, m) 처럼 쓰세요");
            at = e->pos;
            out = callNat("big.powmod", {r[0], r[1], r[2]}, tBig);
            return true;
        }
        if (n == "pow" && a.size() == 2 && !untyped(a[0]) && big(typeOf(a[0], nullptr))) {
            int x = expr(a[0]).r;
            Val y = expr(a[1]);
            if (!integral(y.t)) fail(a[1]->pos, "bigint의 pow는 지수가 정수여야 하는데 " + y.t->str() + "입니다");
            at = e->pos;
            out = callNat("big.pow", {x, y.r}, tBig);
            return true;
        }
        if (math1.count(n)) { need(1); int r = shared(a[0], tDouble).r; at = e->pos; out = callNat("math." + n, {r}, tDouble); return true; }
        if (n == "pow" || n == "atan2" || n == "hypot" || n == "fmod") {
            need(2);
            int x = shared(a[0], tDouble).r, y = shared(a[1], tDouble).r;
            out = callNat("math." + n, {x, y}, tDouble);
            return true;
        }
        if (n == "to_string") {
            need(1);
            Val v = expr(a[0]);
            if (v.t->k == K::Foreign) { out = foreign("ddak_str($0)", {{v}}, e->pos); return true; }
            if (v.t->k == K::Void) fail(e->pos, "값이 없는 식(void)입니다");
            int r = alloc();
            emit(OP_TOSTR, r, v.r, 0, v.t->id);
            out = {tString, r, true};
            return true;
        }
        if (n == "stoi" || n == "stol" || n == "stoll" || n == "stoul" || n == "stoull" || n == "stod" || n == "stof") {
            need(1);
            int r = shared(a[0], tString).r;
            bool d = n == "stod" || n == "stof", u = n.rfind("stou", 0) == 0;
            at = e->pos;
            out = callNat(d ? "stod" : u ? "stoull" : n == "stoi" ? "stoi32" : "stoi", {r}, d ? tDouble : u ? tULong : n == "stoi" ? tInt : tLong);
            if (n == "stof") out = convert(out, tFloat, e->pos);
            return true;
        }
        static const std::set<std::string> numTypes = {"int", "bigint", "number", "double", "char", "bool", "float", "short", "long", "unsigned", "size_t", "ptrdiff_t", "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t"};
        if (numTypes.count(n)) {
            TypeNode ty;
            ty.pos = e->pos;
            ty.name = n == "unsigned" ? "unsigned int" : n;
            out = construct(resolve(&ty, F->m), a, e->pos, -1);
            return true;
        }
        if (n == "make_pair") {
            need(2);
            int base = F->top;
            Type* ts[2];
            for (int i = 0; i < 2; i++) {
                int r = alloc();
                Val v = own(expr(a[i]));
                if (v.t->k == K::Void || v.t->k == K::Null) fail(a[i]->pos, "값의 타입을 알 수 없습니다");
                mov(r, v.r);
                ts[i] = v.t;
                F->top = r + 1;
            }
            Type* t = pairOf(ts[0], ts[1]);
            at = e->pos;
            F->top = base;
            int r = alloc();
            emit(OP_NEWSTRUCT, r, base, 2, t->id);
            out = {t, r, true};
            return true;
        }
        if (n == "ios::sync_with_stdio" || n == "ios_base::sync_with_stdio") { out = {tVoid, -1, true}; return true; }
        if (n == "string") { out = construct(tString, a, e->pos, -1); return true; }
        if (n == "error") { need(1); out = construct(tError, a, e->pos, -1); return true; }
        if (n == "abs") {
            need(1);
            Val v = expr(a[0]);
            if (big(v.t)) { out = callNat("big.abs", {v.r}, tBig); return true; }
            if (isNumber(v.t)) { out = callNat("num.abs", {v.r}, tNum); return true; }
            if (!num(v.t)) fail(e->pos, "abs는 숫자에만 쓸 수 있습니다");
            Type* t = promote(v.t);
            bool d = t->k == K::Double;
            if (t == tUInt || t == tULong) { out = v; return true; }
            int r = alloc(), z = alloc(), c = alloc();
            mov(r, v.r);
            emit(OP_CONSTI, z);
            emit(d ? OP_LTF : OP_LTI, c, r, z);
            int j = emit(OP_JZ, c);
            emit(d ? OP_NEGF : OP_NEGI, r, r);
            if (t->wrap()) emit(OP_WRAP, r, r, 0, t->wrap());
            patch(j);
            out = {t, r, true};
            return true;
        }
        if (n == "min" || n == "max") {
            if (a.size() == 1 && a[0]->kind == Ex::Init && !a[0]->type && !a[0]->a.empty()) {  // max({a, b, c})
                Type* t = typeOf(a[0]->a[0], nullptr);
                for (auto& y : a[0]->a) if (Type* u = typeOf(y, nullptr); numeric(t) && numeric(u) && u != t) t = common(t, u);
                if (!sortable(t)) fail(e->pos, t->str() + "은(는) 비교할 수 없습니다");
                Val v = braces(vec(t), a[0]->a, a[0]->pos, -1);
                int l = constI(0, tInt, -1).r, r = constI((int64_t)a[0]->a.size(), tInt, -1).r;
                int i = callNat("algo." + n + "_element", {v.r, l, r}, tInt).r, d = alloc();
                emit(OP_VECGET, d, v.r, i);
                out = {t, d, false};
                return true;
            }
            need(2);
            Val x = expr(a[0]);
            int r = alloc();
            Val y = expr(a[1]);
            Type* t = x.t;
            if (x.t != y.t) {
                if (!numeric(x.t) || !numeric(y.t)) fail(e->pos, n + "의 두 값은 타입이 같아야 합니다");
                t = common(x.t, y.t);
            }
            x = convert(x, t, e->pos);
            y = convert(y, t, e->pos);
            if (!sortable(t)) fail(e->pos, t->str() + "은(는) 비교할 수 없습니다");
            Val c = userBinary("<", a[0], a[1], n == "min" ? y : x, n == "min" ? x : y, e->pos);
            if (!c.t) c = n == "min" ? arith("<", y, x, e->pos, -1) : arith("<", x, y, e->pos, -1);
            mov(r, x.r);
            int j = emit(OP_JZ, c.r);
            mov(r, y.r);
            patch(j);
            out = {t, r, false};
            return true;
        }
        if (n == "swap") {
            need(2);
            for (auto& x : a) if (constRoot(x)) constError(x);
            LVal x = lval(a[0]), y = lval(a[1]);
            if (x.t != y.t) fail(e->pos, "swap하려면 타입이 같아야 합니다");
            int t = alloc();
            mov(t, x.k == LVal::Deref ? own(loadL(x)).r : loadL(x).r);
            storeL(x, loadL(y).r);
            storeL(y, t);
            changed(a[0]);
            changed(a[1]);
            out = {tVoid, -1, true};
            return true;
        }
        if (n == "gcd" || n == "lcm") {
            need(2);
            Val x = expr(a[0]), y = expr(a[1]);
            if ((big(x.t) || big(y.t)) && numeric(x.t) && numeric(y.t)) {
                x = convert(x, tBig, a[0]->pos); y = convert(y, tBig, a[1]->pos);
                out = callNat("big." + n, {x.r, y.r}, tBig);
                return true;
            }
            if (!integral(x.t) || !integral(y.t)) fail(e->pos, n + "은(는) 정수에만 쓸 수 있습니다");
            Type* t = common(x.t, y.t);
            at = e->pos;
            out = convert(callNat(n, {x.r, y.r}, tLong), t, e->pos);
            return true;
        }
        if (n == "clamp") {
            need(3);
            auto lo = std::make_shared<Expr>(*e), hi = std::make_shared<Expr>(*e);
            lo->a = {nameExpr("max", e->pos), a[0], a[1]};
            hi->a = {nameExpr("min", e->pos), lo, a[2]};
            out = expr(hi);
            return true;
        }
        if (algorithm(n, e, a, out)) return true;
        if (n == "getline") {
            need(2);
            if (!isStream(a[0], "cin")) {
                if (F->m->foreign) return false;
                fail(a[0]->pos, "getline(cin, 변수) 형태로 쓰세요");
            }
            LVal l = lval(a[1]);
            if (l.t->k != K::String) fail(a[1]->pos, "getline은 string 변수에 읽습니다");
            out = callNat("getline", {addressOf(l, a[1]->pos)}, tBool);
            int keep = out.r;
            changed(a[1]);
            out.r = keep;
            return true;
        }
        if (n == "assert") {
            need(1);
            int j = emit(OP_JNZ, cond(a[0]));
            int m = alloc();
            at = e->pos;
            emit(OP_CONSTS, m, 0, 0, str("assert 실패"));
            callNat("panic", {m}, tVoid);
            patch(j);
            out = {tVoid, -1, true};
            return true;
        }
        if (n == "panic") { need(1); int r = shared(a[0], tString).r; at = e->pos; out = callNat("panic", {r}, tVoid); return true; }
        if (n == "exit") { need(1); out = callNat("exit", {shared(a[0], tInt).r}, tVoid); return true; }
        if (n == "yield") { need(0); out = callNat("yield", {}, tVoid); return true; }
        if (n == "close") {
            if (a.size() != 1) return false;
            Val v = expr(a[0]);
            if (v.t->k != K::Channel) { if (F->m->foreign) return false; fail(e->pos, "close는 channel에만 쓸 수 있습니다"); }
            at = e->pos;
            out = callNat("channel.close", {v.r}, tVoid);
            return true;
        }
        if (n == "join") {
            need(2);
            int v = shared(a[0], vec(tString)).r, s = shared(a[1], tString).r;
            out = callNat("vector.join", {v, s}, tString);
            return true;
        }
        return false;
    }
    // Index-based <algorithm>: f(v, ...) works on everything, f(v, l, r, ...) on [l, r).
    // Positions come back as indexes; "not found" is -1.
    bool algorithm(const std::string& n, ExprP e, const std::vector<ExprP>& args, Val& out) {
        struct Algo { const char *a, *b; char ret; bool mut, order; };  // argument kinds: x value, p predicate, c comparator, m middle index ...
        static const std::map<std::string, Algo> table = {
            {"sort", {"", "c", 'v', true, true}}, {"stable_sort", {"", "c", 'v', true, true}}, {"nth_element", {"m", nullptr, 'v', true, true}},
            {"is_sorted", {"", "c", 'b', false, true}}, {"max_element", {"", "c", 'i', false, true}}, {"min_element", {"", "c", 'i', false, true}},
            {"lower_bound", {"x", "xc", 'i', false, true}}, {"upper_bound", {"x", "xc", 'i', false, true}}, {"binary_search", {"x", "xc", 'b', false, true}},
            {"next_permutation", {"", nullptr, 'b', true, true}}, {"prev_permutation", {"", nullptr, 'b', true, true}},
            {"reverse", {"", nullptr, 'v', true, false}}, {"rotate", {"m", nullptr, 'v', true, false}}, {"shuffle", {"", nullptr, 'v', true, false}},
            {"find", {"x", nullptr, 'i', false, false}}, {"find_if", {"p", nullptr, 'i', false, false}},
            {"count", {"x", nullptr, 'i', false, false}}, {"count_if", {"p", nullptr, 'i', false, false}},
            {"any_of", {"p", nullptr, 'b', false, false}}, {"all_of", {"p", nullptr, 'b', false, false}}, {"none_of", {"p", nullptr, 'b', false, false}},
            {"for_each", {"f", nullptr, 'v', false, false}}, {"transform", {"t", nullptr, 'v', true, false}},
            {"fill", {"x", nullptr, 'v', true, false}}, {"iota", {"x", nullptr, 'v', true, false}}, {"partial_sum", {"", nullptr, 'v', true, false}},
            {"unique", {"", "c", 'i', true, false}}, {"remove", {"x", nullptr, 'i', true, false}}, {"remove_if", {"p", nullptr, 'i', true, false}},
            {"accumulate", {"s", "so", 's', false, false}}, {"sum", {"", nullptr, 's', false, false}},
        };
        auto found = table.find(n);
        if (found == table.end()) return false;
        const Algo& al = found->second;
        std::vector<ExprP> x = args;
        auto it = [&](ExprP p, const char* w) { return p->kind == Ex::Call && p->a[0]->kind == Ex::Member && p->a[0]->text == w; };
        if (x.size() >= 2 && it(x[0], "begin") && it(x[1], "end")) { x[0] = x[0]->a[0]->a[0]; x.erase(x.begin() + 1); }
        size_t na = strlen(al.a), nb = al.b ? strlen(al.b) : na, k = x.empty() ? 0 : x.size() - 1;
        bool ranged = k > nb;
        size_t extra = ranged ? k - 2 : k;
        Type* t = x.empty() || (x[0]->kind == Ex::Init && !x[0]->type) ? nullptr : typeOf(x[0], nullptr);
        bool ok = t && (seq(t) || t->k == K::String);
        if (F->m->foreign && (!ok || (extra != na && extra != nb))) return false;  // a C/C++ function of the same name
        if (!t) fail(e->pos, n + "의 첫 인자는 vector나 string 변수여야 합니다");
        if (!ok) fail(e->pos, n + "은(는) vector와 string에 쓸 수 있습니다. " + t->str() + "에는 쓸 수 없습니다");
        if (x.size() > 1 && it(x[1], "begin")) fail(x[1]->pos, "반복자 대신 인덱스를 쓰세요: " + n + "(v, l, r)");
        if (extra != na && extra != nb) {
            bool mid = !strcmp(al.a, "m");
            auto form = [&](const char* s, bool r) {
                std::string o = n + "(v" + (r ? mid ? ", l, 가운데, r" : ", l, r" : mid ? ", 가운데" : "");
                for (; *s; s++) if (*s != 'm') o += *s == 'x' ? ", 값" : *s == 's' ? ", 초기값" : *s == 'c' ? ", 비교 함수" : ", 함수";
                return o + ")";
            };
            std::string h = form(al.a, false) + ", " + form(al.a, true);
            if (al.b) h += ", " + form(al.b, false) + ", " + form(al.b, true);
            fail(e->pos, "인자 개수가 맞지 않습니다. 쓸 수 있는 형태: " + h);
        }
        const char* spec = extra == na ? al.a : al.b;
        if (al.mut && constRoot(x[0])) constError(x[0]);
        Val v = expr(x[0]);
        int str = -1;
        if (t->k == K::String) { str = v.r; v = callNat("algo.chars", {str}, vec(tChar)); }
        Type* E = v.t->elem;
        bool cmp = strchr(spec, 'c');
        if (al.order && !cmp && !sortable(E)) fail(e->pos, E->str() + "은(는) 비교할 수 없습니다. 비교 함수를 넘기세요: " + n + "(v, ..., [](auto a, auto b) { return ...; })");
        if ((n == "iota" || n == "partial_sum" || n == "sum") && (!numeric(E) || E->k == K::Bool)) fail(e->pos, n + "은(는) 숫자 vector에만 쓸 수 있습니다");
        std::vector<int> rs = {v.r};
        size_t p = 1;
        auto index = [&]() { int r = alloc(); mov(r, shared(x[p], tLong).r); F->top = r + 1; p++; return r; };
        auto length = [&]() { int r = alloc(); emit(OP_LEN, r, v.r, 0, offsetof(Vec, len)); return r; };
        if (*spec == 'm') {  // (v, m) or (v, l, m, r), the order C++ uses
            int l = ranged ? index() : constI(0, tInt, -1).r, m = index();
            rs = {v.r, l, m, ranged ? index() : length()};
        } else if (ranged) { int l = index(); rs = {v.r, l, index()}; }
        else { int l = constI(0, tInt, -1).r; rs = {v.r, l, length()}; }
        Type* R = al.ret == 'i' ? tLong : al.ret == 'b' ? tBool : tVoid;
        for (const char* s = spec; *s; s++) {
            if (*s == 'm') continue;
            int r = alloc();
            Type* ft = *s == 'c' ? func(tBool, {E, E}, {false, false}) : *s == 'p' ? func(tBool, {E}, {false}) : *s == 'f' ? func(tVoid, {E}, {false}) : func(E, {E}, {false});
            if (*s == 'x') into(x[p], E, r);
            else if (*s == 's') { Val i = own(expr(x[p])); if (isNumber(E) && num(i.t)) i = convert(i, tNum, x[p]->pos); R = i.t->k == K::Char || i.t->k == K::Bool ? tInt : i.t; mov(r, i.r); }
            else if (*s == 'o') mov(r, shared(x[p], func(R, {R, E}, {false, false})).r);
            else mov(r, shared(x[p], ft).r);
            F->top = r + 1;
            rs.push_back(r);
            p++;
        }
        if (n == "sum") { R = isNumber(E) ? tNum : big(E) ? tBig : E->k == K::Double ? tDouble : E->k == K::ULong ? tULong : tLong; rs.push_back(constI(0, tInt, -1).r); }
        if (al.ret == 's' && !strchr(spec, 'o')) {
            if (!(num(R) && num(E)) && !(isNumber(R) && (isNumber(E) || num(E))) && !(big(R) && (big(E) || integral(E))) && !(R == tString && (E == tString || E == tChar))) fail(e->pos, E->str() + "을(를) " + R->str() + "에 더할 수 없습니다. 더하는 함수를 넘기세요");
            rs.push_back(constI(R->id, tInt, -1).r);
        }
        at = e->pos;
        std::string native = n == "stable_sort" ? "sort" : n == "sum" ? "accumulate" : n;
        out = callNat("algo." + native + (spec != al.a ? "2" : ""), rs, R);
        if (al.mut) {
            int keep = out.r;
            if (str >= 0) callNat("algo.unchars", {str, v.r}, tVoid);
            changed(x[0]);
            out.r = keep;
        }
        if (R->k == K::Void) out.r = -1;
        return true;
    }
    static ExprP nameExpr(const std::string& n, Pos pos) { auto x = std::make_shared<Expr>(); x->kind = Ex::Name; x->pos = pos; x->text = n; return x; }
    bool sortable(Type* t) {
        if (numeric(t) || t->k == K::String || t->k == K::Enum) return true;
        if (t->k == K::Struct && hasLess(t)) return true;
        if (t->k == K::Vector) return sortable(t->elem);
        if (t->k == K::Struct && t->name.rfind("pair<", 0) == 0) return sortable(t->fields[0]) && sortable(t->fields[1]);
        return false;
    }

    // ---------- statements ----------
    void stmt(const StmtP& s) {
        at = s->pos;
        int top = F->top;
        switch (s->kind) {
            case St::Block: {
                pushScope();
                for (auto& x : s->body) stmt(x);
                popScope();
                F->top = top;
                break;
            }
            case St::Decls: for (auto& x : s->body) stmt(x); break;
            case St::Var: var(*s); break;
            case St::Binding: {
                if (bindError(*s)) break;
                Val v = expr(s->expr);
                int o = alloc();
                mov(o, own(v).r);
                if (v.t->k != K::Struct || v.t->fields.size() != s->names.size())
                    fail(s->pos, v.t->str() + "을(를) 변수 " + std::to_string(s->names.size()) + "개로 나눌 수 없습니다");
                for (size_t i = 0; i < s->names.size(); i++) {
                    int r = alloc();
                    emit(OP_FIELD, r, o, 0, (int64_t)i);
                    bindName(s->names[i], v.t->fields[i], r, s->pos);
                }
                break;
            }
            case St::Expr: expr(s->expr); F->top = top; break;
            case St::If: {
                pushScope();
                if (s->init) stmt(s->init);
                int j = emit(OP_JZ, condition(*s));
                scoped(s->then);
                if (s->other) {
                    int k = emit(OP_JMP);
                    patch(j);
                    scoped(s->other);
                    patch(k);
                } else patch(j);
                popScope();
                F->top = top;
                break;
            }
            case St::While: {
                F->f->hasLoop = true;
                int start = here();
                pushScope();
                int j = emit(OP_JZ, condition(*s));
                std::vector<int> br, co;
                loopBody(s->then, br, co);
                for (int c : co) F->f->code[c].imm = start;
                emit(OP_JMP, 0, 0, 0, start);
                patch(j);
                for (int b : br) patch(b);
                popScope();
                F->top = top;
                break;
            }
            case St::DoWhile: {
                F->f->hasLoop = true;
                int start = here();
                std::vector<int> br, co;
                loopBody(s->then, br, co);
                for (int c : co) patch(c);
                int c = cond(s->expr);
                emit(OP_JNZ, c, 0, 0, start);
                for (int b : br) patch(b);
                F->top = top;
                break;
            }
            case St::For: {
                F->f->hasLoop = true;
                pushScope();
                if (s->init) stmt(s->init);
                int start = here(), j = -1;
                pushScope();
                if (s->expr) j = emit(OP_JZ, condition(*s));
                std::vector<int> br, co;
                loopBody(s->then, br, co);
                for (int c : co) patch(c);
                if (s->step) expr(s->step);
                emit(OP_JMP, 0, 0, 0, start);
                if (j >= 0) patch(j);
                for (int b : br) patch(b);
                popScope();
                popScope();
                F->top = top;
                break;
            }
            case St::RangeFor: rangeFor(*s); F->top = top; break;
            case St::CountFor: countFor(*s); F->top = top; break;
            case St::Return: ret(*s); F->top = top; break;
            case St::Break:
                if (F->breaks.empty()) fail(s->pos, "break는 반복문이나 switch 안에서만 쓸 수 있습니다");
                F->breaks.back()->push_back(emit(OP_JMP));
                break;
            case St::Continue:
                if (F->continues.empty()) fail(s->pos, "continue는 반복문 안에서만 쓸 수 있습니다");
                F->continues.back()->push_back(emit(OP_JMP));
                break;
            case St::Go: go(s->expr); F->top = top; break;
            case St::Select: select(*s); F->top = top; break;
            case St::Input:
                for (auto& v : s->body) {
                    Stmt d = *v;
                    if (!d.args.empty()) d.hasCtor = true;
                    if (d.hasCtor && d.type->name != "vector") fail(d.pos, "[크기]는 vector에만 쓸 수 있습니다: input vector<int> v[n];");
                    var(d);
                    auto n = std::make_shared<Expr>();
                    n->kind = Ex::Name; n->pos = d.pos; n->text = d.name;
                    readInto(n);
                }
                break;
            case St::Switch: switchStmt(*s); F->top = top; break;
            case St::Case: fail(s->pos, "case는 switch 바로 안에만 쓸 수 있습니다");
            case St::Send: break;
        }
    }
    // Same rules as C++: a case runs into the next one unless it ends with break.
    void switchStmt(const Stmt& s) {
        pushScope();
        if (s.init) stmt(s.init);
        if (s.cond) stmt(s.cond);
        Val v = own(expr(s.expr));
        if (!integral(v.t) && v.t->k != K::Enum && v.t->k != K::String) fail(s.expr->pos, "switch에는 정수, char, enum, string이 와야 하는데 " + v.t->str() + "입니다");
        int x = alloc();
        mov(x, v.r);
        auto& body = s.then->body;
        std::map<size_t, int> jumps;
        std::set<std::string> seen;
        int def = -1;
        for (size_t i = 0; i < body.size(); i++) {
            if (body[i]->kind != St::Case) continue;
            if (!body[i]->expr) {
                if (def >= 0) fail(body[i]->pos, "default가 두 번 나왔습니다");
                def = (int)i;
                continue;
            }
            ExprP c = body[i]->expr;
            if (std::string k = caseKey(c); !k.empty() && !seen.insert(k).second) fail(c->pos, "같은 case가 두 번 나왔습니다");
            int save = F->top;
            at = c->pos;
            jumps[i] = emit(OP_JNZ, arith("==", {v.t, x, false}, expr(c), c->pos, -1).r);
            F->top = save;
        }
        int none = emit(OP_JMP);
        std::vector<int> br;
        F->breaks.push_back(&br);
        int top = F->top;
        pushScope();
        for (size_t i = 0; i < body.size(); i++) {
            if (body[i]->kind != St::Case) { stmt(body[i]); continue; }
            // Variables of one case are not visible in the next: jumping there would skip their initial values.
            popScope();
            F->top = top;
            pushScope();
            if ((int)i == def) patch(none); else patch(jumps[i]);
        }
        popScope();
        F->breaks.pop_back();
        if (def < 0) patch(none);
        for (int b : br) patch(b);
        popScope();
    }
    std::string caseKey(ExprP c) {
        if (c->kind == Ex::Int) return std::to_string(literal(c).second);
        if (c->kind == Ex::Char) return std::to_string((int)(int8_t)c->text[0]);
        if (c->kind == Ex::Str) return "\"" + c->text;
        if (c->kind == Ex::Unary && c->text == "-" && c->a[0]->kind == Ex::Int) return std::to_string(-literal(c->a[0]).second);
        if (c->kind == Ex::Name && !findLocal(c->text)) if (Sym* s = lookup(c->text, F->m, c->pos)) if (s->isVal) return std::to_string(s->val);
        return "";
    }
    // `_` skips a value, and a second `err` in the same scope reuses the first one, as in Go.
    void bindName(const std::string& n, Type* t, int r, Pos pos) {
        if (n == "_") return;
        if (t == tError) for (size_t i = F->scopes.back(); i < F->locals.size(); i++) {
            Local& l = F->locals[i];
            if (l.name != n || l.t != tError || l.isConst) continue;
            if (l.mem) emit(OP_STORE, l.r, r); else mov(l.r, r);
            note(l);
            return;
        }
        note(*bindValue(n, t, r, pos));
    }
    // auto [value, err] = call();   auto [err] = call();
    // Runtime errors of the built-in and C++ functions called in the expression end up in err.
    bool bindError(const Stmt& s) {
        size_t n = s.names.size();
        Type* t = typeOf(s.expr, nullptr);
        size_t nf = t->k == K::Struct ? t->fields.size() : 0;
        if (nf == n) return false;
        if (n == 1 && t == tError) { int r = alloc(); mov(r, expr(s.expr).r); bindName(s.names[0], t, r, s.pos); return true; }
        // The last name is always the error: auto [err] = f.write(x);  auto [a, b, err] = f(x);
        bool isVoid = t->k == K::Void || (isPy(t) && n == 1), unpack = isPy(t) && n > 2, spread = (nf > 1 && n == nf + 1) || unpack;
        if (unpack) nf = n - 1;
        if (!spread && n != (isVoid ? 1 : 2)) {
            if (isVoid) fail(s.pos, "값이 없는 함수입니다. auto [err] = ... 로 받으세요");
            return false;
        }
        int err = alloc(), out = alloc();
        emit(OP_CONSTI, err);
        int saved = F->tryErr;
        auto jumps = std::move(F->tryJumps);
        F->tryJumps.clear();
        F->tryErr = err;
        Val v = expr(s.expr);
        if (unpack) { at = s.pos; v = callNat("python::__unpack", {v.r, constI((int64_t)nf, tInt, -1).r}, t); }
        F->tryErr = saved;
        std::swap(jumps, F->tryJumps);
        at = s.pos;
        if (jumps.empty()) fail(s.expr->pos, "이 식은 에러를 돌려주지 않습니다. 직접 만든 함수라면 " + (isVoid ? std::string("error") : "pair<" + t->str() + ", error>") + "를 반환하세요");
        if (!isVoid) mov(out, own(v, out).r);
        int done = emit(OP_JMP);
        for (int j : jumps) patch(j);
        if (!isVoid) emit(OP_DEFAULT, out, 0, 0, t->id);
        patch(done);
        F->top = out + 1;
        if (unpack) for (size_t i = 0; i < nf; i++) {
            int r = alloc();
            mov(r, pyPart({t, out, true}, (int)i).r);
            F->top = r + 1;
            bindName(s.names[i], t, r, s.pos);
        } else if (spread) for (size_t i = 0; i < nf; i++) {
            int r = alloc();
            emit(OP_FIELD, r, out, 0, (int64_t)i);
            bindName(s.names[i], t->fields[i], r, s.pos);
        } else if (!isVoid) bindName(s.names[0], t, out, s.pos);
        bindName(s.names.back(), tError, err, s.pos);
        return true;
    }
    // Leaves the temporaries of the condition behind but keeps a variable declared in it.
    int condition(const Stmt& s) {
        if (s.cond) stmt(s.cond);
        int top = F->top;
        at = s.pos;
        int r = cond(s.expr);
        F->top = top;
        return r;
    }
    void scoped(const StmtP& s) { int t = F->top; pushScope(); stmt(s); popScope(); F->top = t; }
    void loopBody(const StmtP& s, std::vector<int>& br, std::vector<int>& co) {
        F->breaks.push_back(&br);
        F->continues.push_back(&co);
        scoped(s);
        F->breaks.pop_back();
        F->continues.pop_back();
    }
    void var(const Stmt& s) {
        int r = alloc();
        if (s.type->ref) {
            if (!s.expr) fail(s.pos, "참조는 선언할 때 대상을 정해야 합니다");
            if (s.type->isConst) {
                Val v = s.type->name == "auto" ? expr(s.expr) : shared(s.expr, resolve(s.type.get(), F->m));
                mov(r, v.r);
                F->top = r + 1;
                Local* l = declareLocal(s.name, v.t, r, s.pos);
                l->isConst = l->shared = true;
                if (F->boxed.count(s.name)) { emit(OP_BOX, r, r); l->mem = true; }
                return;
            }
            if (constRoot(s.expr)) constError(s.expr);
            LVal v = lval(s.expr);
            if (s.type->name != "auto" && resolve(s.type.get(), F->m) != v.t) fail(s.pos, "참조의 타입이 다릅니다: " + v.t->str());
            mov(r, addressOf(v, s.expr->pos));
            F->top = r + 1;
            Local* l = declareLocal(s.name, v.t, r, s.pos);
            l->mem = l->isRef = true;
            l->watch = s.watch;
            return;
        }
        Type* t = nullptr;
        if (s.type->name == "auto") {
            if (!s.expr) fail(s.pos, "auto 변수는 초기값이 필요합니다");
            Val v = expr(s.expr, nullptr, r);
            if (v.t->k == K::Void) fail(s.expr->pos, "이 식은 값이 없습니다 (void)");
            if (v.t->k == K::Null) fail(s.expr->pos, "nullptr만으로는 타입을 알 수 없습니다");
            t = v.t;
            mov(r, own(v, r).r);
        } else {
            t = value(s.type.get(), F->m);
            if (s.expr && s.expr->kind == Ex::Lambda && F->boxed.count(s.name)) {  // recursive lambda
                emit(OP_CONSTI, r);
                emit(OP_BOX, r, r);
                Local* l = declareLocal(s.name, t, r, s.pos);
                l->mem = true;
                int v = alloc();
                into(s.expr, t, v);
                emit(OP_STORE, r, v);
                F->top = r + 1;
                return;
            }
            if (s.expr) into(s.expr, t, r);
            else if (s.hasCtor || (t->k == K::Foreign && t->name.back() != '*') || (t->k == K::Native && !s.type->pointer && structOf[t]->methods.count("init")))
                mov(r, construct(t, s.args, s.pos, r).r);
            else { needDefault(t, s.pos); emit(OP_DEFAULT, r, 0, 0, t->id); }
        }
        F->top = r + 1;
        Local* l = bindValue(s.name, t, r, s.pos);
        l->isConst = s.type->isConst;
        l->watch = s.watch;
        note(*l);
    }
    // for (n): n times. for (a -> b): from a to b, both included, up or down. The bounds are computed once.
    void countFor(const Stmt& s) {
        F->f->hasLoop = true;
        pushScope();
        auto bound = [&](const ExprP& e) {
            Val v = own(expr(e));
            if (!integral(v.t) || v.t->k == K::Bool) fail(e->pos, "for의 횟수나 범위에는 정수가 와야 하는데 " + v.t->str() + "입니다");
            int r = alloc();
            mov(r, v.r);
            return Val{v.t, r, true};
        };
        bool range = s.expr2 != nullptr;
        Val a = range ? bound(s.expr) : constI(0, tInt, -1), b = bound(range ? s.expr2 : s.expr);
        Type* t = a.t->k == K::Char && b.t->k == K::Char ? tChar : common(a.t, b.t);
        int i = alloc(), last = alloc(), step = alloc(), c = alloc();
        mov(i, convert(a, t, s.pos).r);
        mov(last, convert(b, t, s.pos).r);
        bool uns = t->k == K::ULong;
        std::vector<int> br, co;
        emit(OP_CONSTI, step, 0, 0, 1);
        int none = -1;
        if (range) {
            emit(uns ? OP_LEU : OP_LEI, c, i, last);
            int up = emit(OP_JNZ, c);
            emit(OP_CONSTI, step, 0, 0, -1);
            patch(up);
        } else {  // counts 1..n
            mov(i, step);
            emit(uns ? OP_LEU : OP_LEI, c, i, last);
            none = emit(OP_JZ, c);
        }
        int start = here();
        if (!s.name.empty()) {  // a new variable every time, as in for (auto x : v)
            int r = alloc();
            mov(r, i);
            note(*bindValue(s.name, t, r, s.pos));
        }
        loopBody(s.then, br, co);
        for (int x : co) patch(x);
        emit(OP_EQI, c, i, last);  // before the step, which could overflow
        int end = emit(OP_JNZ, c);
        emit(OP_ADDI, i, i, step);
        emit(OP_JMP, 0, 0, 0, start);
        patch(end);
        if (none >= 0) patch(none);
        for (int x : br) patch(x);
        popScope();
    }
    void rangeFor(const Stmt& s) {
        F->f->hasLoop = true;
        pushScope();
        Type* list = nullptr;
        if (s.expr->kind == Ex::Init && !s.expr->type) {  // for (int x : {1, 2, 3})
            if (s.expr->a.empty() && s.type->name == "auto") fail(s.expr->pos, "빈 목록은 타입을 알 수 없습니다");
            list = vec(s.type->name == "auto" ? typeOf(s.expr->a[0], nullptr) : resolve(s.type.get(), F->m));
        }
        Val c = expr(s.expr, list);
        if (c.t->k == K::Set && s.type->ref && !s.type->isConst) {  // the elements of a set never change
            Stmt k = s;
            k.type = std::make_shared<TypeNode>(*s.type);
            k.type->isConst = true;
            k.expr = done(c, s.expr->pos);
            rangeFor(k);
            popScope();
            return;
        }
        at = s.pos;
        int o = alloc(), idx = alloc(), n = alloc(), k = alloc(), cont = alloc();
        mov(o, c.r);
        bool ref = s.type->ref && !s.type->isConst;
        if (ref && constRoot(s.expr)) constError(s.expr);
        Type* t = c.t;
        std::vector<int> br, co;
        auto elemVar = [&](Type* et, int r, bool owned) {
            if (s.type->name != "auto") {
                Type* w = resolve(s.type.get(), F->m);
                if (w != et) { Val v = own(convert({et, r, owned}, w, s.pos)); mov(r, v.r); et = w; owned = true; }
            }
            if (!s.type->ref && !owned) mov(r, own({et, r, false}, r).r);
            if (!s.names.empty() && isPy(et)) {
                Val l = callNat("python::__unpack", {r, constI((int64_t)s.names.size(), tInt, -1).r}, et);
                for (size_t i = 0; i < s.names.size(); i++) bindValue(s.names[i], et, pyPart(l, (int)i).r, s.pos)->isConst = s.type->isConst;
                return;
            }
            if (!s.names.empty()) {
                if (et->k != K::Struct || et->fields.size() != s.names.size()) fail(s.pos, et->str() + "을(를) 나눌 수 없습니다");
                for (size_t i = 0; i < s.names.size(); i++) {
                    int f = alloc();
                    emit(ref ? OP_FIELDADDR : OP_FIELD, f, r, 0, (int64_t)i);
                    Local* l = ref ? declareLocal(s.names[i], et->fields[i], f, s.pos) : bindValue(s.names[i], et->fields[i], f, s.pos);
                    if (ref) l->mem = l->isRef = true;
                    l->isConst = s.type->isConst;
                    l->shared = s.type->ref;
                }
                return;
            }
            Local* l = bindValue(s.name, et, r, s.pos);
            l->isConst = s.type->isConst;
            l->shared = s.type->ref;
            note(*l);
        };
        if (t->k == K::Channel) {
            if (ref) fail(s.pos, "channel의 값은 참조로 받을 수 없습니다");
            int start = here(), r = alloc();
            emit(OP_RECV, r, o, cont);
            int j = emit(OP_JZ, cont);
            elemVar(t->elem, r, true);
            loopBody(s.then, br, co);
            for (int x : co) F->f->code[x].imm = start;
            emit(OP_JMP, 0, 0, 0, start);
            patch(j);
            for (int x : br) patch(x);
            popScope();
            return;
        }
        if (isPy(t)) {
            if (ref) fail(s.pos, "파이썬 값은 참조로 받을 수 없습니다. auto로 받으세요");
            mov(o, callNat("python::__iter", {o}, t).r);
            int start = here(), r = alloc();
            mov(r, callNat("python::__next", {o}, t).r);
            int j = emit(OP_JZ, r);
            elemVar(t, r, true);
            loopBody(s.then, br, co);
            for (int x : co) F->f->code[x].imm = start;
            emit(OP_JMP, 0, 0, 0, start);
            patch(j);
            for (int x : br) patch(x);
            popScope();
            return;
        }
        int keys = -1;
        if (t->k == K::Map || t->k == K::Set) { keys = alloc(); emit(OP_ITERMAP, keys, o, 0, vec(t->key)->id); }
        else if (!seq(t) && t->k != K::String && t->k != K::Json) fail(s.expr->pos, t->str() + "은(는) 반복할 수 없습니다");
        emit(OP_CONSTI, idx);
        int start = here();
        int in = F->top;
        if (t->k == K::Json) mov(n, callNat("json.size", {o}, tInt).r);
        else emit(OP_LEN, n, keys >= 0 ? keys : o, 0, t->k == K::String ? offsetof(Str, len) : offsetof(Vec, len));
        F->top = in;
        emit(OP_LTI, cont, idx, n);
        int j = emit(OP_JZ, cont);
        int r = alloc();
        if (t->k == K::Vector) {
            if (ref && s.names.empty()) {
                emit(OP_VECADDR, r, o, idx);
                if (s.type->name != "auto" && resolve(s.type.get(), F->m) != t->elem) fail(s.pos, "참조의 타입이 다릅니다: " + t->elem->str());
                Local* l = declareLocal(s.name, t->elem, r, s.pos);
                l->mem = l->isRef = true;
            } else { emit(OP_VECGET, r, o, idx); elemVar(t->elem, r, false); }
        } else if (t->k == K::String) {
            if (ref) fail(s.pos, "string의 char는 참조로 받을 수 없습니다. s[i]를 쓰세요");
            emit(OP_SGETC, r, o, idx);
            elemVar(tChar, r, true);
        } else if (t->k == K::Json) {
            mov(r, callNat("json.at", {o, idx}, tJson).r);
            elemVar(tJson, r, true);
        } else {
            emit(OP_VECGET, k, keys, idx);
            Val has = callNat("map.contains", {o, k}, tBool);
            co.push_back(emit(OP_JZ, has.r));  // erased while iterating
            if (t->k == K::Set) { mov(r, k); elemVar(t->key, r, false); }
            else {
            int p = alloc();
            emit(OP_MAPADDR, p, o, k);
            if (s.names.size() == 2) {
                if (ref) {
                    int kr = r;
                    mov(kr, k);
                    Local* l = declareLocal(s.names[0], t->key, kr, s.pos);
                    l->isConst = l->shared = true;
                    l = declareLocal(s.names[1], t->elem, p, s.pos);
                    l->mem = l->isRef = true;
                } else {
                    int v = alloc();
                    mov(r, own({t->key, k, false}, r).r);
                    emit(OP_LOAD, v, p);
                    mov(v, own({t->elem, v, false}, v).r);
                    bindValue(s.names[0], t->key, r, s.pos);
                    bindValue(s.names[1], t->elem, v, s.pos);
                }
            } else {
                int b = alloc(), v = alloc();
                mov(b, own({t->key, k, false}, b).r);
                emit(OP_LOAD, v, p);
                mov(v, own({t->elem, v, false}, v).r);
                emit(OP_NEWSTRUCT, r, b, 2, pairOf(t->key, t->elem)->id);
                bindValue(s.name, pairOf(t->key, t->elem), r, s.pos)->isConst = s.type->ref;
            }
            }
        }
        loopBody(s.then, br, co);
        for (int x : co) patch(x);
        emit(OP_INC, idx, 0, 0, 1);
        emit(OP_JMP, 0, 0, 0, start);
        patch(j);
        for (int x : br) patch(x);
        popScope();
    }
    void ret(const Stmt& s) {
        if (!s.expr) {
            if (F->deduce && !F->ret) F->ret = tVoid;
            if (F->ret && F->ret->k != K::Void) fail(s.pos, F->ret->str() + " 값을 return해야 합니다");
            emit(OP_RET);
            return;
        }
        if (F->ret && F->ret->k == K::Void) fail(s.pos, "void 함수는 값을 return할 수 없습니다");
        if (F->retRef) {
            LVal v = lval(s.expr);
            if (v.t != F->ret) fail(s.expr->pos, "반환 타입이 " + F->ret->str() + "&인데 " + v.t->str() + "입니다");
            if (v.k != LVal::Mem && v.k != LVal::Deref) fail(s.expr->pos, v.k == LVal::Reg ? "지역 변수의 참조는 반환할 수 없습니다" : "이 값은 참조로 반환할 수 없습니다");
            mov(0, addressOf(v, s.expr->pos));
            emit(OP_RET);
            return;
        }
        int r = alloc();
        Local* l = s.expr->kind == Ex::Name ? findLocal(s.expr->text) : nullptr;
        if (l && !l->mem && !l->shared && !l->captured && (!F->ret || F->ret == l->t)) {
            if (!F->ret) F->ret = l->t;
            mov(0, l->r);  // local dies here, no copy needed
        } else {
            if (F->ret) into(s.expr, F->ret, r);
            else {
                Val v = own(expr(s.expr));
                if (v.t->k == K::Null) fail(s.expr->pos, "람다의 반환 타입을 -> T 로 적어 주세요");
                F->ret = v.t;
                mov(r, v.r);
            }
            mov(0, r);
        }
        emit(OP_RET);
    }
    void go(ExprP e) {
        if (e->kind != Ex::Call) fail(e->pos, "go 뒤에는 함수 호출이 와야 합니다: go f(x);");
        ExprP c = e->a[0];
        std::vector<ExprP> args(e->a.begin() + 1, e->a.end());
        FuncSym* f = nullptr;
        int self = -1;
        int base = F->top;
        if (c->kind == Ex::Name && !findLocal(c->text)) {
            Sym* s = lookup(c->text, F->m, c->pos);
            if (s && s->f && s->f->index >= 0) f = choose(s->f, args, e->pos);
        } else if (c->kind == Ex::Member) {
            Val o = expr(c->a[0]);
            if (o.t->k == K::Pointer) f = findMethod(o.t->elem, c->text);
            if (f && f->native.empty()) f = choose(f, args, e->pos);
            if (f) { emit(OP_NULLCHK, o.r); self = o.r; }
        }
        if (f && f->index >= 0) {
            if (args.size() > f->params.size() || args.size() < f->required()) fail(e->pos, f->d->name + "은(는) 인자가 " + std::to_string(f->params.size()) + "개 필요합니다");
            if (self >= 0) { F->top = std::max(F->top, self + 1); }
            for (auto& x : args) if (x->kind == Ex::Done) F->top = std::max(F->top, x->reg + 1);
            base = F->top;
            if (self >= 0) { int r = alloc(); mov(r, self); }
            for (size_t i = 0; i < args.size(); i++) {
                if (f->ref[i] == '&') fail(args[i]->pos, "go로 실행하는 함수에는 참조(&)를 넘길 수 없습니다. channel이나 포인터를 쓰세요");
                arg(args[i], f->params[i], 0);
            }
            for (size_t i = args.size(); i < f->params.size(); i++) defaultArg(f, i);
            at = e->pos;
            emit(OP_SPAWN, base, -1, F->top - base, f->index);
            return;
        }
        F->top = base;
        bool lam = c->kind == Ex::Lambda || (c->kind == Ex::Name && findLocal(c->text));
        if (!lam) {  // built-in or foreign call: wrap it in a [=] lambda
            auto l = std::make_shared<Expr>();
            l->kind = Ex::Lambda; l->pos = e->pos; l->capture = '=';
            l->body = std::make_shared<Stmt>();
            l->body->kind = St::Block; l->body->pos = e->pos;
            auto x = std::make_shared<Stmt>();
            x->kind = St::Expr; x->pos = e->pos; x->expr = e;
            l->body->body.push_back(x);
            Val v = lambda(l, nullptr);
            emit(OP_SPAWN, alloc(), v.r, 0);
            return;
        }
        Val v = expr(c);
        if (v.t->k != K::Func) fail(c->pos, "go 뒤에는 함수 호출이 와야 합니다");
        if (args.size() != v.t->fields.size()) fail(e->pos, "인자 개수가 맞지 않습니다");
        int k = alloc();
        mov(k, v.r);
        base = F->top;
        for (size_t i = 0; i < args.size(); i++) {
            if (v.t->fieldNames[i] == "&") fail(args[i]->pos, "go로 실행하는 함수에는 참조(&)를 넘길 수 없습니다");
            arg(args[i], v.t->fields[i], 0);
        }
        at = e->pos;
        emit(OP_SPAWN, base, k, (int)args.size());
    }
    void select(const Stmt& s) {
        std::vector<const SelectCase*> cs;
        const SelectCase* def = nullptr;
        for (auto& c : s.cases) { if (c.isDefault) def = &c; else cs.push_back(&c); }
        int n = (int)cs.size();
        if (n > 60) fail(s.pos, "select의 case가 너무 많습니다");
        int base = F->top;
        for (int i = 0; i < std::max(2, 2 * n); i++) alloc();
        int in = F->top;
        int64_t mask = def ? 1LL << 62 : 0;
        std::vector<Type*> et;
        for (int i = 0; i < n; i++) {
            Val c = expr(cs[i]->chan);
            if (c.t->k != K::Channel) fail(cs[i]->pos, "select의 case에는 channel이 와야 합니다");
            mov(base + i, c.r);
            et.push_back(c.t->elem);
            if (cs[i]->isSend) { mask |= 1LL << i; into(cs[i]->value, c.t->elem, base + n + i); }
            F->top = in;
        }
        at = s.pos;
        emit(OP_SELECT, base, 0, n, mask);
        std::vector<int> ends;
        for (int i = 0; i <= n; i++) {
            if (i == n && !def) break;
            int k = alloc(), c = alloc();
            emit(OP_CONSTI, k, 0, 0, i);
            emit(OP_EQI, c, base, k);
            int j = emit(OP_JZ, c);
            F->top = in;
            pushScope();
            if (i < n && !cs[i]->name.empty()) {
                if (cs[i]->declType) {
                    int r = alloc();
                    Type* t = cs[i]->declType->name == "auto" ? et[i] : resolve(cs[i]->declType.get(), F->m);
                    mov(r, convert({et[i], base + 1, true}, t, cs[i]->pos).r);
                    F->top = r + 1;
                    note(*bindValue(cs[i]->name, t, r, cs[i]->pos));
                } else {
                    auto nm = std::make_shared<Expr>();
                    nm->kind = Ex::Name; nm->pos = cs[i]->pos; nm->text = cs[i]->name;
                    if (constRoot(nm)) constError(nm);
                    LVal l = lval(nm);
                    storeL(l, convert({et[i], base + 1, true}, l.t, cs[i]->pos).r);
                    changed(nm);
                }
            }
            stmt(i < n ? cs[i]->body : def->body);
            popScope();
            F->top = in;
            ends.push_back(emit(OP_JMP));
            patch(j);
        }
        for (int e : ends) patch(e);
    }

    // ---------- top level ----------
    void function(FuncSym* f) {
        Fn fn;
        fn.f = P->funcs[f->index];
        fn.m = f->m;
        fn.ret = f->ret;
        fn.retRef = f->retRef;
        fn.self = f->self ? structOf[f->self] : nullptr;
        F = &fn;
        at = f->d->pos;
        collectBoxed(f->d->body, fn.boxed);
        pushScope();
        if (f->self) declareLocal("this", compose(K::Pointer, f->self), alloc(), f->d->pos);
        for (size_t i = 0; i < f->params.size(); i++) {
            auto& p = f->d->params[i];
            Local* l = declareLocal(p.name, f->params[i], alloc(), p.pos);
            l->mem = l->isRef = f->ref[i] == '&';
            l->isConst = p.type->isConst;
            l->shared = f->ref[i] == 'c';
        }
        fn.f->nparams = fn.top;
        fn.f->retType = f->ret->id;
        for (auto* p : f->params) fn.f->paramKinds.push_back(p->k);
        for (auto& l : fn.locals) {
            if (!l.mem && l.name != "this" && fn.boxed.count(l.name)) { emit(OP_BOX, l.r, l.r); l.mem = true; }
            if (gRewind) note(l);
        }
        if (f->d->isCtor) memberInits(f);
        body(f->d->body);
        F = nullptr;
    }
    void setField(int i, Val v) {
        int self = selfReg(), a = alloc();
        emit(OP_FIELDADDR, a, self, 0, i);
        emit(OP_STORE, a, v.r);
    }
    void memberInits(FuncSym* f) {
        Type* t = f->self;
        auto& in = f->d->inits;
        if (in.size() == 1 && in[0].first == t->name) {  // P() : P(0) {}
            callSym(structOf[t]->ctors, in[0].second->a, in[0].second->pos, selfReg(), true);
            return;
        }
        std::map<int, ExprP> byField;  // C++ initializes in the order of declaration
        for (auto& [n, e] : in) if (!byField.emplace(fieldIndex(t, n, e->pos), e).second) fail(e->pos, "멤버 '" + n + "'을(를) 두 번 초기화합니다");
        for (auto& [i, e] : byField) {
            int save = F->top;
            Type* ft = t->fields[i];
            Val v;
            bool same = e->a.size() == 1 && !untyped(e->a[0]) && typeOf(e->a[0], nullptr) == ft;
            if (same) v = own(expr(e->a[0], ft));
            else if (e->braces) v = braces(ft, e->a, e->pos, -1);
            else v = construct(ft, e->a, e->pos, -1);
            setField(i, own(convert(v, ft, e->pos)));
            F->top = save;
        }
    }
    // Functions the runtime calls to make a new object of a struct with member initializers or constructors.
    void hooks(StructSym* s, Module* m) {
        Type* t = s->t;
        if (t->k != K::Struct) return;
        bool any = false;
        for (auto& f : s->d->fields) any |= f.def != nullptr;
        at = s->d->pos;
        if (any) {
            Fn fn;
            t->rawFn = (int)P->funcs.size();
            synth(m, fn, t->name + " 멤버 초기값");
            fn.self = s;
            int r = alloc();
            emit(OP_NEWSTRUCT, r, -1, 0, t->id);
            declareLocal("this", compose(K::Pointer, t), r, s->d->pos);
            for (size_t i = 0; i < s->d->fields.size(); i++) {
                auto& f = s->d->fields[i];
                if (!f.def) continue;
                int v = alloc();
                into(f.def, t->fields[i], v);
                setField((int)i, {t->fields[i], v, true});
                F->top = r + 1;
            }
            emit(OP_RET);
            F = nullptr;
        }
        if (FuncSym* c = defaultCtor(s)) {
            Fn fn;
            t->newFn = (int)P->funcs.size();
            synth(m, fn, t->name + "()");
            int r = alloc();
            emit(OP_NEWSTRUCT, r, 0, 0, t->id);
            callOne(c, {}, s->d->pos, r, true);
            emit(OP_RET);
            F = nullptr;
        }
    }
    Function* synth(Module* m, Fn& fn, const std::string& name) {
        auto* f = new Function;
        f->name = name;
        fn.f = f; fn.m = m; fn.ret = tVoid;
        P->funcs.push_back(f);
        F = &fn;
        pushScope();
        return f;
    }
    void globals(Module* m) {
        if (m->unit.globals.empty()) return;
        Fn fn;
        P->initFuncs.push_back((int)P->funcs.size());
        synth(m, fn, "전역 초기화");
        for (auto& [st, priv] : m->unit.globals) {
            GlobalSym* g = m->syms[st->name].g;
            at = st->pos;
            int r = alloc(), a = alloc();
            if (!g->t) {
                if (!st->expr) fail(st->pos, "auto 변수는 초기값이 필요합니다");
                Val v = own(expr(st->expr));
                if (v.t->k == K::Void || v.t->k == K::Null) fail(st->pos, "타입을 알 수 없습니다");
                g->t = v.t;
                mov(r, v.r);
            } else if (st->expr) into(st->expr, g->t, r);
            else mov(r, construct(g->t, st->args, st->pos, r).r);
            emit(OP_GLOBAL, a, 0, 0, g->index);
            emit(OP_STORE, a, r);
            g->ready = true;
            noteGlobal(g);
            F->top = 0;
        }
        emit(OP_RET);
        F = nullptr;
    }
    void examples(FuncSym* f) {
        for (auto& ex : f->d->examples) {
            Fn fn;
            P->examples.push_back((int)P->funcs.size());
            synth(f->m, fn, f->d->name + " example");
            at = ex.pos;
            if (f->ret->k == K::Void) fail(ex.pos, "void 함수에는 example을 붙일 수 없습니다");
            int a = alloc(), b = alloc();
            for (char r : f->ref) if (r == '&') fail(ex.pos, "참조 매개변수가 있는 함수에는 example을 붙일 수 없습니다");
            mov(a, callOne(f, ex.args, ex.pos, -1, false).r);
            F->top = 2;
            into(ex.expect, f->ret, b);
            at = ex.pos;
            emit(OP_EXAMPLE, a, b, f->ret->id, str(f->d->name));
            emit(OP_RET);
            F = nullptr;
        }
    }

    Compiled run(const std::string& path) {
        tVoid = prim(K::Void); tBool = prim(K::Bool); tChar = prim(K::Char); tInt = primInt(K::Int, 32, false); tDouble = primInt(K::Double, 64, false);
        tString = prim(K::String); tNull = prim(K::Null); tJson = prim(K::Json); tWG = prim(K::WaitGroup); tMutex = prim(K::Mutex); tError = prim(K::Error);
        tShort = primInt(K::Int, 16, false); tLong = primInt(K::Int, 64, false); tUShort = primInt(K::Int, 16, true); tUInt = primInt(K::Int, 32, true);
        tULong = primInt(K::ULong, 64, true); tUChar = primInt(K::Char, 8, true); tFloat = primInt(K::Double, 32, false);
        tBig = prim(K::BigInt);
        tNum = prim(K::Number);
        tOStream = prim(K::Stream); tOStream->name = "ostream"; tIStream = prim(K::Stream); tIStream->name = "istream";
        vec(tString); vec(tInt); vec(tDouble); vec(tBool); vec(tChar);
        Module* root = loadModule(path, fs::path(path).stem().string(), {});
        declare();
        for (auto* m : order) globals(m);
        for (auto* m : order) {
            for (auto& s : m->unit.structs) {
                hooks(m->syms[s->name].s, m);
                for (auto& d : s->methods) if (FuncSym* f = symOf[d.get()]; f->index >= 0) function(f);
            }
            for (auto& d : m->unit.funcs) {
                FuncSym* f = symOf[d.get()];
                if (f->index >= 0) { function(f); examples(f); }
            }
        }
        auto it = root->syms.find("main");
        if (checkOnly && (it == root->syms.end() || !it->second.f)) return {P, ffi, 0};
        if (it == root->syms.end() || !it->second.f) fail({root->file, 1, 1}, "main 함수가 없습니다. int main() { ... } 을 추가하세요");
        if (it->second.f->next) fail(it->second.f->next->d->pos, "main은 하나만 있어야 합니다");
        if (!it->second.f->params.empty()) fail(it->second.f->d->pos, "main은 인자를 받지 않습니다. import os; 후 os.args()를 쓰세요");
        P->mainFunc = it->second.f->index;
        P->files = gSources.names;
        P->sources = gSources.texts;
        P->links = links;
        std::string inc;
        for (auto& l : foreignLines) inc += l + "\n";
        if (ffiCount) {
            std::string err;
            if (!ffi->compile(P->ffiSource, ffiCount, err)) fail({root->file, 1, 1}, "C++ 연동 코드를 컴파일할 수 없습니다: " + err);
            P->ffiSource = inc + ffiPreamble + P->ffiSource;
        }
        return {P, ffi, ffiCount};
    }
};

}  // namespace

Compiled compileFile(const std::string& path, bool rewind, bool checkOnly) {
    gRewind = rewind;
    Compiler c;
    c.checkOnly = checkOnly;
    return c.run(path);
}
