// Methods of string, vector, map and json, plus the global functions.
#include "runtime.h"
#include <algorithm>
#include <cmath>
#include <cstring>

#define S(i) ((Str*)a[i].p)
#define V(i) ((Vec*)a[i].p)
#define M(i) ((MapObj*)a[i].p)
#define J(i) ((JsonVal*)a[i].p)
static inline std::string_view sv(Slot s) { auto* x = (Str*)s.p; return {x->data, (size_t)x->len}; }
static inline Slot ret(const std::string& s) { return SP(mkStr(s)); }
static Slot strVec(const std::vector<std::string>& v) {
    Vec* o = mkVec(vecOf(K::String), (int64_t)v.size());
    for (size_t i = 0; i < v.size(); i++) o->data[i].p = mkStr(v[i]);
    return SP(o);
}

// ---------- string ----------
NATIVE("string.substr") {
    int64_t n = S(0)->len, p = a[1].i, k = a[2].i;
    if (p < 0 || p > n) rtError(c, "substr 시작 위치 " + std::to_string(p) + "가 범위를 벗어났습니다 (크기 " + std::to_string(n) + ")");
    a[0].p = mkStr(S(0)->data + p, k < 0 ? n - p : std::min(k, n - p));
}
NATIVE("string.find") {
    if (a[2].i < 0) a[2].i = 0;
    auto p = sv(a[0]).find(sv(a[1]), a[2].i);
    a[0].i = p == std::string_view::npos ? -1 : (int64_t)p;
}
NATIVE("string.rfind") { auto p = sv(a[0]).rfind(sv(a[1])); a[0].i = p == std::string_view::npos ? -1 : (int64_t)p; }
NATIVE("string.split") {
    std::vector<std::string> o;
    auto s = sv(a[0]), d = sv(a[1]);
    if (d.empty()) {  // no separator: split on whitespace
        for (size_t i = 0; i < s.size();) {
            while (i < s.size() && isspace((unsigned char)s[i])) i++;
            size_t b = i;
            while (i < s.size() && !isspace((unsigned char)s[i])) i++;
            if (i > b) o.emplace_back(s.substr(b, i - b));
        }
    } else for (size_t b = 0;;) {
        size_t e = s.find(d, b);
        o.emplace_back(s.substr(b, e == s.npos ? s.npos : e - b));
        if (e == s.npos) break;
        b = e + d.size();
    }
    a[0] = strVec(o);
}
NATIVE("string.trim") {
    auto s = sv(a[0]);
    size_t b = 0, e = s.size();
    while (b < e && isspace((unsigned char)s[b])) b++;
    while (e > b && isspace((unsigned char)s[e - 1])) e--;
    a[0].p = mkStr(s.data() + b, e - b);
}
NATIVE("string.chars") {
    auto s = sv(a[0]);
    std::vector<std::string> o;
    for (size_t i = 0; i < s.size();) {
        unsigned char h = s[i];
        size_t n = h < 0x80 ? 1 : h >= 0xF0 ? 4 : h >= 0xE0 ? 3 : h >= 0xC0 ? 2 : 1, k = 1;
        while (k < n && i + k < s.size() && ((unsigned char)s[i + k] & 0xC0) == 0x80) k++;
        o.emplace_back(s.substr(i, k));
        i += k;
    }
    a[0] = strVec(o);
}
NATIVE("string.bytes") {
    Vec* v = mkVec(vecOf(K::Int), S(0)->len);
    for (int64_t i = 0; i < v->len; i++) v->data[i].i = (unsigned char)S(0)->data[i];
    a[0].p = v;
}
static std::string joinVec(Vec* v, std::string_view d) {
    std::string o;
    for (int64_t i = 0; i < v->len; i++) { if (i) o += d; o += sv(v->data[i]); }
    return o;
}
NATIVE("string.join") { a[0] = ret(joinVec(V(1), sv(a[0]))); }
NATIVE("vector.join") { a[0] = ret(joinVec(V(0), sv(a[1]))); }
NATIVE("string.replace") {
    auto s = sv(a[0]), f = sv(a[1]), t = sv(a[2]);
    if (f.empty()) return;
    std::string o;
    size_t b = 0, e;
    while ((e = s.find(f, b)) != s.npos) { o += s.substr(b, e - b); o += t; b = e + f.size(); }
    a[0] = ret(o + std::string(s.substr(b)));
}
NATIVE("string.upper") { Str* s = mkStr(S(0)->data, S(0)->len); for (int64_t i = 0; i < s->len; i++) if (s->data[i] >= 'a' && s->data[i] <= 'z') s->data[i] -= 32; a[0].p = s; }
NATIVE("string.lower") { Str* s = mkStr(S(0)->data, S(0)->len); for (int64_t i = 0; i < s->len; i++) if (s->data[i] >= 'A' && s->data[i] <= 'Z') s->data[i] += 32; a[0].p = s; }
NATIVE("string.starts_with") { a[0].i = sv(a[0]).starts_with(sv(a[1])); }
NATIVE("string.ends_with") { a[0].i = sv(a[0]).ends_with(sv(a[1])); }
NATIVE("string.contains") { a[0].i = sv(a[0]).find(sv(a[1])) != std::string_view::npos; }
NATIVE("string.push_back") { char ch = (char)a[1].i; strAppend(S(0), &ch, 1); }
NATIVE("string.pop_back") { if (!S(0)->len) rtError(c, "빈 string에서 pop_back을 했습니다"); S(0)->data[--S(0)->len] = 0; }
NATIVE("string.clear") { S(0)->len = 0; S(0)->data[0] = 0; }
NATIVE("string.back") { if (!S(0)->len) rtError(c, "빈 string에서 back을 했습니다"); a[0].i = (int8_t)S(0)->data[S(0)->len - 1]; }
NATIVE("string.front") { if (!S(0)->len) rtError(c, "빈 string에서 front를 했습니다"); a[0].i = (int8_t)S(0)->data[0]; }
NATIVE("string.reverse") { std::reverse(S(0)->data, S(0)->data + S(0)->len); }
NATIVE("string.fill") { if (a[0].i < 0) rtError(c, "크기는 0 이상이어야 합니다"); a[0] = ret(std::string(a[0].i, (char)a[1].i)); }
NATIVE("stoi") {
    std::string s = toStd(a[0]);
    char* e;
    errno = 0;
    int64_t v = strtoll(s.c_str(), &e, 10);
    if (e == s.c_str() || errno) rtError(c, "stoi: \"" + s + "\"는 정수로 바꿀 수 없습니다");
    a[0].i = v;
}
NATIVE("stod") {
    std::string s = toStd(a[0]);
    char* e;
    double v = strtod(s.c_str(), &e);
    if (e == s.c_str()) rtError(c, "stod: \"" + s + "\"는 숫자로 바꿀 수 없습니다");
    a[0].d = v;
}

// ---------- vector ----------
NATIVE("vector.push_back") { vecPush(V(0), a[1]); }
NATIVE("vector.pop_back") { if (!V(0)->len) rtError(c, "빈 vector에서 pop_back을 했습니다"); V(0)->len--; }
NATIVE("vector.clear") { V(0)->len = 0; }
NATIVE("vector.back") { if (!V(0)->len) rtError(c, "빈 vector에서 back을 했습니다"); a[0] = V(0)->data[V(0)->len - 1]; }
NATIVE("vector.front") { if (!V(0)->len) rtError(c, "빈 vector에서 front를 했습니다"); a[0] = V(0)->data[0]; }
static void range(Ctx* c, int64_t i, int64_t n) {
    if (i < 0 || i >= n) rtError(c, "인덱스 " + std::to_string(i) + "가 범위를 벗어났습니다 (크기 " + std::to_string(n) + ")");
}
NATIVE("vector.insert") {
    Vec* v = V(0);
    int64_t i = a[1].i;
    range(c, i, v->len + 1);
    vecPush(v, a[2]);
    memmove(v->data + i + 1, v->data + i, (v->len - 1 - i) * sizeof(Slot));
    v->data[i] = a[2];
}
NATIVE("vector.erase") {
    Vec* v = V(0);
    range(c, a[1].i, v->len);
    memmove(v->data + a[1].i, v->data + a[1].i + 1, (v->len - 1 - a[1].i) * sizeof(Slot));
    v->len--;
}
NATIVE("vector.resize") {
    Vec* v = V(0);
    int64_t n = a[1].i;
    if (n < 0 || n > (1LL << 40)) rtError(c, "vector 크기가 잘못되었습니다: " + std::to_string(n));
    if (n > v->cap) { Vec* w = mkVec(v->t, n); if (v->len) memcpy(w->data, v->data, v->len * sizeof(Slot)); v->data = w->data; v->cap = n; }
    bool obj = v->t->elem->isObj();
    for (int64_t i = v->len; i < n; i++) v->data[i] = obj ? deepCopy(v->t->elem, a[2]) : a[2];
    v->len = n;
}
static int64_t vfind(Vec* v, Slot x) { for (int64_t i = 0; i < v->len; i++) if (deepEq(v->t->elem, v->data[i], x)) return i; return -1; }
NATIVE("vector.contains") { a[0].i = vfind(V(0), a[1]) >= 0; }
NATIVE("vector.find") { a[0].i = vfind(V(0), a[1]); }
NATIVE("vector.reverse") { std::reverse(V(0)->data, V(0)->data + V(0)->len); }
static int cmp(Type* t, Slot x, Slot y) {
    if (t->k == K::Vector) {
        auto *p = (Vec*)x.p, *q = (Vec*)y.p;
        for (int64_t i = 0; i < std::min(p->len, q->len); i++) if (int r = cmp(t->elem, p->data[i], q->data[i])) return r;
        return p->len < q->len ? -1 : p->len > q->len;
    }
    if (t->k == K::Struct) {
        for (size_t i = 0; i < t->fields.size(); i++) if (int r = cmp(t->fields[i], ((StructObj*)x.p)->f[i], ((StructObj*)y.p)->f[i])) return r;
        return 0;
    }
    SlotLess l{t->k};
    return l(x, y) ? -1 : l(y, x);
}
NATIVE("sort") {
    Vec* v = V(0);
    Type* e = v->t->elem;
    if (e->k == K::Double) std::sort(v->data, v->data + v->len, [](Slot x, Slot y) { return x.d < y.d || (y.d != y.d && x.d == x.d); });
    else if (!e->isObj()) std::sort(v->data, v->data + v->len, [](Slot x, Slot y) { return x.i < y.i; });
    else {
        // The sort's scratch buffer is invisible to the GC, but nothing allocates from the GC heap meanwhile.
        std::stable_sort(v->data, v->data + v->len, [&](Slot x, Slot y) { return cmp(e, x, y) < 0; });
    }
}
NATIVE("sort_by") {
    Vec* v = V(0);
    auto* k = (Closure*)a[1].p;
    if (!k) rtError(c, "빈 비교 함수입니다");
    // Work on a private copy: the comparator may run arbitrary code, and the copy keeps every element alive.
    Vec* keep = mkVec(v->t, v->len);
    if (!v->len) return;
    memcpy(keep->data, v->data, v->len * sizeof(Slot));
    std::vector<Slot, gc_allocator<Slot>> w(v->data, v->data + v->len);
    Slot* R = a + 2;
    bool obj = v->t->elem->isObj();
    std::stable_sort(w.begin(), w.end(), [&](Slot x, Slot y) {
        R[0] = obj ? deepCopy(v->t->elem, x) : x;
        R[1] = obj ? deepCopy(v->t->elem, y) : y;
        for (int64_t i = 0; i < k->ncap; i++) R[2 + i] = k->caps[i];
        ddakCall(c, k->fn, R);
        return R[0].i != 0;
    });
    if (v->len == (int64_t)w.size()) memcpy(v->data, w.data(), w.size() * sizeof(Slot));
    GC_reachable_here(keep);
}

// ---------- map / struct ----------
NATIVE("error.what") { if (!a[0].p) a[0].p = mkStr("", 0); }
NATIVE("map.size") { a[0].i = (int64_t)M(0)->m.size(); }
NATIVE("map.contains") { a[0].i = M(0)->m.count(a[1]); }
NATIVE("map.erase") { M(0)->m.erase(a[1]); }
NATIVE("map.clear") { M(0)->m.clear(); }
NATIVE("struct.assign") { auto *d = (StructObj*)a[0].p, *s = (StructObj*)a[1].p; for (size_t i = 0; i < d->t->fields.size(); i++) d->f[i] = s->f[i]; }
NATIVE("panic") { rtError(c, toStd(a[0])); }

// ---------- math ----------
#define MATH(n) NATIVE_IMPL("math." #n, m_##n) { a[0].d = std::n(a[0].d); }
MATH(sqrt) MATH(floor) MATH(ceil) MATH(round) MATH(sin) MATH(cos) MATH(tan) MATH(asin) MATH(acos) MATH(atan)
MATH(exp) MATH(log) MATH(log2) MATH(log10) MATH(fabs)
#define MATH2(n) NATIVE_IMPL("math." #n, m_##n) { a[0].d = std::n(a[0].d, a[1].d); }
MATH2(pow) MATH2(atan2) MATH2(hypot) MATH2(fmod)

// ---------- json ----------
static JsonVal* jnew(JsonVal::T t) { auto* v = new (GC) JsonVal(); v->t = t; return v; }
namespace {
struct JP {
    Ctx* c;
    const std::string& s;
    size_t p = 0;
    int depth = 0;
    [[noreturn]] void bad(const char* w) { rtError(c, std::string("json 해석 실패 (") + std::to_string(p) + "번째 바이트): " + w); }
    void ws() { while (p < s.size() && strchr(" \t\r\n", s[p])) p++; }
    unsigned hex4() {
        if (p + 4 > s.size()) bad("\\u가 잘렸습니다");
        unsigned v = 0;
        for (int i = 0; i < 4; i++) {
            char h = s[p++];
            if (!isxdigit((unsigned char)h)) bad("잘못된 \\u입니다");
            v = v * 16 + (isdigit((unsigned char)h) ? h - '0' : (h | 32) - 'a' + 10);
        }
        return v;
    }
    Str* str() {
        std::string o;
        p++;
        while (true) {
            if (p >= s.size()) bad("문자열이 닫히지 않았습니다");
            char ch = s[p++];
            if (ch == '"') break;
            if (ch != '\\') { o += ch; continue; }
            if (p >= s.size()) bad("문자열이 닫히지 않았습니다");
            ch = s[p++];
            switch (ch) {
                case 'n': o += '\n'; break; case 't': o += '\t'; break; case 'r': o += '\r'; break;
                case 'b': o += '\b'; break; case 'f': o += '\f'; break;
                case '"': case '\\': case '/': o += ch; break;
                case 'u': {
                    unsigned u = hex4();
                    if (u >= 0xD800 && u < 0xDC00 && s.compare(p, 2, "\\u") == 0) { p += 2; u = 0x10000 + ((u - 0xD800) << 10) + ((hex4() - 0xDC00) & 0x3FF); }
                    if (u < 0x80) o += (char)u;
                    else if (u < 0x800) { o += (char)(0xC0 | u >> 6); o += (char)(0x80 | (u & 63)); }
                    else if (u < 0x10000) { o += (char)(0xE0 | u >> 12); o += (char)(0x80 | (u >> 6 & 63)); o += (char)(0x80 | (u & 63)); }
                    else { o += (char)(0xF0 | u >> 18); o += (char)(0x80 | (u >> 12 & 63)); o += (char)(0x80 | (u >> 6 & 63)); o += (char)(0x80 | (u & 63)); }
                    break;
                }
                default: bad("잘못된 이스케이프입니다");
            }
        }
        return mkStr(o);
    }
    JsonVal* val() {
        ws();
        if (p >= s.size()) bad("값이 없습니다");
        if (++depth > 1000) bad("너무 깊습니다");
        JsonVal* v;
        char ch = s[p];
        if (ch == '{') {
            v = jnew(JsonVal::Obj);
            p++;
            ws();
            if (p < s.size() && s[p] == '}') p++;
            else while (true) {
                ws();
                if (p >= s.size() || s[p] != '"') bad("키가 필요합니다");
                Str* k = str();
                ws();
                if (p >= s.size() || s[p++] != ':') bad("':'이 필요합니다");
                v->obj.push_back({k, val()});
                ws();
                if (p < s.size() && s[p] == ',') { p++; continue; }
                if (p < s.size() && s[p] == '}') { p++; break; }
                bad("',' 또는 '}'가 필요합니다");
            }
        } else if (ch == '[') {
            v = jnew(JsonVal::Arr);
            p++;
            ws();
            if (p < s.size() && s[p] == ']') p++;
            else while (true) {
                v->arr.push_back(val());
                ws();
                if (p < s.size() && s[p] == ',') { p++; continue; }
                if (p < s.size() && s[p] == ']') { p++; break; }
                bad("',' 또는 ']'가 필요합니다");
            }
        } else if (ch == '"') { v = jnew(JsonVal::Str); v->s = str(); }
        else if (s.compare(p, 4, "true") == 0) { v = jnew(JsonVal::Bool); v->i = 1; p += 4; }
        else if (s.compare(p, 5, "false") == 0) { v = jnew(JsonVal::Bool); p += 5; }
        else if (s.compare(p, 4, "null") == 0) { v = jnew(JsonVal::Null); p += 4; }
        else {
            char* e;
            const char* b = s.c_str() + p;
            if (ch != '-' && !isdigit((unsigned char)ch)) bad("알 수 없는 값입니다");
            v = jnew(JsonVal::Num);
            v->d = strtod(b, &e);
            std::string_view t(b, e - b);
            errno = 0;
            v->i = strtoll(b, nullptr, 10);
            v->isInt = t.find_first_of(".eE") == t.npos && !errno;
            if (!v->isInt) v->i = 0;
            p += t.size();
        }
        depth--;
        return v;
    }
};
}
JsonVal* jsonParse(Ctx* c, const std::string& s) {
    JP j{c, s};
    JsonVal* v = j.val();
    j.ws();
    if (j.p != s.size()) j.bad("뒤에 남는 글자가 있습니다");
    return v;
}
static void jstr(std::string& o, Str* s) {
    o += '"';
    char b[8];
    for (int64_t i = 0; i < s->len; i++) {
        unsigned char ch = s->data[i];
        if (ch == '"' || ch == '\\') { o += '\\'; o += (char)ch; }
        else if (ch == '\n') o += "\\n";
        else if (ch == '\t') o += "\\t";
        else if (ch == '\r') o += "\\r";
        else if (ch < 0x20) { snprintf(b, sizeof b, "\\u%04x", ch); o += b; }
        else o += (char)ch;
    }
    o += '"';
}
std::string jsonDump(JsonVal* v, int ind, int depth) {
    auto nl = [&](int d) { return ind < 0 ? std::string() : "\n" + std::string(ind * d, ' '); };
    std::string o;
    char b[40];
    switch (v->t) {
        case JsonVal::Null: return "null";
        case JsonVal::Bool: return v->i ? "true" : "false";
        case JsonVal::Num:
            if (v->isInt) return std::to_string(v->i);
            if (!std::isfinite(v->d)) return "null";
            for (int p = 15; p <= 17; p++) { snprintf(b, sizeof b, "%.*g", p, v->d); if (strtod(b, nullptr) == v->d) break; }
            return b;
        case JsonVal::Str: jstr(o, v->s); return o;
        case JsonVal::Arr:
            if (v->arr.empty()) return "[]";
            for (auto* x : v->arr) o += (o.empty() ? "[" : ",") + nl(depth + 1) + jsonDump(x, ind, depth + 1);
            return o + nl(depth) + "]";
        case JsonVal::Obj:
            if (v->obj.empty()) return "{}";
            for (auto& [k, x] : v->obj) {
                o += (o.empty() ? "{" : ",") + nl(depth + 1);
                jstr(o, k);
                o += (ind < 0 ? ":" : ": ") + jsonDump(x, ind, depth + 1);
            }
            return o + nl(depth) + "}";
    }
    return "";
}
JsonVal* toJson(Type* t, Slot s) {
    JsonVal* v;
    switch (t->k) {
        case K::Json: return (JsonVal*)s.p;
        case K::Bool: v = jnew(JsonVal::Bool); v->i = s.i; return v;
        case K::Int: v = jnew(JsonVal::Num); v->i = s.i; v->d = (double)s.i; v->isInt = true; return v;
        case K::Double: v = jnew(JsonVal::Num); v->d = s.d; return v;
        case K::Char: v = jnew(JsonVal::Str); { char ch = (char)s.i; v->s = mkStr(&ch, 1); } return v;
        case K::String: v = jnew(JsonVal::Str); v->s = (Str*)deepCopy(t, s).p; return v;
        case K::Vector: v = jnew(JsonVal::Arr); for (int64_t i = 0; i < ((Vec*)s.p)->len; i++) v->arr.push_back(toJson(t->elem, ((Vec*)s.p)->data[i])); return v;
        case K::Map: v = jnew(JsonVal::Obj); for (auto& [k, x] : ((MapObj*)s.p)->m) v->obj.push_back({mkStr(display(t->key, k)), toJson(t->elem, x)}); return v;
        case K::Struct: v = jnew(JsonVal::Obj); for (size_t i = 0; i < t->fields.size(); i++) v->obj.push_back({mkStr(t->fieldNames[i]), toJson(t->fields[i], ((StructObj*)s.p)->f[i])}); return v;
        case K::Pointer: return s.p ? toJson(t->elem, s) : jnew(JsonVal::Null);
        default: return jnew(JsonVal::Null);
    }
}
static const char* jname(JsonVal* v) { static const char* n[] = {"null", "bool", "숫자", "문자열", "배열", "객체"}; return n[v->t]; }
static JsonVal* jget(JsonVal* o, std::string_view k) { for (auto& [n, v] : o->obj) if (std::string_view(n->data, n->len) == k) return v; return nullptr; }
Slot fromJson(Ctx* c, Type* t, JsonVal* v) {
    auto bad = [&]() { rtError(c, std::string("json ") + jname(v) + "을(를) " + t->str() + "(으)로 바꿀 수 없습니다"); };
    switch (t->k) {
        case K::Json: return SP(v);
        case K::Bool: if (v->t == JsonVal::Null) return SI(0); if (v->t != JsonVal::Bool) bad(); return SI(v->i);
        case K::Int: if (v->t != JsonVal::Num) bad(); return SI(v->isInt ? v->i : (int64_t)v->d);
        case K::Double: if (v->t != JsonVal::Num) bad(); return SD(v->d);
        case K::String: if (v->t != JsonVal::Str) bad(); return SP(mkStr(v->s->data, v->s->len));
        case K::Vector: { if (v->t != JsonVal::Arr) bad(); Vec* o = mkVec(t, 0); for (auto* x : v->arr) vecPush(o, fromJson(c, t->elem, x)); return SP(o); }
        case K::Map: { if (v->t != JsonVal::Obj || t->key->k != K::String) bad(); auto* m = new (GC) MapObj(t); for (auto& [k, x] : v->obj) m->m[SP(k)] = fromJson(c, t->elem, x); return SP(m); }
        case K::Struct: {
            if (v->t != JsonVal::Obj) bad();
            auto* o = mkStruct(t);
            for (size_t i = 0; i < t->fields.size(); i++) { JsonVal* x = jget(v, t->fieldNames[i]); o->f[i] = x ? fromJson(c, t->fields[i], x) : defaultVal(t->fields[i]); }
            return SP(o);
        }
        default: bad();
    }
    return SI(0);
}
NATIVE("json.getk") {
    if (J(0)->t != JsonVal::Obj) rtError(c, std::string("json ") + jname(J(0)) + "에서 \"" + toStd(a[1]) + "\" 키를 찾을 수 없습니다");
    JsonVal* v = jget(J(0), sv(a[1]));
    a[0].p = v ? v : jnew(JsonVal::Null);
}
NATIVE("json.geti") {
    if (J(0)->t != JsonVal::Arr) rtError(c, std::string("json ") + jname(J(0)) + "에는 숫자 인덱스를 쓸 수 없습니다");
    range(c, a[1].i, (int64_t)J(0)->arr.size());
    a[0].p = J(0)->arr[a[1].i];
}
NATIVE("json.setk") {
    if (J(0)->t == JsonVal::Null) J(0)->t = JsonVal::Obj;
    if (J(0)->t != JsonVal::Obj) rtError(c, std::string("json ") + jname(J(0)) + "에는 키를 넣을 수 없습니다");
    for (auto& [k, v] : J(0)->obj) if (std::string_view(k->data, k->len) == sv(a[1])) { v = J(2); return; }
    J(0)->obj.push_back({mkStr(S(1)->data, S(1)->len), J(2)});
}
NATIVE("json.seti") {
    if (J(0)->t != JsonVal::Arr) rtError(c, std::string("json ") + jname(J(0)) + "에는 숫자 인덱스를 쓸 수 없습니다");
    range(c, a[1].i, (int64_t)J(0)->arr.size());
    J(0)->arr[a[1].i] = J(2);
}
NATIVE("json.push") {
    if (J(0)->t == JsonVal::Null) J(0)->t = JsonVal::Arr;
    if (J(0)->t != JsonVal::Arr) rtError(c, std::string("json ") + jname(J(0)) + "에는 push_back을 쓸 수 없습니다");
    J(0)->arr.push_back(J(1));
}
NATIVE("json.at") {
    if (J(0)->t == JsonVal::Obj) { range(c, a[1].i, (int64_t)J(0)->obj.size()); a[0].p = J(0)->obj[a[1].i].second; return; }
    range(c, a[1].i, (int64_t)J(0)->arr.size());
    a[0].p = J(0)->arr[a[1].i];
}
NATIVE("json.size") { a[0].i = (int64_t)(J(0)->t == JsonVal::Obj ? J(0)->obj.size() : J(0)->arr.size()); }
NATIVE("json.contains") { a[0].i = J(0)->t == JsonVal::Obj && jget(J(0), sv(a[1])); }
NATIVE("json.keys") { std::vector<std::string> o; for (auto& [k, v] : J(0)->obj) o.emplace_back(k->data, k->len); a[0] = strVec(o); }
NATIVE("json.is_null") { a[0].i = J(0)->t == JsonVal::Null; }
NATIVE("json.dump") { a[0] = ret(jsonDump(J(0), (int)std::min<int64_t>(16, a[1].i))); }
static bool jeq(JsonVal* x, JsonVal* y) {
    if (x->t != y->t) return false;
    switch (x->t) {
        case JsonVal::Null: return true;
        case JsonVal::Bool: return x->i == y->i;
        case JsonVal::Num: return x->isInt && y->isInt ? x->i == y->i : x->d == y->d;
        case JsonVal::Str: return sv(SP(x->s)) == sv(SP(y->s));
        case JsonVal::Arr: return std::equal(x->arr.begin(), x->arr.end(), y->arr.begin(), y->arr.end(), jeq);
        case JsonVal::Obj:
            if (x->obj.size() != y->obj.size()) return false;
            for (auto& [k, v] : x->obj) { auto* w = jget(y, sv(SP(k))); if (!w || !jeq(v, w)) return false; }
            return true;
    }
    return false;
}
NATIVE("json.eq") { a[0].i = jeq(J(0), J(1)); }
NATIVE("json.object") { a[0].p = jnew(JsonVal::Obj); }
NATIVE("json.array") { a[0].p = jnew(JsonVal::Arr); }
NATIVE("json::parse") { a[0].p = jsonParse(c, toStd(a[0])); }
NATIVE("json::dump") { a[0] = ret(jsonDump(J(0), a[1].i <= 0 ? -1 : (int)std::min<int64_t>(16, a[1].i))); }
