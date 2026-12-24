// N-dimensional arrays, shared by the numddak module (numddak.cpp, on the CPU) and the sycl module (sycl.cpp, on a GPU).
// The includer defines ND_MOD ("numddak" or "sycl") and namespace ex, which runs loops:
//   ex::enter(c, f)              runs a native function
//   ex::alloc(bytes) / release   memory the loops can use
//   ex::toHost, ex::toDev        copies
//   ex::par(n, f, cost)          f(i) for i in [0, n), in any order; cost: the work of one f in simple operations
//   ex::reduce<R>(n, id, f, op)  op over f(i)
//   ex::fp64()                   whether loops can use double
// and namespace nm with the math functions to use inside a loop.
#pragma once
#include "runtime.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <cstring>
#include <limits>
#include <memory>
#include <numeric>
#include <string>
#include <type_traits>
#include <vector>

// ---------- data ----------
enum class DT : uint8_t { F32, F64, I32, I64, B8 };  // the DType enum of the prelude is one more
struct NdBuf {
    void* p;
    size_t bytes;
    void (*drop)(void*, size_t);
    ~NdBuf() { drop(p, bytes); }
};
struct Arr {
    DT t = DT::F64;
    bool weak = false;                 // a plain number in an expression: takes the type of the array next to it
    std::vector<int64_t> shape;
    int64_t n = 1;
    std::shared_ptr<NdBuf> buf;        // null: one value, kept in d or i
    double d = 0;
    int64_t i = 0;
};

namespace {
constexpr int MAXD = 8;
const char* dtName(DT t) { static const char* n[] = {"float32", "float64", "int32", "int64", "bool"}; return n[(int)t]; }
size_t dtSize(DT t) { return t == DT::F32 || t == DT::I32 ? 4 : t == DT::B8 ? 1 : 8; }
bool isF(DT t) { return t == DT::F32 || t == DT::F64; }
DT defF() { return ex::fp64() ? DT::F64 : DT::F32; }
template <class T> constexpr DT dtOf() {
    return std::is_same_v<T, float> ? DT::F32 : std::is_same_v<T, double> ? DT::F64 : std::is_same_v<T, int32_t> ? DT::I32 : std::is_same_v<T, int64_t> ? DT::I64 : DT::B8;
}
template <class F> void withT(DT t, F f) {
    switch (t) {
        case DT::F32: f(float{}); break;
        case DT::F64: f(double{}); break;
        case DT::I32: f(int32_t{}); break;
        case DT::I64: f(int64_t{}); break;
        case DT::B8: f(bool{}); break;
    }
}
template <class F> void withF(DT t, F f) { if (t == DT::F32) f(float{}); else f(double{}); }

std::string shapeStr(const std::vector<int64_t>& s) {
    std::string r = "{";
    for (size_t i = 0; i < s.size(); i++) r += (i ? ", " : "") + std::to_string(s[i]);
    return r + "}";
}
int64_t count(const std::vector<int64_t>& s) { int64_t n = 1; for (auto x : s) n *= x; return n; }

// ---------- memory ----------
// The collector does not see how big arrays are, so it is run when they have grown a lot since the last time.
int64_t live = 0, limit_ = 256 << 20;
void dropBuf(void* p, size_t bytes) { live -= (int64_t)bytes; ex::release(p, bytes); }
Arr make(DT t, std::vector<int64_t> shape) {
    Arr a;
    a.t = t; a.n = count(shape); a.shape = std::move(shape);
    size_t bytes = std::max<size_t>(1, (size_t)a.n * dtSize(t));
    if (live + (int64_t)bytes > limit_) {
        GC_gcollect(); GC_invoke_finalizers();
        limit_ = std::max<int64_t>(256 << 20, 2 * (live + (int64_t)bytes));
    }
    a.buf = std::shared_ptr<NdBuf>(new NdBuf{ex::alloc(bytes), bytes, dropBuf});
    live += (int64_t)bytes;
    return a;
}
template <class T> T* data(const Arr& a) { return (T*)a.buf->p; }
Arr num(double d, DT t = DT::F64) { Arr a; a.t = t; a.d = d; a.i = std::isfinite(d) ? (int64_t)d : 0; return a; }
Arr num(int64_t i, DT t = DT::I64) { Arr a; a.t = t; a.i = i; a.d = (double)i; return a; }
template <class T> Arr numT(T v) { if constexpr (std::is_floating_point_v<T>) return num((double)v, dtOf<T>()); else return num((int64_t)v, dtOf<T>()); }
template <class T> T val(const Arr& a) { if constexpr (std::is_floating_point_v<T>) return (T)(isF(a.t) ? a.d : (double)a.i); else if constexpr (std::is_same_v<T, bool>) return isF(a.t) ? a.d != 0 : a.i != 0; else return (T)(isF(a.t) ? (int64_t)a.d : a.i); }

Slot box(Arr a, Type* t = nullptr) {
    auto* o = (NativeObj*)GC_MALLOC(sizeof(NativeObj));
    o->ptr = new Arr(std::move(a));
    o->t = t;
    GC_register_finalizer_no_order(o, [](void* p, void*) { delete (Arr*)((NativeObj*)p)->ptr; }, nullptr, nullptr, nullptr);
    return SP(o);
}
Arr& arr(Ctx* c, Slot s) {
    if (!s.p) rtError(c, "아직 값이 없는 배열입니다");
    return *(Arr*)((NativeObj*)s.p)->ptr;
}
// A single value as a number kept here, whatever it was
Arr one(const Arr& a) {
    if (!a.buf) return a;
    Arr r;
    withT(a.t, [&](auto z) { using T = decltype(z); T v; ex::toHost(&v, data<T>(a), sizeof(T)); r = numT(v); });
    r.shape = a.shape;
    return r;
}
Arr item(Ctx* c, const Arr& a) {
    if (a.n != 1) rtError(c, "값이 하나인 배열만 숫자로 바꿀 수 있습니다 (shape " + shapeStr(a.shape) + "). sum(), max(), any()처럼 하나로 만드세요");
    return one(a);
}
template <class T> std::vector<T> host(const Arr& a) {
    std::vector<T> v((size_t)a.n);
    if (!a.buf) { v[0] = val<T>(a); return v; }
    withT(a.t, [&](auto z) {
        using S = decltype(z);
        if constexpr (std::is_same_v<S, T>) ex::toHost(v.data(), data<S>(a), sizeof(S) * v.size());
        else {
            std::unique_ptr<S[]> h(new S[v.size() + 1]);
            ex::toHost(h.get(), data<S>(a), sizeof(S) * v.size());
            for (size_t i = 0; i < v.size(); i++) v[i] = (T)h[i];
        }
    });
    return v;
}
template <class S, class T> Arr upload(DT t, const std::vector<T>& v, std::vector<int64_t> shape) {
    Arr a = make(t, std::move(shape));
    std::unique_ptr<S[]> h(new S[v.size() + 1]);
    for (size_t i = 0; i < v.size(); i++) h[i] = (S)v[i];
    ex::toDev(a.buf->p, h.get(), sizeof(S) * v.size());
    return a;
}
template <class T> Arr fromHost(DT t, const std::vector<T>& v, std::vector<int64_t> shape) {
    Arr r;
    withT(t, [&](auto z) { r = upload<decltype(z)>(t, v, std::move(shape)); });
    return r;
}

// ---------- types and shapes ----------
DT wanted(Ctx* c, Slot s, DT otherwise) {  // a DType argument; 0 when it was left out
    if (s.i < 1 || s.i > 5) return otherwise;
    DT t = (DT)(s.i - 1);
    if (t == DT::F64 && !ex::fp64()) rtError(c, "이 장치는 float64를 지원하지 않습니다. float32를 쓰세요");
    return t;
}
DT common(const Arr& a, const Arr& b) {
    if (a.weak != b.weak) {
        const Arr &s = a.weak ? b : a, &w = a.weak ? a : b;
        if (isF(s.t)) return s.t;
        if (isF(w.t)) return defF();
        return s.t == DT::B8 ? w.t : s.t;
    }
    if (a.t == b.t) return a.t == DT::F64 ? defF() : a.t;
    if (a.t == DT::B8) return b.t;
    if (b.t == DT::B8) return a.t;
    if (isF(a.t) || isF(b.t)) return defF();
    return DT::I64;
}
DT floating(const Arr& a) { return isF(a.t) && !a.weak ? a.t : defF(); }
std::vector<int64_t> joint(Ctx* c, const Arr& a, const Arr& b) {
    size_t n = std::max(a.shape.size(), b.shape.size());
    std::vector<int64_t> r(n);
    for (size_t i = 0; i < n; i++) {
        int64_t x = i < n - a.shape.size() ? 1 : a.shape[i - (n - a.shape.size())], y = i < n - b.shape.size() ? 1 : b.shape[i - (n - b.shape.size())];
        if (x != y && x != 1 && y != 1) rtError(c, "모양이 맞지 않습니다: " + shapeStr(a.shape) + "와(과) " + shapeStr(b.shape));
        r[i] = x == 1 ? y : x;
    }
    return r;
}

// Copies between two regular grids of elements. Used for slices, transposing and stretching.
struct Grid { int nd = 0; int64_t off = 0; std::array<int64_t, MAXD> st{}; };
void stridedCopy(size_t size, void* d, Grid gd, const void* s, Grid gs, const std::vector<int64_t>& shape) {
    int nd = (int)shape.size();
    int64_t n = count(shape);
    if (!n) return;
    std::array<int64_t, MAXD> sh{};
    for (int i = 0; i < nd; i++) sh[i] = shape[i];
    int64_t inner = nd ? sh[nd - 1] : 1, di = nd ? gd.st[nd - 1] : 0, si = nd ? gs.st[nd - 1] : 0;
    auto run = [&](auto z) {
        using T = decltype(z);
        T* dp = (T*)d;
        const T* sp = (const T*)s;
        auto start = [=](int64_t row, int64_t& a, int64_t& b) {
            a = gd.off; b = gs.off;
            for (int k = nd - 2; k >= 0; k--) { int64_t x = row % sh[k]; row /= sh[k]; a += x * gd.st[k]; b += x * gs.st[k]; }
        };
        if constexpr (ex::rows) ex::par(n / inner, [=](int64_t r) { int64_t a, b; start(r, a, b); for (int64_t i = 0; i < inner; i++) dp[a + i * di] = sp[b + i * si]; }, inner);
        else ex::par(n, [=](int64_t e) { int64_t a, b; start(e / inner, a, b); dp[a + e % inner * di] = sp[b + e % inner * si]; });
    };
    if (size == 1) run(uint8_t{}); else if (size == 4) run(uint32_t{}); else run(uint64_t{});
}
Grid dense(const std::vector<int64_t>& shape) {
    Grid g;
    g.nd = (int)shape.size();
    int64_t s = 1;
    for (int i = g.nd - 1; i >= 0; i--) { g.st[i] = s; s *= shape[i]; }
    return g;
}
Arr filled(DT t, std::vector<int64_t> shape, const Arr& v) {
    Arr r = make(t, std::move(shape));
    withT(t, [&](auto z) { using T = decltype(z); T x = val<T>(v), *p = data<T>(r); ex::par(r.n, [=](int64_t i) { p[i] = x; }); });
    return r;
}
Arr stored(const Arr& a) { return a.buf ? a : filled(a.t == DT::F64 ? defF() : a.t, a.shape, a); }
Arr stretch(const Arr& a, const std::vector<int64_t>& shape) {  // broadcasting; the shapes are known to fit
    if (a.buf && a.shape == shape) return a;
    if (a.n == 1) return filled(a.t, shape, one(a));
    Grid g = dense(a.shape), s;
    s.nd = (int)shape.size();
    int lead = s.nd - g.nd;
    for (int i = 0; i < g.nd; i++) s.st[i + lead] = a.shape[i] == 1 ? 0 : g.st[i];
    Arr r = make(a.t, shape);
    stridedCopy(dtSize(a.t), r.buf->p, dense(shape), a.buf->p, s, shape);
    return r;
}
Arr cast(const Arr& a, DT t) {
    if (a.t == t && !a.weak) return a;
    Arr r;
    if (!a.buf) { withT(t, [&](auto z) { r = numT(val<decltype(z)>(a)); }); r.shape = a.shape; return r; }
    r = make(t, a.shape);
    withT(a.t, [&](auto x) { withT(t, [&](auto y) {
        using S = decltype(x); using T = decltype(y);
        if constexpr (!std::is_same_v<S, T>) {
            const S* s = data<S>(a); T* d = data<T>(r);
            ex::par(a.n, [=](int64_t i) { d[i] = (T)s[i]; });
        }
    }); });
    return r;
}
Arr reshaped(Ctx* c, const Arr& a, std::vector<int64_t> shape) {
    int64_t known = 1, open = -1;
    for (size_t i = 0; i < shape.size(); i++) {
        if (shape[i] == -1 && open < 0) open = (int64_t)i;
        else if (shape[i] < 0) rtError(c, "모양에 쓸 수 없는 크기입니다: " + shapeStr(shape));
        else known *= shape[i];
    }
    if (open >= 0 && known && a.n % known == 0) shape[open] = a.n / known;
    if (shape.size() > MAXD || std::count(shape.begin(), shape.end(), -1) || count(shape) != a.n) rtError(c, "원소 " + std::to_string(a.n) + "개를 " + shapeStr(shape) + " 모양으로 바꿀 수 없습니다");
    Arr r = a;  // shares the memory until one of them is written to
    r.shape = shape; r.weak = false;
    return r;
}
Arr permuted(const Arr& a, const std::vector<int>& order) {
    if (!a.buf) return a;
    std::vector<int64_t> shape;
    Grid g = dense(a.shape), s;
    for (size_t i = 0; i < order.size(); i++) { shape.push_back(a.shape[order[i]]); s.st[i] = g.st[order[i]]; }
    s.nd = (int)order.size();
    Arr r = make(a.t, shape);
    stridedCopy(dtSize(a.t), r.buf->p, dense(shape), a.buf->p, s, shape);
    return r;
}
int axisOf(Ctx* c, const Arr& a, int64_t x) {
    int64_t nd = (int64_t)a.shape.size(), k = x < 0 ? x + nd : x;
    if (k < 0 || k >= nd) rtError(c, "축 " + std::to_string(x) + "이(가) 없습니다. 이 배열은 " + std::to_string(nd) + "차원입니다");
    return (int)k;
}

// ---------- element by element ----------
template <class T> struct In {  // an array or one value for all
    const T* p; T v;
    T operator()(int64_t i) const { return p ? p[i] : v; }
};
template <class T> In<T> in(const Arr& a) { return a.buf ? In<T>{data<T>(a), T{}} : In<T>{nullptr, val<T>(a)}; }

template <class T, class R, class F> Arr zip(const Arr& a, const Arr& b, const std::vector<int64_t>& shape, F f) {
    Arr r = make(dtOf<R>(), shape);
    In<T> x = in<T>(a), y = in<T>(b);
    R* d = data<R>(r);
    // Written out so that the compiler sees plain loops
    if (x.p && y.p) { const T *p = x.p, *q = y.p; ex::par(r.n, [=](int64_t i) { d[i] = f(p[i], q[i]); }); }
    else if (x.p) { const T* p = x.p; T v = y.v; ex::par(r.n, [=](int64_t i) { d[i] = f(p[i], v); }); }
    else if (y.p) { const T* q = y.p; T v = x.v; ex::par(r.n, [=](int64_t i) { d[i] = f(v, q[i]); }); }
    else { T v = x.v, w = y.v; ex::par(r.n, [=](int64_t i) { d[i] = f(v, w); }); }
    return r;
}
enum Bin { ADD, SUB, MUL, DIV, MOD, POW, MAXI, MINI, ATAN2, HYPOT, AND, OR, XOR, EQ, NE, LT, LE, GT, GE };
template <class T> T ipow(T a, T b) {
    if (b < 0) return a == 1 ? 1 : a == -1 ? (b & 1 ? -1 : 1) : 0;
    using U = std::make_unsigned_t<T>;
    U r = 1, x = (U)a;
    for (; b; b >>= 1) { if (b & 1) r *= x; x *= x; }
    return (T)r;
}
Arr binary(Ctx* c, Bin op, const Arr& a0, const Arr& b0) {
    std::vector<int64_t> shape = joint(c, a0, b0);
    bool both = !a0.buf && !b0.buf;  // two plain numbers
    DT t = common(a0, b0);
    bool flo = op == DIV || op == ATAN2 || op == HYPOT || (op == POW && !isF(t) && b0.weak && b0.i < 0);
    if (flo && !isF(t)) t = defF();
    if (t == DT::B8 && op <= MINI && op != MAXI && op != MINI) t = DT::I64;
    if (op >= AND && op <= XOR && isF(t)) rtError(c, "&, |, ^는 정수나 bool 배열에만 쓸 수 있습니다. 비교는 괄호로 묶으세요: (a > 1) & (a < 5)");
    auto ready = [&](const Arr& x) { Arr y = x.n == 1 ? one(x) : stretch(x, shape); y = cast(y, t); return y; };
    Arr a = ready(a0), b = ready(b0), r;
    withT(t, [&](auto z) {
        using T = decltype(z);
        auto num_ = [&](auto f) { r = zip<T, T>(a, b, shape, f); };
        auto cmp = [&](auto f) { r = zip<T, bool>(a, b, shape, f); };
        constexpr bool F = std::is_floating_point_v<T>, B = std::is_same_v<T, bool>;
        switch (op) {
            case EQ: return cmp([](T x, T y) { return x == y; });
            case NE: return cmp([](T x, T y) { return x != y; });
            case LT: return cmp([](T x, T y) { return x < y; });
            case LE: return cmp([](T x, T y) { return x <= y; });
            case GT: return cmp([](T x, T y) { return x > y; });
            case GE: return cmp([](T x, T y) { return x >= y; });
            case MAXI: return num_([](T x, T y) { return x > y || x != x ? x : y; });
            case MINI: return num_([](T x, T y) { return x < y || x != x ? x : y; });
            default: break;
        }
        if constexpr (!F) switch (op) {
            case AND: return num_([](T x, T y) { return (T)(x & y); });
            case OR: return num_([](T x, T y) { return (T)(x | y); });
            case XOR: return num_([](T x, T y) { return (T)(x ^ y); });
            default: break;
        }
        if constexpr (!F && !B) {
            using U = std::make_unsigned_t<T>;
            switch (op) {
                case ADD: return num_([](T x, T y) { return (T)((U)x + (U)y); });
                case SUB: return num_([](T x, T y) { return (T)((U)x - (U)y); });
                case MUL: return num_([](T x, T y) { return (T)((U)x * (U)y); });
                case MOD: return num_([](T x, T y) { if (y == 0 || y == -1) return (T)0; T m = x % y; return (T)(m && (m < 0) != (y < 0) ? m + y : m); });
                case POW: return num_([](T x, T y) { return ipow<T>(x, y); });
                default: break;
            }
        }
        if constexpr (F) switch (op) {
            case ADD: return num_([](T x, T y) { return x + y; });
            case SUB: return num_([](T x, T y) { return x - y; });
            case MUL: return num_([](T x, T y) { return x * y; });
            case DIV: return num_([](T x, T y) { return x / y; });
            case MOD: return num_([](T x, T y) { T m = nm::fmod(x, y); return m != 0 && (m < 0) != (y < 0) ? m + y : m; });
            case POW:
                if (!b.buf && val<T>(b) == 2) return num_([](T x, T) { return x * x; });
                return num_([](T x, T y) { return nm::pow(x, y); });
            case ATAN2: return num_([](T x, T y) { return nm::atan2(x, y); });
            case HYPOT: return num_([](T x, T y) { return nm::hypot(x, y); });
            default: break;
        }
    });
    if (both) { r = one(r); r.weak = a0.weak && b0.weak; }
    return r;
}

#define ND_FLOAT_FNS(X) X(sin) X(cos) X(tan) X(asin) X(acos) X(atan) X(sinh) X(cosh) X(tanh) X(asinh) X(acosh) X(atanh) \
    X(exp) X(exp2) X(expm1) X(log) X(log2) X(log10) X(log1p) X(sqrt) X(cbrt) X(erf)
enum Un { NEG, ABS, SIGN, SQUARE, FLOOR, CEIL, ROUND, TRUNC, NOT, ISNAN, ISINF, ISFINITE,
#define X(f) F_##f,
    ND_FLOAT_FNS(X)
#undef X
};
Arr unary(Un op, const Arr& a0) {
    bool flo = op > ISFINITE, test = op >= NOT && op <= ISFINITE;
    Arr a = flo ? cast(a0, floating(a0)) : a0.t == DT::F64 ? cast(a0, floating(a0)) : a0.t == DT::B8 && op <= SQUARE ? cast(a0, DT::I64) : a0;
    bool plain = !a.buf;
    if (!flo && !test && op >= FLOOR && !isF(a.t)) return a;
    a = stored(a);
    Arr r = make(test ? DT::B8 : a.t, a.shape);
    withT(a.t, [&](auto z) {
        using T = decltype(z);
        const T* p = data<T>(a);
        auto map = [&](auto f) { using R = decltype(f(z)); R* d = data<R>(r); ex::par(a.n, [=](int64_t i) { d[i] = f(p[i]); }, 4); };
        constexpr bool F = std::is_floating_point_v<T>;
        if (op == NOT) return map([](T x) -> bool { return x == T(0); });
        if constexpr (!F) {
            if (op == ISNAN || op == ISINF) return map([](T) -> bool { return false; });
            if (op == ISFINITE) return map([](T) -> bool { return true; });
        }
        if constexpr (!std::is_same_v<T, bool>) switch (op) {
            case NEG: return map([](T x) -> T { return -x; });
            case ABS: return map([](T x) -> T { return x < 0 || (x == 0) ? T(0) - x : x; });
            case SIGN: return map([](T x) -> T { return x > 0 ? T(1) : x < 0 ? T(-1) : x; });
            case SQUARE: return map([](T x) -> T { return x * x; });
            default: break;
        }
        if constexpr (F) switch (op) {
            case FLOOR: return map([](T x) -> T { return nm::floor(x); });
            case CEIL: return map([](T x) -> T { return nm::ceil(x); });
            case ROUND: return map([](T x) -> T { return nm::rint(x); });
            case TRUNC: return map([](T x) -> T { return nm::trunc(x); });
            case ISNAN: return map([](T x) -> bool { return x != x; });
            case ISINF: return map([](T x) -> bool { return x == std::numeric_limits<T>::infinity() || x == -std::numeric_limits<T>::infinity(); });
            case ISFINITE: return map([](T x) -> bool { return x - x == T(0); });
#define X(f) case F_##f: return map([](T x) -> T { return nm::f(x); });
            ND_FLOAT_FNS(X)
#undef X
            default: break;
        }
    });
    if (plain) { r = one(r); r.weak = a0.weak; }
    return r;
}

// ---------- reductions ----------
enum Red { SUM, PROD, MAX, MIN, ANY, ALL, ARGMAX, ARGMIN };
template <class T> struct At { T v; int64_t i; };
// Runs go(type of the result, start, what to add for (value, position), how to join two partial results, last step)
template <class T, class G> void redPlan(Red op, G go) {
    using L = std::conditional_t<std::is_floating_point_v<T>, T, int64_t>;
    using Lim = std::numeric_limits<T>;
    constexpr bool F = std::is_floating_point_v<T>;
    T lo = F ? -Lim::infinity() : Lim::lowest(), hi = F ? Lim::infinity() : Lim::max();
    auto same = [](auto x) { return x; };
    switch (op) {
        case SUM: return go(L(0), [](T x, int64_t) { return (L)x; }, [](L a, L b) { return (L)(a + b); }, same);
        case PROD: return go(L(1), [](T x, int64_t) { return (L)x; }, [](L a, L b) { return (L)(a * b); }, same);
        case MAX: return go(lo, [](T x, int64_t) { return x; }, [](T a, T b) { return a > b || a != a ? a : b; }, same);
        case MIN: return go(hi, [](T x, int64_t) { return x; }, [](T a, T b) { return a < b || a != a ? a : b; }, same);
        case ANY: return go(false, [](T x, int64_t) { return x != T(0); }, [](bool a, bool b) { return a || b; }, same);
        case ALL: return go(true, [](T x, int64_t) { return x != T(0); }, [](bool a, bool b) { return a && b; }, same);
        // Of equal values the first one; a NaN wins, as in max
        case ARGMAX: return go(At<T>{lo, INT64_MAX}, [](T x, int64_t i) { return At<T>{x, i}; },
            [](At<T> a, At<T> b) { if (a.i > b.i) { At<T> t = a; a = b; b = t; } return b.i == INT64_MAX || a.v >= b.v || a.v != a.v ? a : b; }, [](At<T> a) { return a.i; });
        case ARGMIN: return go(At<T>{hi, INT64_MAX}, [](T x, int64_t i) { return At<T>{x, i}; },
            [](At<T> a, At<T> b) { if (a.i > b.i) { At<T> t = a; a = b; b = t; } return b.i == INT64_MAX || a.v <= b.v || a.v != a.v ? a : b; }, [](At<T> a) { return a.i; });
    }
}
Arr reduceAll(Ctx* c, Red op, const Arr& a0) {
    if (!a0.n && op >= MAX && op != ANY && op != ALL) rtError(c, "빈 배열에는 최대/최소가 없습니다");
    Arr a = stored(a0), r;
    withT(a.t, [&](auto z) {
        using T = decltype(z);
        const T* p = data<T>(a);
        redPlan<T>(op, [&](auto id, auto get, auto join, auto fin) {
            using R = decltype(id);
            r = numT(fin(ex::reduce<R>(a.n, id, [=](int64_t i) { return get(p[i], i); }, join)));
        });
    });
    return r;
}
Arr reduceAxis(Ctx* c, Red op, const Arr& a0, int64_t axis) {
    int k = axisOf(c, a0, axis);
    Arr a = stored(a0), r;
    int64_t len = a.shape[k], inner = 1;
    for (size_t i = k + 1; i < a.shape.size(); i++) inner *= a.shape[i];
    if (!len && op >= MAX && op != ANY && op != ALL) rtError(c, "빈 배열에는 최대/최소가 없습니다");
    std::vector<int64_t> shape = a.shape;
    shape.erase(shape.begin() + k);
    withT(a.t, [&](auto z) {
        using T = decltype(z);
        const T* p = data<T>(a);
        redPlan<T>(op, [&](auto id, auto get, auto join, auto fin) {
            using R = decltype(fin(id));
            r = make(dtOf<R>(), shape);
            R* d = data<R>(r);
            if constexpr (ex::rows) if (inner > 1) {  // row by row, in the order of the memory
                using S = decltype(id);
                ex::par(r.n / inner, [=](int64_t o) {
                    std::vector<S> acc((size_t)inner, id);
                    const T* q = p + o * len * inner;
                    for (int64_t j = 0; j < len; j++, q += inner) for (int64_t i = 0; i < inner; i++) acc[i] = join(acc[i], get(q[i], j));
                    for (int64_t i = 0; i < inner; i++) d[o * inner + i] = fin(acc[i]);
                }, len * inner);
                return;
            }
            ex::par(r.n, [=](int64_t o) {
                const T* q = p + o / inner * len * inner + o % inner;
                auto acc = id;
                for (int64_t j = 0; j < len; j++) acc = join(acc, get(q[j * inner], j));
                d[o] = fin(acc);
            }, len);
        });
    });
    if (shape.empty()) r = one(r);
    return r;
}
Arr red(Ctx* c, Red op, const Arr& a, const int64_t* axis) { return axis ? reduceAxis(c, op, a, *axis) : reduceAll(c, op, a); }
Arr mean(Ctx* c, const Arr& a, const int64_t* axis) {
    int64_t n = axis ? a.shape[axisOf(c, a, *axis)] : a.n;
    return binary(c, DIV, red(c, SUM, cast(a, floating(a)), axis), num((double)n, floating(a)));
}
Arr variance(Ctx* c, const Arr& a0, const int64_t* axis) {
    Arr a = cast(a0, floating(a0)), m = mean(c, a, axis);
    if (axis && m.buf) { auto s = a.shape; s[axisOf(c, a, *axis)] = 1; m = reshaped(c, m, s); }
    return mean(c, unary(SQUARE, binary(c, SUB, a, m)), axis);
}

// ---------- matrices ----------
Arr matmul(Ctx* c, const Arr& a0, const Arr& b0) {
    size_t da = a0.shape.size(), db = b0.shape.size();
    if (da < 1 || da > 2 || db < 1 || db > 2) rtError(c, "matmul은 1차원과 2차원 배열에만 됩니다");
    int64_t n = da == 2 ? a0.shape[0] : 1, k = a0.shape.back(), kb = b0.shape[0], m = db == 2 ? b0.shape[1] : 1;
    if (k != kb) rtError(c, "행렬 크기가 맞지 않습니다: " + shapeStr(a0.shape) + "와(과) " + shapeStr(b0.shape));
    DT t = common(a0, b0);
    if (t == DT::B8) t = DT::I64;
    Arr a = stored(cast(a0, t)), b = stored(cast(b0, t));
    std::vector<int64_t> shape;
    if (da == 2) shape.push_back(n);
    if (db == 2) shape.push_back(m);
    Arr r = make(t, shape);
    if (!ex::rows && m > 1) b = permuted(b, {1, 0});
    withT(t, [&](auto z) {
        using T = decltype(z);
        const T *x = data<T>(a), *y = data<T>(b);
        T* d = data<T>(r);
        if (!ex::rows || m == 1) {
            ex::par(n * m, [=](int64_t e) {
                const T *p = x + e / m * k, *q = y + e % m * k;
                T s = 0;
                for (int64_t i = 0; i < k; i++) s += p[i] * q[i];
                d[e] = s;
            }, k);
            return;
        }
        ex::par(n, [=](int64_t i) {
            T* o = d + i * m;
            for (int64_t j = 0; j < m; j++) o[j] = 0;
            for (int64_t l = 0; l < k; l++) { T v = x[i * k + l]; const T* q = y + l * m; for (int64_t j = 0; j < m; j++) o[j] += v * q[j]; }
        }, k * m);
    });
    if (shape.empty()) r = one(r);
    return r;
}
// Solves a x = b in place; false when a is singular. Returns the determinant in det.
bool gauss(std::vector<double>& a, std::vector<double>& b, int64_t n, int64_t m, double& det) {
    det = 1;
    for (int64_t k = 0; k < n; k++) {
        int64_t p = k;
        for (int64_t i = k + 1; i < n; i++) if (std::fabs(a[i * n + k]) > std::fabs(a[p * n + k])) p = i;
        if (a[p * n + k] == 0) { det = 0; return false; }
        if (p != k) { det = -det; std::swap_ranges(&a[k * n], &a[k * n] + n, &a[p * n]); if (m) std::swap_ranges(&b[k * m], &b[k * m] + m, &b[p * m]); }
        det *= a[k * n + k];
        for (int64_t i = k + 1; i < n; i++) {
            double f = a[i * n + k] / a[k * n + k];
            if (f == 0) continue;
            for (int64_t j = k; j < n; j++) a[i * n + j] -= f * a[k * n + j];
            for (int64_t j = 0; j < m; j++) b[i * m + j] -= f * b[k * m + j];
        }
    }
    for (int64_t j = 0; j < m; j++) for (int64_t i = n - 1; i >= 0; i--) {
        double s = b[i * m + j];
        for (int64_t l = i + 1; l < n; l++) s -= a[i * n + l] * b[l * m + j];
        b[i * m + j] = s / a[i * n + i];
    }
    return true;
}
int64_t square(Ctx* c, const Arr& a) {
    if (a.shape.size() != 2 || a.shape[0] != a.shape[1]) rtError(c, "정사각 행렬이어야 합니다 (shape " + shapeStr(a.shape) + ")");
    return a.shape[0];
}

// ---------- indexing ----------
// Per dimension four slots: what is there (0 an index, otherwise 1 + 2 start + 4 stop + 8 step), index or start, stop, step
struct Pick { Grid g; std::vector<int64_t> shape; };
Pick pick(Ctx* c, const Arr& a, const Slot* s, int64_t n) {
    int64_t nd = (int64_t)a.shape.size();
    if (n > nd) rtError(c, std::to_string(nd) + "차원 배열에 인덱스를 " + std::to_string(n) + "개 썼습니다");
    Pick r;
    Grid g = dense(a.shape);
    for (int64_t k = 0; k < nd; k++) {
        int64_t len = a.shape[k], kind = k < n ? s[4 * k].i : 1;
        if (!kind) {
            int64_t i = s[4 * k + 1].i;
            if (i < -len || i >= len) rtError(c, "인덱스 " + std::to_string(i) + "이(가) 범위를 벗어났습니다 (축 " + std::to_string(k) + "의 크기 " + std::to_string(len) + ")");
            r.g.off += (i < 0 ? i + len : i) * g.st[k];
            continue;
        }
        int64_t step = kind & 8 ? s[4 * k + 3].i : 1;
        if (!step) rtError(c, "슬라이스의 간격은 0일 수 없습니다");
        auto fix = [&](int64_t v) { if (v < 0) v += len; return step > 0 ? std::clamp<int64_t>(v, 0, len) : std::clamp<int64_t>(v, -1, len - 1); };
        int64_t from = kind & 2 ? fix(s[4 * k + 1].i) : step > 0 ? 0 : len - 1, to = kind & 4 ? fix(s[4 * k + 2].i) : step > 0 ? len : -1;
        int64_t m = step > 0 ? (to - from + step - 1) / step : (from - to - step - 1) / -step;
        m = std::max<int64_t>(m, 0);
        if (m) r.g.off += from * g.st[k];
        r.g.st[r.shape.size()] = step * g.st[k];
        r.shape.push_back(m);
    }
    r.g.nd = (int)r.shape.size();
    return r;
}
// Positions along the first axis (or in the whole array, for a mask of its shape)
struct Where { std::vector<int64_t> at, shape; int64_t row; };
Where places(Ctx* c, const Arr& a, const Arr& ix) {
    Where w;
    w.row = 1;
    if (ix.t == DT::B8) {
        size_t k = ix.shape.size();
        if (!k || k > a.shape.size() || !std::equal(ix.shape.begin(), ix.shape.end(), a.shape.begin())) rtError(c, "마스크 " + shapeStr(ix.shape) + "이(가) 배열 " + shapeStr(a.shape) + "에 맞지 않습니다");
        std::unique_ptr<bool[]> m(new bool[ix.n + 1]);
        ex::toHost(m.get(), stored(ix).buf->p, ix.n);
        for (int64_t i = 0; i < ix.n; i++) if (m[i]) w.at.push_back(i);
        w.shape = {(int64_t)w.at.size()};
        for (size_t i = k; i < a.shape.size(); i++) { w.shape.push_back(a.shape[i]); w.row *= a.shape[i]; }
        return w;
    }
    if (isF(ix.t)) rtError(c, "인덱스 배열은 정수나 bool이어야 합니다");
    if (a.shape.empty()) rtError(c, "0차원 배열에는 인덱스를 쓸 수 없습니다");
    int64_t len = a.shape[0];
    w.at = host<int64_t>(ix);
    for (auto& i : w.at) { if (i < -len || i >= len) rtError(c, "인덱스 " + std::to_string(i) + "이(가) 범위를 벗어났습니다 (크기 " + std::to_string(len) + ")"); if (i < 0) i += len; }
    w.shape = ix.shape;
    for (size_t i = 1; i < a.shape.size(); i++) { w.shape.push_back(a.shape[i]); w.row *= a.shape[i]; }
    return w;
}
void own(Arr& a) {  // before writing
    if (!a.buf) { a = stored(a); a.weak = false; return; }
    if (a.buf.use_count() == 1) return;
    Arr r = make(a.t, a.shape);
    Grid g; g.nd = 1; g.st[0] = 1;
    stridedCopy(dtSize(a.t), r.buf->p, g, a.buf->p, g, {a.n});
    a = r;
}

// ---------- text ----------
std::string text(const Arr& a, int prec) {
    std::vector<int64_t> sh = a.shape;
    bool cut = a.n > 1000;
    std::vector<double> d; std::vector<int64_t> n;
    if (isF(a.t)) d = host<double>(a); else n = host<int64_t>(a);
    auto cell = [&](int64_t i) {
        if (!isF(a.t)) return std::to_string(n[i]);
        char b[400];
        if (prec >= 0) snprintf(b, sizeof b, "%.*f", prec, d[i]);
        else if (gNumFmt.set) { char f[] = {'%', '.', '*', gNumFmt.conv, 0}; snprintf(b, sizeof b, f, gNumFmt.prec, d[i]); }
        else snprintf(b, sizeof b, "%g", d[i]);
        return std::string(b);
    };
    if (sh.empty()) return cell(0);
    size_t w = 0;
    std::string out;
    std::function<void(size_t, int64_t, int64_t, bool)> go = [&](size_t k, int64_t at, int64_t size, bool measure) {
        int64_t sub = sh[k] ? size / sh[k] : 0;
        bool last = k + 1 == sh.size();
        if (!measure) out += "[";
        for (int64_t i = 0; i < sh[k]; i++) {
            if (!measure && i) out += last ? ", " : "," + std::string(sh.size() - k - 1, '\n') + std::string(k + 1, ' ');
            if (cut && sh[k] > 6 && i == 3) { if (!measure) out += "..."; i = sh[k] - 4; continue; }
            if (!last) { go(k + 1, at + i * sub, sub, measure); continue; }
            std::string s = cell(at + i);
            if (measure) w = std::max(w, s.size()); else out += std::string(w > s.size() ? w - s.size() : 0, ' ') + s;
        }
        if (!measure) out += "]";
    };
    if (sh.size() > 1) go(0, 0, a.n, true);
    go(0, 0, a.n, false);
    return out;
}

// ---------- natives ----------
template <Native F> void entry(Ctx* c, Slot* a) { ex::enter(c, [&] { F(c, a); }); }
#define ND_IMPL(fn, ...) \
    static void fn(Ctx*, Slot*); \
    [[maybe_unused]] const int DDAK_CAT(reg_, fn) = [] { for (const char* n : {__VA_ARGS__}) regNative((std::string(ND_MOD "::") + n).c_str(), entry<fn>); return 0; }(); \
    static void fn([[maybe_unused]] Ctx* c, [[maybe_unused]] Slot* a)
#define ND(...) ND_IMPL(DDAK_CAT(nd_, __LINE__), __VA_ARGS__)
#define A(i) arr(c, a[i])

std::vector<int64_t> dims(Ctx* c, Slot s) {
    auto* v = (Vec*)s.p;
    std::vector<int64_t> r;
    for (int64_t i = 0; v && i < v->len; i++) { r.push_back(v->data[i].i); if (r.back() < 0) rtError(c, "크기는 0 이상이어야 합니다: " + shapeStr(r)); }
    if (r.size() > MAXD) rtError(c, "배열은 " + std::to_string(MAXD) + "차원까지 됩니다");
    return r;
}
Slot intVec(const std::vector<int64_t>& v) { Vec* o = mkVec(vecOfInt(32, false), 0); for (auto x : v) vecPush(o, SI(x)); return SP(o); }

// plain values to arrays and back
ND("__fromd") { Arr r = num(a[0].d); r.weak = true; a[0] = box(r); }
ND("__fromi") { Arr r = num(a[0].i); r.weak = true; a[0] = box(r); }
ND("__fromb") { a[0] = box(num(a[0].i, DT::B8)); }
ND("__tod") { a[0] = SD(val<double>(item(c, A(0)))); }
ND("__toi") { a[0] = SI(val<int64_t>(item(c, A(0)))); }
ND("__tob") { a[0] = SI(val<bool>(item(c, A(0)))); }
ND("__fromvec") {
    Type* t = c->prog->types[a[1].i];
    std::vector<int64_t> shape;
    Type* e = t;
    auto* v = (Vec*)a[0].p;
    for (; e->k == K::Vector; e = e->elem) { shape.push_back(v ? v->len : 0); v = v && v->len && e->elem->k == K::Vector ? (Vec*)v->data[0].p : nullptr; }
    if (shape.size() > MAXD) rtError(c, "배열은 " + std::to_string(MAXD) + "차원까지 됩니다");
    std::vector<Slot> flat;
    std::function<void(Vec*, size_t)> go = [&](Vec* x, size_t k) {
        if ((x ? x->len : 0) != shape[k]) rtError(c, "안쪽 vector들의 길이가 서로 다릅니다");
        for (int64_t i = 0; x && i < x->len; i++) if (k + 1 < shape.size()) go((Vec*)x->data[i].p, k + 1); else flat.push_back(x->data[i]);
    };
    go((Vec*)a[0].p, 0);
    if (e->k == K::Double) {
        std::vector<double> d;
        for (auto s : flat) d.push_back(s.d);
        a[0] = box(fromHost(e->bits == 32 ? DT::F32 : defF(), d, shape));
    } else {
        std::vector<int64_t> d;
        for (auto s : flat) d.push_back(s.i);
        a[0] = box(fromHost(e->k == K::Bool ? DT::B8 : DT::I64, d, shape));
    }
}
ND("__tovec") {
    Arr& x = A(0);
    Type* t = c->prog->types[a[1].i];
    size_t depth = 0;
    Type* e = t;
    for (; e->k == K::Vector; e = e->elem) depth++;
    if (depth != x.shape.size()) rtError(c, std::to_string(x.shape.size()) + "차원 배열을 " + t->str() + "(으)로 바꿀 수 없습니다");
    std::vector<double> d; std::vector<int64_t> n;
    if (e->k == K::Double) d = host<double>(x); else n = host<int64_t>(x);
    size_t at = 0;
    std::function<Slot(Type*, size_t)> go = [&](Type* y, size_t k) {
        Vec* v = mkVec(y, 0);
        for (int64_t i = 0; i < x.shape[k]; i++) {
            if (k + 1 < depth) vecPush(v, go(y->elem, k + 1));
            else if (e->k == K::Double) vecPush(v, SD(e->bits == 32 ? (float)d[at++] : d[at++]));
            else { int64_t z = n[at++]; vecPush(v, SI(e->k == K::Bool ? z != 0 : e->bits == 32 ? (int32_t)z : z)); }
        }
        return SP(v);
    };
    a[0] = go(t, 0);
}
ND("__str") {
    std::string f = toStd(a[1]);
    size_t dot = f.find('.');
    a[0] = SP(mkStr(text(A(0), dot == f.npos ? -1 : atoi(f.c_str() + dot + 1))));
}

// making arrays
ND("array") { Arr& x = A(0); a[0] = box(stored(cast(x, wanted(c, a[1], x.t == DT::F64 ? defF() : x.t)))); arr(c, a[0]).buf.use_count() > 1 ? own(arr(c, a[0])) : void(); }
ND("zeros") { a[0] = box(filled(wanted(c, a[1], defF()), {std::max<int64_t>(a[0].i, 0)}, num(0.0))); }
ND("zeros__2") { a[0] = box(filled(wanted(c, a[1], defF()), dims(c, a[0]), num(0.0))); }
ND("ones") { a[0] = box(filled(wanted(c, a[1], defF()), {std::max<int64_t>(a[0].i, 0)}, num(1.0))); }
ND("ones__2") { a[0] = box(filled(wanted(c, a[1], defF()), dims(c, a[0]), num(1.0))); }
static Slot full(Ctx* c, Slot* a, std::vector<int64_t> shape) { Arr v = item(c, A(1)); return box(filled(wanted(c, a[2], v.t == DT::F64 ? defF() : v.t), std::move(shape), v)); }
ND("full") { a[0] = full(c, a, {std::max<int64_t>(a[0].i, 0)}); }
ND("full__2") { a[0] = full(c, a, dims(c, a[0])); }
ND("zeros_like") { Arr& x = A(0); a[0] = box(filled(x.t, x.shape, num(0.0))); }
ND("ones_like") { Arr& x = A(0); a[0] = box(filled(x.t, x.shape, num(1.0))); }
ND("eye") {
    int64_t n = std::max<int64_t>(a[0].i, 0);
    Arr r = make(wanted(c, a[1], defF()), {n, n});
    withT(r.t, [&](auto z) { using T = decltype(z); T* p = data<T>(r); ex::par(r.n, [=](int64_t i) { p[i] = (T)(i % (n + 1) == 0); }); });
    a[0] = box(r);
}
ND("arange") {
    Arr from = num((int64_t)0), to = item(c, A(0)), step = num((int64_t)1);
    if (a[1].p) { from = to; to = item(c, A(1)); }
    if (a[2].p) step = item(c, A(2));
    if (step.d == 0) rtError(c, "arange의 간격은 0일 수 없습니다");
    bool f = isF(from.t) || isF(to.t) || isF(step.t);
    int64_t n = f ? (int64_t)std::ceil((to.d - from.d) / step.d) : step.i > 0 ? (to.i - from.i + step.i - 1) / step.i : (from.i - to.i - step.i - 1) / -step.i;
    Arr r = make(wanted(c, a[3], f ? defF() : DT::I64), {std::max<int64_t>(n, 0)});
    withT(r.t, [&](auto z) {
        using T = decltype(z);
        T* p = data<T>(r);
        if constexpr (std::is_floating_point_v<T>) { T s = (T)from.d, d = (T)step.d; ex::par(r.n, [=](int64_t i) { p[i] = s + (T)i * d; }); }
        else { int64_t s = from.i, d = step.i; ex::par(r.n, [=](int64_t i) { p[i] = (T)(s + i * d); }); }
    });
    a[0] = box(r);
}
ND("linspace") {
    int64_t n = a[2].i ? a[2].i : 50;
    if (n < 0) rtError(c, "linspace의 개수는 0 이상이어야 합니다");
    Arr r = make(defF(), {n});
    withF(r.t, [&](auto z) { using T = decltype(z); T *p = data<T>(r), s = (T)a[0].d, e = (T)a[1].d; ex::par(n, [=](int64_t i) { p[i] = i == n - 1 && n > 1 ? e : s + (e - s) * (T)i / (T)(n > 1 ? n - 1 : 1); }); });
    a[0] = box(r);
}

// random numbers: each one is computed from the seed and its position, so that every device gives the same
uint64_t seed_ = 0, used = 0;
inline uint64_t mix(uint64_t x) { x += 0x9e3779b97f4a7c15ull; x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull; x = (x ^ (x >> 27)) * 0x94d049bb133111ebull; return x ^ (x >> 31); }
template <class T> T unit(uint64_t r) { if constexpr (sizeof(T) == 4) return (T)(r >> 40) * 0x1p-24f; else return (T)(r >> 11) * 0x1p-53; }
uint64_t take(int64_t n) {
    if (!seed_) seed_ = mix((uint64_t)time(nullptr) ^ (uint64_t)(uintptr_t)&n) | 1;
    uint64_t s = mix(seed_) + used;
    used += (uint64_t)n;
    return s;
}
Arr uniform(Ctx* c, Slot type, std::vector<int64_t> shape) {
    Arr r = make(wanted(c, type, defF()), std::move(shape));
    if (!isF(r.t)) rtError(c, "rand에는 float32나 float64를 쓰세요");
    uint64_t s = take(r.n);
    withF(r.t, [&](auto z) { using T = decltype(z); T* p = data<T>(r); ex::par(r.n, [=](int64_t i) { p[i] = unit<T>(mix(s + (uint64_t)i)); }, 4); });
    return r;
}
Arr normal(Ctx* c, Slot type, std::vector<int64_t> shape) {
    Arr r = make(wanted(c, type, defF()), std::move(shape));
    if (!isF(r.t)) rtError(c, "randn에는 float32나 float64를 쓰세요");
    uint64_t s = take(2 * r.n);
    withF(r.t, [&](auto z) {
        using T = decltype(z);
        T* p = data<T>(r);
        ex::par(r.n, [=](int64_t i) {
            T u = T(1) - unit<T>(mix(s + 2 * (uint64_t)i)), v = unit<T>(mix(s + 2 * (uint64_t)i + 1));
            p[i] = nm::sqrt(T(-2) * nm::log(u)) * nm::cos(T(6.283185307179586) * v);
        }, 16);
    });
    return r;
}
ND("seed") { seed_ = mix((uint64_t)a[0].i) | 1; used = 0; }
ND("rand") { a[0] = box(uniform(c, a[1], {std::max<int64_t>(a[0].i, 0)})); }
ND("rand__2") { a[0] = box(uniform(c, a[1], dims(c, a[0]))); }
ND("randn") { a[0] = box(normal(c, a[1], {std::max<int64_t>(a[0].i, 0)})); }
ND("randn__2") { a[0] = box(normal(c, a[1], dims(c, a[0]))); }
Arr integers(Ctx* c, int64_t lo, int64_t hi, std::vector<int64_t> shape) {  // hi is not included
    if (lo >= hi) rtError(c, "randint의 범위가 비었습니다");
    Arr r = make(DT::I64, std::move(shape));
    uint64_t s = take(r.n), w = (uint64_t)hi - (uint64_t)lo;
    int64_t* p = data<int64_t>(r);
    ex::par(r.n, [=](int64_t i) { p[i] = (int64_t)((uint64_t)lo + mix(s + (uint64_t)i) % w); }, 4);
    return r;
}
ND("randint") { a[0] = box(integers(c, a[0].i, a[1].i, {std::max<int64_t>(a[2].i, 0)})); }
ND("randint__2") { a[0] = box(integers(c, a[0].i, a[1].i, dims(c, a[2]))); }

// what an array is
ND("Array.get_shape") { a[0] = intVec(A(0).shape); }
ND("Array.get_ndim") { a[0] = SI((int64_t)A(0).shape.size()); }
ND("Array.get_size") { a[0] = SI(A(0).n); }
ND("Array.get_dtype") { a[0] = SP(mkStr(dtName(A(0).t))); }
Arr turned(const Arr& x) { std::vector<int> o; for (int i = (int)x.shape.size() - 1; i >= 0; i--) o.push_back(i); return o.size() < 2 ? x : permuted(x, o); }
ND("Array.get_T", "Array.transpose", "transpose") { a[0] = box(turned(A(0))); }
ND("Array.transpose__2", "transpose__2") {
    Arr& x = A(0);
    std::vector<int> o;
    for (auto k : dims(c, a[1])) o.push_back((int)k);
    auto s = o;
    std::sort(s.begin(), s.end());
    for (size_t i = 0; i < s.size() || i < x.shape.size(); i++) if (s.size() != x.shape.size() || s[i] != (int)i) rtError(c, "transpose에는 0부터 " + std::to_string((int)x.shape.size() - 1) + "까지의 축을 한 번씩 쓰세요");
    a[0] = box(permuted(x, o));
}
ND("Array.reshape") { a[0] = box(reshaped(c, A(0), {a[1].i})); }
ND("Array.reshape__2") { a[0] = box(reshaped(c, A(0), {a[1].i, a[2].i})); }
ND("Array.reshape__3") { a[0] = box(reshaped(c, A(0), {a[1].i, a[2].i, a[3].i})); }
ND("Array.reshape__4") { std::vector<int64_t> s; auto* v = (Vec*)a[1].p; for (int64_t i = 0; v && i < v->len; i++) s.push_back(v->data[i].i); a[0] = box(reshaped(c, A(0), s)); }
ND("Array.flatten") { a[0] = box(reshaped(c, A(0), {-1})); }
ND("Array.squeeze") { Arr& x = A(0); std::vector<int64_t> s; for (auto n : x.shape) if (n != 1) s.push_back(n); a[0] = box(reshaped(c, x, s)); }
ND("Array.astype") { a[0] = box(cast(A(0), wanted(c, a[1], A(0).t))); }
ND("Array.copy") { Arr x = A(0); own(x); a[0] = box(x); }
ND("Array.fill") { Arr& x = A(0); x = filled(x.t, x.shape, item(c, A(1))); }
ND("Array.item") { a[0] = SD(val<double>(item(c, A(0)))); }
ND("Array.to_vector") { Vec* v = mkVec(vecOf(K::Double), 0); for (double d : host<double>(A(0))) vecPush(v, SD(d)); a[0] = SP(v); }
ND("Array.to_string") { a[0] = SP(mkStr(text(A(0), -1))); }

// operators and functions
#define B(op, ...) ND(__VA_ARGS__) { a[0] = box(binary(c, op, A(0), A(1))); }
B(ADD, "operator+")
B(SUB, "operator-")
B(MUL, "operator*")
B(DIV, "operator/")
B(MOD, "operator%")
B(AND, "operator&")
B(OR, "operator|")
B(XOR, "operator^")
B(EQ, "operator==")
B(NE, "operator!=")
B(LT, "operator<")
B(LE, "operator<=")
B(GT, "operator>")
B(GE, "operator>=")
B(POW, "pow")
B(MAXI, "maximum")
B(MINI, "minimum")
B(ATAN2, "atan2")
B(HYPOT, "hypot")
#undef B
template <int Op> void un(Ctx* c, Slot* a) { a[0] = box(unary((Un)Op, A(0))); }
const int unaries = [] {
    auto add = [](const char* n, Native f) { regNative((std::string(ND_MOD "::") + n).c_str(), f); };
    add("__neg", entry<un<NEG>>); add("__not", entry<un<NOT>>);
    add("abs", entry<un<ABS>>); add("sign", entry<un<SIGN>>); add("square", entry<un<SQUARE>>);
    add("floor", entry<un<FLOOR>>); add("ceil", entry<un<CEIL>>); add("round", entry<un<ROUND>>); add("trunc", entry<un<TRUNC>>);
    add("isnan", entry<un<ISNAN>>); add("isinf", entry<un<ISINF>>); add("isfinite", entry<un<ISFINITE>>);
#define X(f) add(#f, entry<un<F_##f>>);
    ND_FLOAT_FNS(X)
#undef X
    return 0;
}();
ND("clip") { a[0] = box(binary(c, MINI, binary(c, MAXI, A(0), A(1)), A(2))); }
ND("where") {
    Arr m = A(0), x = A(1), y = A(2);
    DT t = common(x, y);
    Arr probe = x; probe.shape = joint(c, x, y);
    std::vector<int64_t> shape = joint(c, m, probe);
    m = stretch(stored(cast(m, DT::B8)), shape);
    auto ready = [&](const Arr& v) { return cast(v.n == 1 ? one(v) : stretch(v, shape), t); };
    x = ready(x); y = ready(y);
    Arr r = make(t, shape);
    withT(t, [&](auto z) { using T = decltype(z); In<T> p = in<T>(x), q = in<T>(y); const bool* b = data<bool>(m); T* d = data<T>(r); ex::par(r.n, [=](int64_t i) { d[i] = b[i] ? p(i) : q(i); }); });
    a[0] = box(shape.empty() ? one(r) : r);
}

#define R(op, name) \
    ND(name, "Array." name) { a[0] = box(red(c, op, A(0), nullptr)); }
#define R2(op, name) \
    ND(name "__2", "Array." name "__2") { a[0] = box(red(c, op, A(0), &a[1].i)); }
R(SUM, "sum")
R2(SUM, "sum")
R(PROD, "prod")
R2(PROD, "prod")
R(MAX, "max")
R2(MAX, "max")
R(MIN, "min")
R2(MIN, "min")
R(ANY, "any")
R2(ANY, "any")
R(ALL, "all")
R2(ALL, "all")
R(ARGMAX, "argmax")
R2(ARGMAX, "argmax")
R(ARGMIN, "argmin")
R2(ARGMIN, "argmin")
#undef R
#undef R2
ND("mean", "Array.mean") { a[0] = box(mean(c, A(0), nullptr)); }
ND("mean__2", "Array.mean__2") { a[0] = box(mean(c, A(0), &a[1].i)); }
ND("var", "Array.var") { a[0] = box(variance(c, A(0), nullptr)); }
ND("var__2", "Array.var__2") { a[0] = box(variance(c, A(0), &a[1].i)); }
ND("std", "Array.std") { a[0] = box(unary(F_sqrt, variance(c, A(0), nullptr))); }
ND("std__2", "Array.std__2") { a[0] = box(unary(F_sqrt, variance(c, A(0), &a[1].i))); }

ND("matmul", "dot", "Array.dot") { a[0] = box(matmul(c, A(0), A(1))); }
ND("norm") { Arr& x = A(0); a[0] = box(unary(F_sqrt, reduceAll(c, SUM, unary(SQUARE, cast(x, floating(x)))))); }
ND("det") { Arr& x = A(0); int64_t n = square(c, x); auto m = host<double>(x); std::vector<double> none; double d; gauss(m, none, n, 0, d); a[0] = box(num(d, defF())); }
ND("inv") {
    Arr& x = A(0);
    int64_t n = square(c, x);
    auto m = host<double>(x);
    std::vector<double> e((size_t)(n * n));
    for (int64_t i = 0; i < n; i++) e[i * n + i] = 1;
    double d;
    if (!gauss(m, e, n, n, d)) rtError(c, "역행렬이 없는 행렬입니다");
    a[0] = box(fromHost(floating(x), e, {n, n}));
}
ND("solve") {
    Arr &x = A(0), &y = A(1);
    int64_t n = square(c, x);
    if (y.shape.empty() || y.shape.size() > 2 || y.shape[0] != n) rtError(c, "solve: 크기가 맞지 않습니다: " + shapeStr(x.shape) + "와(과) " + shapeStr(y.shape));
    auto m = host<double>(x), b = host<double>(y);
    double d;
    if (!gauss(m, b, n, y.shape.size() == 2 ? y.shape[1] : 1, d)) rtError(c, "답이 하나로 정해지지 않는 행렬입니다");
    a[0] = box(fromHost(floating(x), b, y.shape));
}

// joining, sorting
Arr joined(Ctx* c, Vec* v, int64_t axis, bool fresh) {
    if (!v || !v->len) rtError(c, "합칠 배열이 없습니다");
    std::vector<Arr> xs;
    for (int64_t i = 0; i < v->len; i++) xs.push_back(stored(arr(c, v->data[i])));
    DT t = xs[0].t;
    for (auto& x : xs) { Arr y; y.t = t; t = common(y, x); }
    if (fresh) {
        int64_t nd = (int64_t)xs[0].shape.size() + 1, k = axis < 0 ? axis + nd : axis;
        if (k < 0 || k >= nd || nd > MAXD) rtError(c, "stack: 축 " + std::to_string(axis) + "을(를) 쓸 수 없습니다");
        for (auto& x : xs) { if (x.shape != xs[0].shape && &x != &xs[0]) rtError(c, "stack: 모양이 모두 같아야 합니다"); }
        for (auto& x : xs) { auto s = x.shape; s.insert(s.begin() + k, 1); x = reshaped(c, x, s); }
        axis = k;
    }
    int k = axisOf(c, xs[0], axis);
    auto shape = xs[0].shape;
    shape[k] = 0;
    for (auto& x : xs) {
        auto s = x.shape;
        if (s.size() == shape.size()) { shape[k] += s[k]; s[k] = shape[k]; }
        if (s != shape) rtError(c, "합칠 수 없는 모양입니다: " + shapeStr(xs[0].shape) + "와(과) " + shapeStr(x.shape));
    }
    Arr r = make(t, shape);
    Grid g = dense(shape);
    for (auto& x : xs) { Arr y = cast(x, t); stridedCopy(dtSize(t), r.buf->p, g, y.buf->p, dense(x.shape), x.shape); g.off += x.shape[k] * g.st[k]; }
    return r;
}
ND("concatenate") { a[0] = box(joined(c, (Vec*)a[0].p, a[1].i, false)); }
ND("stack") { a[0] = box(joined(c, (Vec*)a[0].p, a[1].i, true)); }
// Each row along the last axis, on the host
template <class F> Arr byRow(const Arr& a0, DT t, F f) {
    Arr a = stored(a0), r;
    int64_t len = a.shape.empty() ? 1 : a.shape.back();
    withT(a.t, [&](auto z) {
        using T = decltype(z);
        std::unique_ptr<T[]> h(new T[a.n + 1]);
        ex::toHost(h.get(), a.buf->p, sizeof(T) * a.n);
        withT(t, [&](auto y) {
            using O = decltype(y);
            std::unique_ptr<O[]> o(new O[a.n + 1]);
            for (int64_t i = 0; len && i < a.n; i += len) f(h.get() + i, o.get() + i, len);
            r = make(t, a.shape);
            ex::toDev(r.buf->p, o.get(), sizeof(O) * a.n);
        });
    });
    return r;
}
auto before = [](auto x, auto y) { return x < y || (y != y && x == x); };  // NaN last
ND("sort") { Arr& x = A(0); a[0] = box(byRow(x, stored(x).t, [](auto* p, auto* o, int64_t n) { for (int64_t i = 0; i < n; i++) o[i] = p[i]; std::sort(o, o + n, before); })); }
ND("argsort") {
    a[0] = box(byRow(A(0), DT::I64, [](auto* p, auto* o, int64_t n) {
        std::vector<int64_t> ix((size_t)n);
        std::iota(ix.begin(), ix.end(), 0);
        std::stable_sort(ix.begin(), ix.end(), [&](int64_t i, int64_t j) { return before(p[i], p[j]); });
        for (int64_t i = 0; i < n; i++) o[i] = (std::remove_pointer_t<decltype(o)>)ix[i];
    }));
}
ND("cumsum") { Arr x = stored(A(0)); a[0] = box(byRow(x, isF(x.t) ? x.t : DT::I64, [](auto* p, auto* o, int64_t n) { std::remove_pointer_t<decltype(o)> s = 0; for (int64_t i = 0; i < n; i++) o[i] = s = s + p[i]; })); }
ND("unique") {
    Arr x = stored(A(0));
    withT(x.t, [&](auto z) {
        using T = decltype(z);
        std::unique_ptr<T[]> h(new T[x.n + 1]);
        ex::toHost(h.get(), x.buf->p, sizeof(T) * x.n);
        std::sort(h.get(), h.get() + x.n, before);
        std::vector<T> v(h.get(), std::unique(h.get(), h.get() + x.n));
        a[0] = box(fromHost(x.t, v, {(int64_t)v.size()}));
    });
}

// a[...]: array, count, four slots for each index
ND("__get") {
    Arr& x = A(0);
    Pick p = pick(c, x, a + 2, a[1].i);
    if (p.shape.empty()) {
        Arr r;
        withT(x.t, [&](auto z) { using T = decltype(z); T v; ex::toHost(&v, data<T>(x) + p.g.off, sizeof(T)); r = numT(v); });
        a[0] = box(r);
        return;
    }
    Arr r = make(x.t, p.shape);
    stridedCopy(dtSize(x.t), r.buf->p, dense(p.shape), x.buf->p, p.g, p.shape);
    a[0] = box(r);
}
ND("__put") {  // array, value, count, ...
    Arr& x = A(0);
    Pick p = pick(c, x, a + 3, a[2].i);
    Arr v = A(1);
    Arr target; target.shape = p.shape;
    if (joint(c, v, target) != p.shape) rtError(c, "모양 " + shapeStr(v.shape) + "을(를) " + shapeStr(p.shape) + "에 넣을 수 없습니다");
    own(x);
    if (p.shape.empty()) {
        v = one(v);
        withT(x.t, [&](auto z) { using T = decltype(z); T y = val<T>(v); ex::toDev(data<T>(x) + p.g.off, &y, sizeof(T)); });
        return;
    }
    v = stretch(cast(v, x.t), p.shape);
    stridedCopy(dtSize(x.t), x.buf->p, p.g, v.buf->p, dense(p.shape), p.shape);
}
ND("__take") {
    Arr x = stored(A(0));
    Where w = places(c, x, A(1));
    Arr r = make(x.t, w.shape), at = upload<int64_t>(DT::I64, w.at, {(int64_t)w.at.size()});
    withT(x.t, [&](auto z) { using T = decltype(z); const T* s = data<T>(x); T* d = data<T>(r); const int64_t* ix = data<int64_t>(at); int64_t row = w.row; ex::par(r.n, [=](int64_t i) { d[i] = s[ix[i / row] * row + i % row]; }); });
    a[0] = box(w.shape.empty() ? one(r) : r);
}
ND("__puta") {  // array, index array, value
    Arr& x = A(0);
    Where w = places(c, x, A(1));
    Arr v = A(2);
    Arr target; target.shape = w.shape;
    if (joint(c, v, target) != w.shape) rtError(c, "모양 " + shapeStr(v.shape) + "을(를) " + shapeStr(w.shape) + "에 넣을 수 없습니다");
    own(x);
    int64_t n = count(w.shape);
    if (!n) return;
    v = stretch(cast(v, x.t), w.shape);
    Arr at = upload<int64_t>(DT::I64, w.at, {(int64_t)w.at.size()});
    withT(x.t, [&](auto z) { using T = decltype(z); T* d = data<T>(x); const T* s = data<T>(v); const int64_t* ix = data<int64_t>(at); int64_t row = w.row; ex::par(n, [=](int64_t i) { d[ix[i / row] * row + i % row] = s[i]; }); });
}
#undef A
}  // namespace
