// number: a whole number (exact, 64 bits) or a double, whichever the value needs. Every whole value that fits in 64 bits
// is stored as an integer, so equal numbers always look the same: 0.5 + 0.5 is the integer 1.
//
// In a Slot: 0 is zero, ...1 an integer of 63 bits, ..10 a double with a common exponent (Ruby's flonum), anything else a Box.
#include "runtime.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
struct Box { int64_t isInt; Slot v; };
struct N {
    bool isInt;
    int64_t i;
    double d;
    double real() const { return isInt ? (double)i : d; }
};
inline Slot box(bool isInt, Slot v) { auto* b = (Box*)GC_MALLOC_ATOMIC(sizeof(Box)); b->isInt = isInt; b->v = v; return SP(b); }
inline Slot packI(int64_t i) { return (i >= -(1LL << 62) && i < (1LL << 62)) ? numFix(i) : box(true, SI(i)); }
inline bool flonum(double d, Slot* out) {
    uint64_t u;
    std::memcpy(&u, &d, 8);
    int e = (int)(u >> 60) & 7;
    if ((e != 3 && e != 4) || u == 0x3000000000000000) return false;
    out->i = (int64_t)((((u << 3) | (u >> 61)) & ~(uint64_t)3) | 2);
    return true;
}
inline bool whole(double d) { return d >= -0x1p63 && d < 0x1p63 && d == (double)(int64_t)d; }
inline Slot packD(double d) {
    if (whole(d)) return packI((int64_t)d);
    Slot s;
    return flonum(d, &s) ? s : box(false, SD(d));
}
// 0.1 + 0.2 is 0.30000000000000004 in binary: it would print as 0.3 and not be equal to 0.3. When a result is within the
// rounding error of a decimal of at most 13 digits, it is that decimal. Everything else (1.0 / 3) keeps all its bits.
// m: the largest magnitude that took part, which is what the size of the error depends on.
double tidy(double x, double m) {
    static const double P[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
                               1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
    if (!(m < 1e15 && m > 1e-290) || whole(x)) return x;
    int d = std::max(0, 12 - (int)std::floor(std::ilogb(m) * 0.30102999566398120));
    double r;
    if (d <= 22) r = std::nearbyint(x * P[d]) / P[d];  // both exact, so this is the double nearest to the decimal
    else {
        char b[400];
        snprintf(b, sizeof b, "%.*f", d, x);
        r = strtod(b, nullptr);
    }
    return std::fabs(r - x) <= m * 0x1p-51 ? r : x;
}
inline Slot packT(double r) { return packD(tidy(r, std::fabs(r))); }
inline Slot packT(double r, double x, double y) { return packD(tidy(r, std::max({std::fabs(r), std::fabs(x), std::fabs(y)}))); }
inline N get(Slot s) {
    if (s.i & 1) return {true, s.i >> 1, 0};
    if (s.i & 2) {
        uint64_t u = (uint64_t)s.i;
        u = (2 - (u >> 63)) | (u & ~(uint64_t)3);
        u = (u >> 3) | (u << 61);
        double d;
        std::memcpy(&d, &u, 8);
        return {false, 0, d};
    }
    if (!s.p) return {true, 0, 0};
    auto* b = (Box*)s.p;
    return {b->isInt != 0, b->isInt ? b->v.i : 0, b->isInt ? 0 : b->v.d};
}
Slot wide(__int128 v) { return v >= INT64_MIN && v <= INT64_MAX ? packI((int64_t)v) : packD((double)v); }
int cmpID(int64_t i, double d) {  // exact: (double)i may round
    if (d != d) return 2;
    if (d >= 0x1p63) return -1;
    if (d < -0x1p63) return 1;
    int64_t f = (int64_t)std::floor(d);
    return i < f ? -1 : i > f ? 1 : d > (double)f ? -1 : 0;
}
int cmp(Slot a, Slot b) {  // 2: one of them is nan
    if (a.i & b.i & 1) return a.i < b.i ? -1 : a.i > b.i;
    N x = get(a), y = get(b);
    if (x.isInt && y.isInt) return x.i < y.i ? -1 : x.i > y.i;
    if (x.isInt) return cmpID(x.i, y.d);
    if (y.isInt) { int r = cmpID(y.i, x.d); return r == 2 ? 2 : -r; }
    return x.d < y.d ? -1 : x.d > y.d ? 1 : x.d == y.d ? 0 : 2;
}
}  // namespace

Slot numFromI(int64_t v, bool uns) { return uns && v < 0 ? packD((double)(uint64_t)v) : packI(v); }
Slot numFromD(double d) { return packD(d); }
bool numConst(double d, Slot* out) { *out = packD(d); return !out->i || (out->i & 3); }
double numToD(Slot s) { return get(s).real(); }
bool numIsInt(Slot s, int64_t* out) { N n = get(s); *out = n.i; return n.isInt; }
bool numParse(const std::string& s, Slot* out) {
    Slot b;
    static Type ll{K::Int};
    ll.bits = 64;
    if (int64_t v; bigParse(s, &b)) { *out = bigToI(b, &ll, &v) ? packI(v) : packD(bigToD(b)); return true; }
    size_t p = 0, e = s.size();
    while (p < e && isspace((unsigned char)s[p])) p++;
    while (e > p && isspace((unsigned char)s[e - 1])) e--;
    std::string t = s.substr(p, e - p);
    if (t.empty() || t.find_first_not_of("0123456789.eE+-") != std::string::npos) return false;
    char* end;
    double d = strtod(t.c_str(), &end);
    if (*end || end == t.c_str()) return false;
    *out = packD(d);
    return true;
}
// Order for sorting and map keys: nan goes last, as with double.
int numCmp(Slot a, Slot b) {
    int r = cmp(a, b);
    if (r != 2) return r;
    double x = numToD(a), y = numToD(b);
    return (x != x) - (y != y);
}
bool numEq(Slot a, Slot b) { return cmp(a, b) == 0; }
size_t numHash(Slot s) {
    N n = get(s);
    if (!n.isInt) return std::hash<double>()(n.d);
    uint64_t x = (uint64_t)n.i;
    x ^= x >> 32;
    return x * 0x9E3779B97F4A7C15ull >> 7;
}
std::string numKey(Slot s) {
    N n = get(s);
    std::string k(1, n.isInt ? 'i' : 'd');
    k.append(n.isInt ? (char*)&n.i : (char*)&n.d, 8);
    return k;
}
Slot numAdd(Slot a, Slot b) {
    if (int64_t r; (a.i & b.i & 1) && !__builtin_add_overflow(a.i - 1, b.i, &r)) return r == 1 ? SI(0) : SI(r);
    N x = get(a), y = get(b);
    return x.isInt && y.isInt ? wide((__int128)x.i + y.i) : packT(x.real() + y.real(), x.real(), y.real());
}

NATIVE("num.from") { a[0] = packI(a[0].i); }
NATIVE("num.fromu") { a[0] = numFromI(a[0].i, true); }
NATIVE("num.fromd") { a[0] = packD(a[0].d); }
NATIVE("num.fromb") {
    static Type ll{K::Int};
    ll.bits = 64;
    int64_t v;
    a[0] = bigToI(a[0], &ll, &v) ? packI(v) : packD(bigToD(a[0]));
}
NATIVE("num.parse") {
    std::string s = toStd(a[0]);
    if (!numParse(s, a)) rtError(c, "number: \"" + (s.size() > 60 ? s.substr(0, 60) + "..." : s) + "\"는 숫자로 바꿀 수 없습니다");
}
NATIVE("num.tod") { a[0].d = numToD(a[0]); }
NATIVE("num.tob") {  // to bigint, dropping the fraction
    N n = get(a[0]);
    if (n.isInt) a[0] = bigFrom(n.i, false);
    else if (!bigFromD(n.d, a)) rtError(c, display(c->prog->types[a[1].i], a[0]) + "은(는) bigint로 바꿀 수 없습니다");
}
NATIVE("num.toi") {  // to the integer type a[1], dropping the fraction
    Type* t = c->prog->types[a[1].i];
    N n = get(a[0]);
    bool ok = true;
    int64_t v = n.i;
    if (!n.isInt) {
        double d = std::trunc(n.d);
        if (t->k == K::ULong && d >= 0x1p63 && d < 0x1p64) { a[0].i = (int64_t)(uint64_t)d; return; }
        ok = d >= -0x1p63 && d < 0x1p63;
        v = ok ? (int64_t)d : 0;
    }
    if (!ok || (t->k == K::ULong ? v < 0 : wrapInt(v, t->wrap()) != v)) {
        static Type num{K::Number};
        rtError(c, display(&num, a[0]) + "은(는) " + t->str() + " 범위를 벗어났습니다");
    }
    a[0].i = v;
}
NATIVE("num.bool") { a[0].i = a[0].i != 0; }
NATIVE("num.isint") { a[0].i = get(a[0]).isInt; }

NATIVE("num.add") { a[0] = numAdd(a[0], a[1]); }
NATIVE("num.sub") {
    if (int64_t r; (a[0].i & a[1].i & 1) && !__builtin_sub_overflow(a[0].i, a[1].i - 1, &r)) { a[0].i = r == 1 ? 0 : r; return; }
    N x = get(a[0]), y = get(a[1]);
    a[0] = x.isInt && y.isInt ? wide((__int128)x.i - y.i) : packT(x.real() - y.real(), x.real(), y.real());
}
NATIVE("num.mul") {
    N x = get(a[0]), y = get(a[1]);
    a[0] = x.isInt && y.isInt ? wide((__int128)x.i * y.i) : packT(x.real() * y.real());
}
NATIVE("num.div") {  // 6 / 2 is 3, 7 / 2 is 3.5
    if (!a[1].i) rtError(c, "0으로 나눌 수 없습니다");
    N x = get(a[0]), y = get(a[1]);
    if (!x.isInt || !y.isInt) a[0] = packT(x.real() / y.real());
    else if (y.i == -1) a[0] = wide(-(__int128)x.i);
    else if (x.i % y.i == 0) a[0] = packI(x.i / y.i);
    else a[0] = packT((double)((long double)x.i / (long double)y.i));
}
NATIVE("num.mod") {
    if (!a[1].i) rtError(c, "0으로 나눈 나머지를 구할 수 없습니다");
    N x = get(a[0]), y = get(a[1]);
    if (x.isInt && y.isInt) { a[0] = packI(y.i == -1 ? 0 : x.i % y.i); return; }
    double p = x.real(), q = p / y.real(), t = tidy(q, std::fabs(q));
    a[0] = std::fabs(t) < 1e13 && whole(t) ? SI(0) : packT(std::fmod(p, y.real()), p, 0);  // 1 % 0.1 is 0
}
NATIVE("num.neg") { N x = get(a[0]); a[0] = x.isInt ? wide(-(__int128)x.i) : packD(-x.d); }
NATIVE("num.abs") { N x = get(a[0]); if (x.isInt ? x.i < 0 : x.d < 0) a[0] = x.isInt ? wide(-(__int128)x.i) : packD(-x.d); }
NATIVE("num.floor") { N x = get(a[0]); if (!x.isInt) a[0] = packD(std::floor(x.d)); }
NATIVE("num.ceil") { N x = get(a[0]); if (!x.isInt) a[0] = packD(std::ceil(x.d)); }
NATIVE("num.round") { N x = get(a[0]); if (!x.isInt) a[0] = packD(std::round(x.d)); }
NATIVE("num.pow") {
    N x = get(a[0]), y = get(a[1]);
    if (x.isInt && y.isInt && y.i >= 0) {
        int64_t r = 1, b = x.i;
        bool ok = true;
        for (int64_t e = y.i; ok; ) {
            if (e & 1) ok = !__builtin_mul_overflow(r, b, &r);
            if (!(e >>= 1)) break;
            ok = ok && !__builtin_mul_overflow(b, b, &b);
        }
        if (ok) { a[0] = packI(r); return; }
    }
    a[0] = packT(std::pow(x.real(), y.real()));
}
NATIVE("num.eq") { a[0].i = cmp(a[0], a[1]) == 0; }
NATIVE("num.lt") { a[0].i = cmp(a[0], a[1]) == -1; }
NATIVE("num.le") { int r = cmp(a[0], a[1]); a[0].i = r == -1 || r == 0; }
