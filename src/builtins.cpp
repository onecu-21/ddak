// Methods of string, vector, map and json, plus the global functions.
#include "runtime.h"
#include <cerrno>
#include <cstdlib>
#include <utility>
#include <algorithm>
#include <numeric>
#include <random>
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
NATIVE("stoi32") {
    std::string s = toStd(a[0]);
    findNative("stoi")(c, a);
    if (a[0].i != (int32_t)a[0].i) rtError(c, "stoi: \"" + s + "\"는 int 범위를 벗어났습니다. stoll을 쓰세요");
}
NATIVE("stoull") {
    std::string s = toStd(a[0]);
    char* e;
    errno = 0;
    a[0].i = (int64_t)strtoull(s.c_str(), &e, 10);
    if (e == s.c_str() || errno) rtError(c, "stoull: \"" + s + "\"는 정수로 바꿀 수 없습니다");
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
NATIVE("vector.pop_back") { if (!V(0)->len) rtError(c, "빈 " + (V(0)->t->name.empty() ? "vector" : V(0)->t->name) + "에서 pop을 했습니다"); V(0)->len--; }
NATIVE("vector.clear") { V(0)->len = 0; }
NATIVE("vector.back") { if (!V(0)->len) rtError(c, "빈 " + (V(0)->t->name.empty() ? "vector" : V(0)->t->name) + "의 마지막 값을 읽었습니다"); a[0] = V(0)->data[V(0)->len - 1]; }
NATIVE("vector.front") { if (!V(0)->len) rtError(c, "빈 " + (V(0)->t->name.empty() ? "vector" : V(0)->t->name) + "의 첫 값을 읽었습니다"); a[0] = V(0)->data[0]; }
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
static Vec* span(Ctx* c, Slot* a);
NATIVE("vector.erase") {
    Vec* v = V(0);
    if (a[2].i == INT64_MIN) { range(c, a[1].i, v->len); a[2].i = a[1].i + 1; }  // erase(i)
    span(c, a);
    memmove(v->data + a[1].i, v->data + a[2].i, (v->len - a[2].i) * sizeof(Slot));
    v->len -= a[2].i - a[1].i;
}
NATIVE("vector.resize") {
    Vec* v = V(0);
    int64_t n = a[1].i;
    if (n < 0 || n > (1LL << 40)) rtError(c, "vector 크기가 잘못되었습니다: " + std::to_string(n));
    if (n > v->cap) { Vec* w = mkVec(v->t, n); if (v->len) memcpy(w->data, v->data, v->len * sizeof(Slot)); v->data = w->data; v->cap = n; v->front = 0; }
    bool obj = v->t->elem->isObj();
    for (int64_t i = v->len; i < n; i++) v->data[i] = obj ? deepCopy(v->t->elem, a[2]) : a[2];
    v->len = n;
}
static int64_t vfind(Vec* v, Slot x) { for (int64_t i = 0; i < v->len; i++) if (deepEq(v->t->elem, v->data[i], x)) return i; return -1; }
NATIVE("vector.contains") { a[0].i = vfind(V(0), a[1]) >= 0; }
NATIVE("vector.find") { a[0].i = vfind(V(0), a[1]); }
// ---------- algorithms ----------
// Arguments: a[0] vector, a[1] l, a[2] r (half-open), a[3..] the rest.
static Vec* span(Ctx* c, Slot* a) {
    Vec* v = V(0);
    if (a[1].i < 0 || a[2].i > v->len || a[1].i > a[2].i)
        rtError(c, "범위 [" + std::to_string(a[1].i) + ", " + std::to_string(a[2].i) + ")가 잘못되었습니다 (크기 " + std::to_string(v->len) + ")");
    return v;
}
#define less slotLess
struct Callback {
    Ctx* c;
    Closure* k;
    Slot* R;   // free registers above the arguments
    Type* e;
    Callback(Ctx* c, Slot f, Slot* R, Type* e) : c(c), k((Closure*)f.p), R(R), e(e) { if (!k) rtError(c, "빈 함수를 넘겼습니다"); }
    Slot own(Slot x) { return e->isObj() ? deepCopy(e, x) : x; }
    Slot run(int n) {
        for (int64_t i = 0; i < k->ncap; i++) R[n + i] = k->caps[i];
        ddakCall(c, k->fn, R);
        return R[0];
    }
    Slot operator()(Slot x) { x = own(x); R[0] = x; return run(1); }
    Slot operator()(Slot x, Slot y) { x = own(x); R[0] = x; y = own(y); R[1] = y; return run(2); }
};
// Callbacks may run arbitrary code, even shrink the vector, so loops look at the length again each time.
#define EACH(i) for (int64_t i = a[1].i; i < a[2].i && i < v->len; i++)

NATIVE("algo.chars") {
    auto* s = S(0);
    Vec* v = mkVec(vecOf(K::Char), s->len);
    for (int64_t i = 0; i < s->len; i++) v->data[i].i = (int8_t)s->data[i];
    a[0].p = v;
}
NATIVE("algo.unchars") {
    auto* s = S(0);
    Vec* v = V(1);
    s->len = 0;
    for (int64_t i = 0; i < v->len; i++) { char ch = (char)v->data[i].i; strAppend(s, &ch, 1); }
}
// Works on a private copy: the comparison may run arbitrary code, and `keep` keeps every element alive.
template <class F> static void sortBy(Vec* v, int64_t l, int64_t r, F lt) {
    int64_t n = r - l, len = v->len;
    if (!n) return;
    Vec* keep = mkVec(v->t, n);
    memcpy(keep->data, v->data + l, n * sizeof(Slot));
    std::vector<Slot, gc_allocator<Slot>> w(keep->data, keep->data + n);
    std::stable_sort(w.begin(), w.end(), lt);
    if (v->len == len) memcpy(v->data + l, w.data(), n * sizeof(Slot));
    GC_reachable_here(keep);
}
NATIVE("algo.sort") {
    Vec* v = span(c, a);
    Type* e = v->t->elem;
    Slot *b = v->data + a[1].i, *n = v->data + a[2].i;
    if (e->isObj()) sortBy(v, a[1].i, a[2].i, [&](Slot x, Slot y) { return less(e, x, y); });
    else if (e->k == K::Double || e->k == K::ULong || e->k == K::BigInt || e->k == K::Number) std::sort(b, n, [&](Slot x, Slot y) { return less(e, x, y); });
    else std::sort(b, n, [](Slot x, Slot y) { return x.i < y.i; });
}
NATIVE("algo.sort2") {
    Vec* v = span(c, a);
    Callback f(c, a[3], a + 4, v->t->elem);
    sortBy(v, a[1].i, a[2].i, [&](Slot x, Slot y) { return f(x, y).i != 0; });
}
NATIVE("algo.nth_element") {  // (v, l, k, r)
    std::swap(a[2], a[3]);
    Vec* v = span(c, a);
    if (a[3].i < a[1].i || a[3].i > a[2].i) range(c, a[3].i, a[2].i);
    Type* e = v->t->elem;
    if (e->isObj()) sortBy(v, a[1].i, a[2].i, [&](Slot x, Slot y) { return less(e, x, y); });
    else std::nth_element(v->data + a[1].i, v->data + a[3].i, v->data + a[2].i, [&](Slot x, Slot y) { return less(e, x, y); });
}
NATIVE("algo.rotate") {  // (v, l, m, r)
    std::swap(a[2], a[3]);
    Vec* v = span(c, a);
    if (a[3].i < a[1].i || a[3].i > a[2].i) range(c, a[3].i, a[2].i);
    std::rotate(v->data + a[1].i, v->data + a[3].i, v->data + a[2].i);
}
NATIVE("algo.reverse") { Vec* v = span(c, a); std::reverse(v->data + a[1].i, v->data + a[2].i); }
std::mt19937_64& rng();
NATIVE("algo.shuffle") { Vec* v = span(c, a); std::shuffle(v->data + a[1].i, v->data + a[2].i, rng()); }
NATIVE("algo.next_permutation") {
    Vec* v = span(c, a);
    Type* e = v->t->elem;
    a[0].i = std::next_permutation(v->data + a[1].i, v->data + a[2].i, [&](Slot x, Slot y) { return less(e, x, y); });
}
NATIVE("algo.prev_permutation") {
    Vec* v = span(c, a);
    Type* e = v->t->elem;
    a[0].i = std::prev_permutation(v->data + a[1].i, v->data + a[2].i, [&](Slot x, Slot y) { return less(e, x, y); });
}
template <class F> static void isSorted(Slot* a, Vec* v, F lt) {
    bool ok = true;
    for (int64_t i = a[1].i + 1; ok && i < a[2].i && i < v->len; i++) ok = !lt(v->data[i], v->data[i - 1]);
    a[0].i = ok;
}
NATIVE("algo.is_sorted") { Vec* v = span(c, a); isSorted(a, v, [&](Slot x, Slot y) { return less(v->t->elem, x, y); }); }
NATIVE("algo.is_sorted2") { Vec* v = span(c, a); Callback f(c, a[3], a + 4, v->t->elem); isSorted(a, v, [&](Slot x, Slot y) { return f(x, y).i != 0; }); }
template <class F> static void best(Slot* a, Vec* v, bool max, F lt) {
    int64_t b = a[1].i < a[2].i ? a[1].i : -1;
    for (int64_t i = b + 1; b >= 0 && i < a[2].i && i < v->len; i++)
        if (max ? lt(v->data[b], v->data[i]) : lt(v->data[i], v->data[b])) b = i;
    a[0].i = b;
}
NATIVE("algo.max_element") { Vec* v = span(c, a); best(a, v, true, [&](Slot x, Slot y) { return less(v->t->elem, x, y); }); }
NATIVE("algo.min_element") { Vec* v = span(c, a); best(a, v, false, [&](Slot x, Slot y) { return less(v->t->elem, x, y); }); }
NATIVE("algo.max_element2") { Vec* v = span(c, a); Callback f(c, a[3], a + 4, v->t->elem); best(a, v, true, [&](Slot x, Slot y) { return f(x, y).i != 0; }); }
NATIVE("algo.min_element2") { Vec* v = span(c, a); Callback f(c, a[3], a + 4, v->t->elem); best(a, v, false, [&](Slot x, Slot y) { return f(x, y).i != 0; }); }
// First index in [l, r) where goLeft(element) holds, or r.
template <class F> static int64_t bisect(Slot* a, Vec* v, F goLeft) {
    int64_t l = a[1].i, r = a[2].i;
    while (l < r) {
        int64_t m = l + (r - l) / 2;
        if (m >= v->len || goLeft(v->data[m])) r = m; else l = m + 1;
    }
    return l;
}
NATIVE("algo.lower_bound") { Vec* v = span(c, a); a[0].i = bisect(a, v, [&](Slot x) { return !less(v->t->elem, x, a[3]); }); }
NATIVE("algo.upper_bound") { Vec* v = span(c, a); a[0].i = bisect(a, v, [&](Slot x) { return less(v->t->elem, a[3], x); }); }
NATIVE("algo.binary_search") {
    Vec* v = span(c, a);
    int64_t i = bisect(a, v, [&](Slot x) { return !less(v->t->elem, x, a[3]); });
    a[0].i = i < a[2].i && !less(v->t->elem, a[3], v->data[i]);
}
NATIVE("algo.lower_bound2") { Vec* v = span(c, a); Callback f(c, a[4], a + 5, v->t->elem); a[0].i = bisect(a, v, [&](Slot x) { return !f(x, a[3]).i; }); }
NATIVE("algo.upper_bound2") { Vec* v = span(c, a); Callback f(c, a[4], a + 5, v->t->elem); a[0].i = bisect(a, v, [&](Slot x) { return f(a[3], x).i != 0; }); }
NATIVE("algo.binary_search2") {
    Vec* v = span(c, a);
    Callback f(c, a[4], a + 5, v->t->elem);
    int64_t i = bisect(a, v, [&](Slot x) { return !f(x, a[3]).i; });
    a[0].i = i < a[2].i && i < v->len && !f(a[3], v->data[i]).i;
}
NATIVE("algo.find") { Vec* v = span(c, a); int64_t at = -1; EACH(i) if (deepEq(v->t->elem, v->data[i], a[3])) { at = i; break; } a[0].i = at; }
NATIVE("algo.count") { Vec* v = span(c, a); int64_t n = 0; EACH(i) n += deepEq(v->t->elem, v->data[i], a[3]); a[0].i = n; }
NATIVE("algo.find_if") { Vec* v = span(c, a); Callback f(c, a[3], a + 4, v->t->elem); int64_t at = -1; EACH(i) if (f(v->data[i]).i) { at = i; break; } a[0].i = at; }
NATIVE("algo.count_if") { Vec* v = span(c, a); Callback f(c, a[3], a + 4, v->t->elem); int64_t n = 0; EACH(i) n += f(v->data[i]).i != 0; a[0].i = n; }
NATIVE("algo.any_of") { Vec* v = span(c, a); Callback f(c, a[3], a + 4, v->t->elem); bool r = false; EACH(i) if (f(v->data[i]).i) { r = true; break; } a[0].i = r; }
NATIVE("algo.none_of") { Vec* v = span(c, a); Callback f(c, a[3], a + 4, v->t->elem); bool r = true; EACH(i) if (f(v->data[i]).i) { r = false; break; } a[0].i = r; }
NATIVE("algo.all_of") { Vec* v = span(c, a); Callback f(c, a[3], a + 4, v->t->elem); bool r = true; EACH(i) if (!f(v->data[i]).i) { r = false; break; } a[0].i = r; }
NATIVE("algo.for_each") { Vec* v = span(c, a); Callback f(c, a[3], a + 4, v->t->elem); EACH(i) f(v->data[i]); }
NATIVE("algo.transform") { Vec* v = span(c, a); Callback f(c, a[3], a + 4, v->t->elem); EACH(i) { Slot x = f(v->data[i]); if (i < v->len) v->data[i] = x; } }
NATIVE("algo.fill") { Vec* v = span(c, a); bool obj = v->t->elem->isObj(); EACH(i) v->data[i] = obj ? deepCopy(v->t->elem, a[3]) : a[3]; }
// Drops the elements of [l, r) for which gone(i, index of the last kept element or -1) holds; returns how many.
template <class F> static void dropIf(Slot* a, Vec* v, F gone) {
    int64_t l = a[1].i, r = a[2].i, len = v->len;
    std::vector<char> del(r - l);
    int64_t last = -1;
    for (int64_t i = l; i < r; i++) {
        if (v->len != len) return;
        if (!(del[i - l] = gone(i, last))) last = i;
    }
    int64_t w = l;
    for (int64_t i = l; i < len; i++) if (i >= r || !del[i - l]) v->data[w++] = v->data[i];
    if (v->t->elem->isObj()) for (int64_t i = w; i < len; i++) v->data[i].p = nullptr;
    v->len = w;
    a[0].i = len - w;
}
NATIVE("algo.unique") { Vec* v = span(c, a); dropIf(a, v, [&](int64_t i, int64_t k) { return k >= 0 && deepEq(v->t->elem, v->data[k], v->data[i]); }); }
NATIVE("algo.unique2") { Vec* v = span(c, a); Callback f(c, a[3], a + 4, v->t->elem); dropIf(a, v, [&](int64_t i, int64_t k) { return k >= 0 && f(v->data[k], v->data[i]).i; }); }
NATIVE("algo.remove") { Vec* v = span(c, a); dropIf(a, v, [&](int64_t i, int64_t) { return deepEq(v->t->elem, v->data[i], a[3]); }); }
NATIVE("algo.remove_if") { Vec* v = span(c, a); Callback f(c, a[3], a + 4, v->t->elem); dropIf(a, v, [&](int64_t i, int64_t) { return f(v->data[i]).i != 0; }); }
NATIVE("algo.iota") {
    Vec* v = span(c, a);
    Type* e = v->t->elem;
    int64_t n = 0;
    EACH(i) { if (e->k == K::Double) v->data[i].d = a[3].d + (double)n; else if (e->k == K::BigInt) v->data[i] = bigAdd(a[3], bigFrom(n, false)); else if (e->k == K::Number) v->data[i] = numAdd(a[3], numFix(n)); else v->data[i].i = wrapInt((int64_t)((uint64_t)a[3].i + (uint64_t)n), e->wrap()); n++; }
}
NATIVE("algo.partial_sum") {
    Vec* v = span(c, a);
    Type* e = v->t->elem;
    for (int64_t i = a[1].i + 1; i < a[2].i; i++) {
        if (e->k == K::Double) { double d = v->data[i].d + v->data[i - 1].d; v->data[i].d = e->bits == 32 ? (float)d : d; }
        else if (e->k == K::BigInt) v->data[i] = bigAdd(v->data[i], v->data[i - 1]);
        else if (e->k == K::Number) v->data[i] = numAdd(v->data[i], v->data[i - 1]);
        else v->data[i].i = wrapInt((int64_t)((uint64_t)v->data[i].i + (uint64_t)v->data[i - 1].i), e->wrap());
    }
}
NATIVE("algo.accumulate") {  // a[3] = initial value, a[4] = its type
    Vec* v = span(c, a);
    Type* e = v->t->elem;
    Type* t = c->prog->types[a[4].i];
    Slot s = a[3];
    if (t->k == K::String) {
        Str* o = mkStr(((Str*)s.p)->data, ((Str*)s.p)->len);
        EACH(i) if (e->k == K::Char) { char ch = (char)v->data[i].i; strAppend(o, &ch, 1); } else { auto* x = (Str*)v->data[i].p; strAppend(o, x->data, x->len); }
        s.p = o;
    } else if (t->k == K::BigInt) EACH(i) s = bigAdd(s, e->k == K::BigInt ? v->data[i] : bigFrom(v->data[i].i, e->k == K::ULong));
    else if (t->k == K::Number) EACH(i) s = numAdd(s, e->k == K::Number ? v->data[i] : e->k == K::Double ? numFromD(v->data[i].d) : numFromI(v->data[i].i, e->k == K::ULong));
    else if (t->k == K::Double) EACH(i) { s.d += e->k == K::Double ? v->data[i].d : e->k == K::ULong ? (double)(uint64_t)v->data[i].i : (double)v->data[i].i; if (t->bits == 32) s.d = (float)s.d; }
    else if (e->k == K::Double) EACH(i) s.i = wrapInt((int64_t)((double)s.i + v->data[i].d), t->wrap());  // like C++, the initial value decides the type
    else { EACH(i) s.i = (int64_t)((uint64_t)s.i + (uint64_t)v->data[i].i); s.i = wrapInt(s.i, t->wrap()); }
    a[0] = s;
}
NATIVE("algo.accumulate2") {
    Vec* v = span(c, a);
    Callback f(c, a[4], a + 5, v->t->elem);
    EACH(i) { Slot x = f.own(v->data[i]); f.R[0] = a[3]; f.R[1] = x; a[3] = f.run(2); }
    a[0] = a[3];
}
NATIVE("gcd") { a[0].i = std::gcd(a[0].i, a[1].i); }
NATIVE("lcm") { a[0].i = a[0].i && a[1].i ? std::abs(a[0].i / std::gcd(a[0].i, a[1].i) * a[1].i) : 0; }

// ---------- map / struct ----------
NATIVE("error.what") { if (!a[0].p) a[0].p = mkStr("", 0); }
NATIVE("map.size") { a[0].i = onMap(a[0].p, [](auto& m) { return (int64_t)m.size(); }); }
NATIVE("map.contains") { a[0].i = onMap(a[0].p, [&](auto& m) { return (int64_t)m.count(a[1]); }); }
NATIVE("map.erase") { a[0].i = onMap(a[0].p, [&](auto& m) { return (int64_t)m.erase(a[1]); }); }
NATIVE("map.clear") { onMap(a[0].p, [](auto& m) { m.clear(); }); }
NATIVE("map.at") {
    onMap(a[0].p, [&](auto& m) {
        auto it = m.find(a[1]);
        if (it == m.end()) rtError(c, "map에 " + display((*(Type**)a[0].p)->key, a[1], true) + " 키가 없습니다");
        a[0] = it->second;
    });
}
NATIVE("set.insert") { a[0].i = onMap(a[0].p, [&](auto& m) { return (int64_t)m.emplace(a[1], SI(0)).second; }); }
// What an iterator would point at: the key of a set, a pair for a map. a[1] is the type of that pair.
static Slot entry(Type* t, const std::pair<const Slot, Slot>& kv, Type* pair) {
    if (t->k == K::Set) return deepCopy(t->key, kv.first);
    auto* p = mkStruct(pair);
    p->f[0] = deepCopy(t->key, kv.first);
    p->f[1] = deepCopy(t->elem, kv.second);
    return SP(p);
}
static void edge(Ctx* c, Slot* a, bool last) {
    Type* t = *(Type**)a[0].p;
    onMap(a[0].p, [&](auto& m) {
        if (m.empty()) rtError(c, "빈 " + t->str() + "에는 원소가 없습니다");
        auto it = m.begin();
        if constexpr (requires { --it; }) if (last) it = std::prev(m.end());
        a[0] = entry(t, *it, c->prog->types[a[1].i]);
    });
}
NATIVE("map.first") { edge(c, a, false); }
NATIVE("map.last") { edge(c, a, true); }
NATIVE("map.erase_first") { onMap(a[0].p, [&](auto& m) { if (m.empty()) rtError(c, "비어 있어서 지울 원소가 없습니다"); m.erase(m.begin()); }); }
static void bound(Ctx* c, Slot* a, bool upper) {
    auto& m = M(0)->m;
    auto it = upper ? m.upper_bound(a[1]) : m.lower_bound(a[1]);
    Type* t = M(0)->t;
    if (it == m.end()) rtError(c, display(t->key, a[1], true) + (upper ? " 다음에 오는" : " 이후의") + " 원소가 없습니다");
    a[0] = entry(t, *it, c->prog->types[a[2].i]);
}
NATIVE("map.lower_bound") { bound(c, a, false); }
NATIVE("map.upper_bound") { bound(c, a, true); }

// ---------- deque, queue, priority_queue ----------
NATIVE("vector.push_front") {
    Vec* v = V(0);
    if (!v->front) {
        int64_t room = std::max<int64_t>(4, v->len);
        Vec* n = mkVec(v->t, v->len + room);
        if (v->len) memcpy(n->data + room, v->data, v->len * sizeof(Slot));
        v->data = n->data + room;
        v->cap = v->len;
        v->front = room;
    }
    v->data--; v->front--; v->len++; v->cap++;
    v->data[0] = a[1];
}
NATIVE("vector.pop_front") {
    Vec* v = V(0);
    if (!v->len) rtError(c, "빈 " + v->t->name + "에서 pop을 했습니다");
    v->data[0].p = nullptr;
    v->data++; v->front++; v->len--; v->cap--;
    if (!v->len) { v->data -= v->front; v->cap += v->front; v->front = 0; }
}
NATIVE("vector.assign") { V(0)->len = 0; findNative("vector.resize")(c, a); }
NATIVE("pq.push") { Vec* v = V(0); vecPush(v, a[1]); std::push_heap(v->data, v->data + v->len, Order{v->t}); }
NATIVE("pq.pop") {
    Vec* v = V(0);
    if (!v->len) rtError(c, "빈 priority_queue에서 pop을 했습니다");
    std::pop_heap(v->data, v->data + v->len, Order{v->t});
    v->data[--v->len].p = nullptr;
}
NATIVE("pq.make") { Vec* v = V(0); std::make_heap(v->data, v->data + v->len, Order{v->t}); }
NATIVE("noop") {}
NATIVE("less") { a[0].i = slotLess(c->prog->types[a[2].i], a[0], a[1]); }
// set<int> s(v.begin(), v.end()): a[0] new container, a[1] source, a[2] type of the source, a[3] backwards, a[4] pair type
NATIVE("collect") {
    Type *t = *(Type**)a[0].p, *st = c->prog->types[a[2].i], *pt = c->prog->types[a[4].i];
    Vec* all = mkVec(vecOf(K::String), 0);  // any element type that is not atomic will do
    if (st->k == K::String) for (int64_t i = 0; i < S(1)->len; i++) vecPush(all, SI((int8_t)S(1)->data[i]));
    else if (st->k == K::Vector) for (int64_t i = 0; i < V(1)->len; i++) vecPush(all, deepCopy(st->elem, V(1)->data[i]));
    else onMap(a[1].p, [&](auto& m) { for (auto& kv : m) vecPush(all, entry(st, kv, pt)); });
    if (a[3].i) std::reverse(all->data, all->data + all->len);
    for (int64_t i = 0; i < all->len; i++) {
        Slot x = all->data[i];
        if (t->k == K::Vector) vecPush(V(0), x);
        else if (t->k == K::String) { char ch = (char)x.i; strAppend(S(0), &ch, 1); }
        else if (t->k == K::Set) onMap(a[0].p, [&](auto& m) { m.emplace(x, SI(0)); });
        else { auto* p = (StructObj*)x.p; onMap(a[0].p, [&](auto& m) { m.emplace(p->f[0], p->f[1]); }); }
    }
    if (t->k == K::Vector && t->name == "priority_queue") std::make_heap(V(0)->data, V(0)->data + V(0)->len, Order{t});
}
NATIVE("struct.assign") { auto *d = (StructObj*)a[0].p, *s = (StructObj*)a[1].p; for (size_t i = 0; i < d->t->fields.size(); i++) d->f[i] = s->f[i]; }
NATIVE("panic") { rtError(c, toStd(a[0])); }

// ---------- math ----------
#define MATH(n) NATIVE_IMPL("math." #n, m_##n) { a[0].d = std::n(a[0].d); }
MATH(sqrt) MATH(floor) MATH(ceil) MATH(round) MATH(sin) MATH(cos) MATH(tan) MATH(asin) MATH(acos) MATH(atan)
MATH(exp) MATH(log) MATH(log2) MATH(log10) MATH(fabs)
#define MATH2(n) NATIVE_IMPL("math." #n, m_##n) { a[0].d = std::n(a[0].d, a[1].d); }
MATH2(pow) MATH2(atan2) MATH2(hypot) MATH2(fmod)

// The math module
#define MMATH(n) NATIVE_IMPL("math::" #n, mm_##n) { a[0].d = std::n(a[0].d); }
MMATH(cbrt) MMATH(trunc) MMATH(sinh) MMATH(cosh) MMATH(tanh) MMATH(asinh) MMATH(acosh) MMATH(atanh)
MMATH(exp2) MMATH(expm1) MMATH(log1p) MMATH(erf) MMATH(erfc) MMATH(tgamma) MMATH(lgamma)
NATIVE("math::remainder") { a[0].d = std::remainder(a[0].d, a[1].d); }
NATIVE("math::copysign") { a[0].d = std::copysign(a[0].d, a[1].d); }
NATIVE("math::fma") { a[0].d = std::fma(a[0].d, a[1].d, a[2].d); }
NATIVE("math::lerp") { a[0].d = std::lerp(a[0].d, a[1].d, a[2].d); }
NATIVE("math::degrees") { a[0].d = a[0].d * (180 / M_PI); }
NATIVE("math::radians") { a[0].d = a[0].d * (M_PI / 180); }
NATIVE("math::isnan") { a[0].i = std::isnan(a[0].d); }
NATIVE("math::isinf") { a[0].i = std::isinf(a[0].d); }
NATIVE("math::isfinite") { a[0].i = std::isfinite(a[0].d); }
NATIVE("math::llround") {
    double d = std::round(a[0].d);
    if (!(d >= -0x1p63 && d < 0x1p63)) rtError(c, "llround의 결과가 long long 범위를 넘습니다");
    a[0].i = (int64_t)d;
}
NATIVE("math::isqrt") {
    if (a[0].i < 0) rtError(c, "음수의 isqrt는 구할 수 없습니다");
    int64_t n = a[0].i, r = (int64_t)std::sqrt((double)n);
    while (r > n / std::max<int64_t>(r, 1)) r--;
    while (r + 1 <= n / (r + 1)) r++;
    a[0].i = r;
}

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
            if (!v->isInt && t.find_first_of(".eE") == t.npos) v->s = mkStr(t.data(), t.size());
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
            if (v->s) return toStd(SP(v->s));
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
        case K::ULong: v = jnew(JsonVal::Num); v->i = s.i; v->d = (double)(uint64_t)s.i; v->isInt = s.i >= 0; if (!v->isInt) v->s = mkStr(std::to_string((uint64_t)s.i)); return v;
        case K::BigInt: { static Type ll{K::Int}; ll.bits = 64; v = jnew(JsonVal::Num); v->d = bigToD(s); v->isInt = bigToI(s, &ll, &v->i); if (!v->isInt) v->s = mkStr(bigStr(s)); return v; }
        case K::Enum: v = jnew(JsonVal::Num); v->i = s.i; v->d = (double)s.i; v->isInt = true; return v;
        case K::Set: v = jnew(JsonVal::Arr); onMap(s.p, [&](auto& m) { for (auto& kv : m) v->arr.push_back(toJson(t->key, kv.first)); }); return v;
        case K::Double: v = jnew(JsonVal::Num); v->d = s.d; return v;
        case K::Number: v = jnew(JsonVal::Num); v->isInt = numIsInt(s, &v->i); v->d = numToD(s); return v;
        case K::Char: v = jnew(JsonVal::Str); { char ch = (char)s.i; v->s = mkStr(&ch, 1); } return v;
        case K::String: v = jnew(JsonVal::Str); v->s = (Str*)deepCopy(t, s).p; return v;
        case K::Vector: v = jnew(JsonVal::Arr); for (int64_t i = 0; i < ((Vec*)s.p)->len; i++) v->arr.push_back(toJson(t->elem, ((Vec*)s.p)->data[i])); return v;
        case K::Map: v = jnew(JsonVal::Obj); onMap(s.p, [&](auto& m) { for (auto& kv : m) v->obj.push_back({mkStr(display(t->key, kv.first)), toJson(t->elem, kv.second)}); }); return v;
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
        case K::Int: case K::Enum: {
            if (v->t != JsonVal::Num) bad();
            if (v->s) rtError(c, "json 숫자 " + toStd(SP(v->s)) + "은(는) " + t->str() + " 범위를 벗어났습니다");
            int64_t n = v->isInt ? v->i : (int64_t)v->d;
            if (wrapInt(n, t->wrap()) != n) rtError(c, "json 숫자 " + std::to_string(n) + "은(는) " + t->str() + " 범위를 벗어났습니다");
            return SI(n);
        }
        case K::BigInt: { if (v->t != JsonVal::Num) bad(); if (v->isInt) return bigFrom(v->i, false); Slot b = SI(0); if (v->s ? !bigParse(toStd(SP(v->s)), &b) : v->d != std::floor(v->d) || !bigFromD(v->d, &b)) bad(); return b; }
        case K::ULong: if (v->t != JsonVal::Num) bad(); if (v->s) { Slot b; int64_t n; if (!bigParse(toStd(SP(v->s)), &b) || !bigToI(b, t, &n)) rtError(c, "json 숫자 " + toStd(SP(v->s)) + "은(는) " + t->str() + " 범위를 벗어났습니다"); return SI(n); } return SI(v->isInt ? v->i : (int64_t)(uint64_t)v->d);
        case K::Set: { if (v->t != JsonVal::Arr) bad(); Slot o = defaultVal(t); for (auto* x : v->arr) { Slot e = fromJson(c, t->key, x); onMap(o.p, [&](auto& m) { m.emplace(e, SI(0)); }); } return o; }
        case K::Number: if (v->t != JsonVal::Num) bad(); return v->isInt ? numFromI(v->i, false) : numFromD(v->d);
        case K::Double: if (v->t != JsonVal::Num) bad(); return SD(t->bits == 32 ? (float)v->d : v->d);
        case K::String: if (v->t != JsonVal::Str) bad(); return SP(mkStr(v->s->data, v->s->len));
        case K::Vector: { if (v->t != JsonVal::Arr) bad(); Vec* o = mkVec(t, 0); for (auto* x : v->arr) vecPush(o, fromJson(c, t->elem, x)); return SP(o); }
        case K::Map: { if (v->t != JsonVal::Obj || t->key->k != K::String) bad(); Slot o = defaultVal(t); for (auto& [k, x] : v->obj) { Slot e = fromJson(c, t->elem, x); onMap(o.p, [&](auto& m) { m[SP(k)] = e; }); } return o; }
        case K::Struct: {
            if (v->t != JsonVal::Obj) bad();
            auto* o = (StructObj*)defaultVal(t).p;
            for (size_t i = 0; i < t->fields.size(); i++) if (JsonVal* x = jget(v, t->fieldNames[i])) o->f[i] = fromJson(c, t->fields[i], x);
            return SP(o);
        }
        default: bad();
    }
    return SI(0);
}
NATIVE("json.to") { a[0] = fromJson(c, c->prog->types[a[1].i], J(0)); }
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
