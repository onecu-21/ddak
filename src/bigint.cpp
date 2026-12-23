// bigint: integers of any size, on top of GMP. Values never change once made, so copies share them; zero is nullptr.
#include "runtime.h"
#include <cstdlib>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <gmp.h>

namespace {
struct Big { int64_t size; mp_limb_t d[1]; };  // size is negative for negative numbers, as in mpz_t

struct View {  // reads a Slot as an mpz_t without copying
    mpz_t z;
    View(Slot s) { auto* b = (Big*)s.p; static const mp_limb_t zero = 0; mpz_roinit_n(z, b ? b->d : &zero, b ? b->size : 0); }
    operator mpz_srcptr() const { return z; }
};
struct Tmp {  // room for one result, kept between calls: at most one may be alive at a time
    static thread_local mpz_t t;
    mpz_ptr z = t;
    Tmp() { if (!t->_mp_d) mpz_init(t); }
    ~Tmp() { if (t->_mp_alloc > 1 << 14) { mpz_clear(t); t->_mp_d = nullptr; } }
    Tmp(const Tmp&) = delete;
    operator mpz_ptr() { return z; }
};
thread_local mpz_t Tmp::t;
Slot pack(mpz_srcptr z) {
    size_t n = mpz_size(z);
    if (!n) return SI(0);
    auto* b = (Big*)GC_MALLOC_ATOMIC(sizeof(int64_t) + n * sizeof(mp_limb_t));
    b->size = mpz_sgn(z) < 0 ? -(int64_t)n : (int64_t)n;
    std::memcpy(b->d, mpz_limbs_read(z), n * sizeof(mp_limb_t));
    return SP(b);
}
// GMP aborts the whole program when a number does not fit in memory, so refuse those early.
void room(Ctx* c, double bits) { if (bits > 4e9) rtError(c, "bigint가 너무 커집니다 (약 12억 자리까지)"); }
double bitsOf(Slot s) { return s.p ? (double)mpz_sizeinbase(View(s), 2) : 0; }
}

Slot bigFrom(int64_t v, bool uns) {
    if (!v) return SI(0);
    bool neg = !uns && v < 0;
    auto* b = (Big*)GC_MALLOC_ATOMIC(sizeof(Big));
    b->size = neg ? -1 : 1;
    b->d[0] = neg ? 0 - (uint64_t)v : (uint64_t)v;
    return SP(b);
}
bool bigParse(const std::string& s, Slot* out) {
    size_t p = 0, e = s.size();
    while (p < e && isspace((unsigned char)s[p])) p++;
    while (e > p && isspace((unsigned char)s[e - 1])) e--;
    std::string t = s.substr(p, e - p);
    bool neg = !t.empty() && t[0] == '-';
    if (!t.empty() && (t[0] == '-' || t[0] == '+')) t.erase(0, 1);
    int base = 10;
    if (t.size() > 2 && t[0] == '0' && (tolower(t[1]) == 'x' || tolower(t[1]) == 'b')) { base = tolower(t[1]) == 'x' ? 16 : 2; t.erase(0, 2); }
    if (t.empty()) return false;
    for (unsigned char c : t) if (base == 16 ? !isxdigit(c) : base == 2 ? c != '0' && c != '1' : !isdigit(c)) return false;
    Tmp z;
    mpz_set_str(z, t.c_str(), base);
    if (neg) mpz_neg(z, z);
    *out = pack(z);
    return true;
}
std::string bigStr(Slot s, int base) {
    View z(s);
    std::string o(mpz_sizeinbase(z, base) + 2, 0);
    mpz_get_str(o.data(), base, z);
    o.resize(strlen(o.c_str()));
    return o;
}
int bigCmp(Slot a, Slot b) { int r = mpz_cmp(View(a), View(b)); return r < 0 ? -1 : r > 0; }
size_t bigHash(Slot s) {
    auto* b = (Big*)s.p;
    return b ? std::hash<std::string_view>()({(char*)b->d, (size_t)std::abs(b->size) * sizeof(mp_limb_t)}) ^ (size_t)(b->size < 0) : 0;
}
double bigToD(Slot s) {  // to the nearest double, like the conversions from int
    View z(s);
    size_t n = mpz_sizeinbase(z, 2);
    if (n <= 64) { double d = (double)mpz_getlimbn(z, 0); return mpz_sgn(z.z) < 0 ? -d : d; }
    if (n > 1024) return mpz_sgn(z.z) < 0 ? -HUGE_VAL : HUGE_VAL;
    // Keep 64 bits and fold the rest into the lowest one, so that a single rounding happens.
    Tmp t;  // z is only a view
    mpz_tdiv_q_2exp(t, z, n - 64);
    uint64_t top = mpz_getlimbn(t, 0);
    if (mpz_scan1(z, 0) < n - 64) top |= 1;
    double d = std::ldexp((double)top, (int)(n - 64));
    return mpz_sgn(z.z) < 0 ? -d : d;
}
Slot bigAdd(Slot a, Slot b) { Tmp r; mpz_add(r, View(a), View(b)); return pack(r); }
bool bigFromD(double d, Slot* out) {
    if (!std::isfinite(d)) return false;
    Tmp r;
    mpz_set_d(r, d);
    *out = pack(r);
    return true;
}
bool bigToI(Slot s, Type* t, int64_t* out) {
    auto* b = (Big*)s.p;
    if (!b) { *out = 0; return true; }
    if (std::abs(b->size) > 1) return false;
    uint64_t m = b->d[0];
    if (t->k == K::ULong) { *out = (int64_t)m; return b->size > 0; }
    if (m > (uint64_t)INT64_MAX + (b->size < 0)) return false;
    *out = b->size < 0 ? (int64_t)(0 - m) : (int64_t)m;
    return wrapInt(*out, t->wrap()) == *out;
}

NATIVE("big.from") { a[0] = bigFrom(a[0].i, false); }
NATIVE("big.fromu") { a[0] = bigFrom(a[0].i, true); }
NATIVE("big.fromd") { if (double d = a[0].d; !bigFromD(d, a)) rtError(c, display(c->prog->types[a[1].i], a[0]) + "은(는) bigint로 바꿀 수 없습니다"); }
NATIVE("big.parse") {
    std::string s = toStd(a[0]);
    if (!bigParse(s, a)) rtError(c, "bigint: \"" + (s.size() > 60 ? s.substr(0, 60) + "..." : s) + "\"는 정수로 바꿀 수 없습니다");
}
NATIVE("big.toi") {
    Type* t = c->prog->types[a[1].i];
    int64_t v;
    if (!bigToI(a[0], t, &v)) {
        std::string s = bitsOf(a[0]) > 300 ? "bigint 값" : bigStr(a[0]);
        rtError(c, s + "은(는) " + t->str() + " 범위를 벗어났습니다");
    }
    a[0].i = v;
}
NATIVE("big.tod") { a[0].d = bigToD(a[0]); }
NATIVE("big.bool") { a[0].i = a[0].p != nullptr; }
NATIVE("big.cmp") { a[0].i = bigCmp(a[0], a[1]); }

NATIVE("big.add") { a[0] = bigAdd(a[0], a[1]); }
NATIVE("big.sub") { Tmp r; mpz_sub(r, View(a[0]), View(a[1])); a[0] = pack(r); }
NATIVE("big.mul") { room(c, bitsOf(a[0]) + bitsOf(a[1])); Tmp r; mpz_mul(r, View(a[0]), View(a[1])); a[0] = pack(r); }
NATIVE("big.div") { if (!a[1].p) rtError(c, "0으로 나눌 수 없습니다"); Tmp r; mpz_tdiv_q(r, View(a[0]), View(a[1])); a[0] = pack(r); }
NATIVE("big.mod") { if (!a[1].p) rtError(c, "0으로 나눈 나머지를 구할 수 없습니다"); Tmp r; mpz_tdiv_r(r, View(a[0]), View(a[1])); a[0] = pack(r); }
NATIVE("big.and") { Tmp r; mpz_and(r, View(a[0]), View(a[1])); a[0] = pack(r); }
NATIVE("big.or") { Tmp r; mpz_ior(r, View(a[0]), View(a[1])); a[0] = pack(r); }
NATIVE("big.xor") { Tmp r; mpz_xor(r, View(a[0]), View(a[1])); a[0] = pack(r); }
static uint64_t shiftBy(Ctx* c, Slot n) { if (n.i < 0) rtError(c, "bigint는 음수만큼 시프트할 수 없습니다"); return (uint64_t)n.i; }
NATIVE("big.shl") { uint64_t n = shiftBy(c, a[1]); if (!a[0].p) return; room(c, bitsOf(a[0]) + (double)n); Tmp r; mpz_mul_2exp(r, View(a[0]), n); a[0] = pack(r); }
NATIVE("big.shr") { uint64_t n = std::min<uint64_t>(shiftBy(c, a[1]), UINT32_MAX); Tmp r; mpz_fdiv_q_2exp(r, View(a[0]), n); a[0] = pack(r); }
NATIVE("big.neg") { Tmp r; mpz_neg(r, View(a[0])); a[0] = pack(r); }
NATIVE("big.not") { Tmp r; mpz_com(r, View(a[0])); a[0] = pack(r); }
NATIVE("big.abs") { Tmp r; mpz_abs(r, View(a[0])); a[0] = pack(r); }
NATIVE("big.gcd") { Tmp r; mpz_gcd(r, View(a[0]), View(a[1])); a[0] = pack(r); }
NATIVE("big.lcm") { room(c, bitsOf(a[0]) + bitsOf(a[1])); Tmp r; mpz_lcm(r, View(a[0]), View(a[1])); a[0] = pack(r); }
NATIVE("big.sqrt") { if (a[0].p && ((Big*)a[0].p)->size < 0) rtError(c, "음수의 sqrt는 구할 수 없습니다"); Tmp r; mpz_sqrt(r, View(a[0])); a[0] = pack(r); }
NATIVE("big.pow") {
    if (a[1].i < 0) rtError(c, "bigint의 pow에는 음수 지수를 쓸 수 없습니다");
    auto* b = (Big*)a[0].p;
    bool unit = !b || (std::abs(b->size) == 1 && b->d[0] == 1);
    if (!unit) room(c, bitsOf(a[0]) * (double)a[1].i);
    Tmp r;
    mpz_pow_ui(r, View(a[0]), a[1].i > INT32_MAX && unit ? (unsigned long)(2 + (a[1].i & 1)) : (unsigned long)a[1].i);  // unsigned long has 32 bits on Windows
    a[0] = pack(r);
}
NATIVE("big.powmod") {
    if (!a[2].p) rtError(c, "0으로 나눈 나머지를 구할 수 없습니다");
    Tmp r;
    View e(a[1]), m(a[2]);
    if (mpz_sgn(e.z) < 0 && !mpz_invert(r, View(a[0]), m)) rtError(c, "pow: 역원이 없어서 음수 지수를 쓸 수 없습니다");
    mpz_powm(r, View(a[0]), e, m);
    a[0] = pack(r);
}

// ---------- the math module: whole numbers ----------
NATIVE("math::isqrt__2") { if (a[0].p && ((Big*)a[0].p)->size < 0) rtError(c, "음수의 isqrt는 구할 수 없습니다"); Tmp r; mpz_sqrt(r, View(a[0])); a[0] = pack(r); }
NATIVE("math::factorial") {
    int64_t n = a[0].i;
    if (n < 0) rtError(c, "음수의 factorial은 구할 수 없습니다");
    room(c, (double)n * std::log2((double)n / M_E + 1));
    Tmp r;
    mpz_fac_ui(r, (unsigned long)n);
    a[0] = pack(r);
}
static void choose(Ctx* c, Slot* a, bool ordered) {
    int64_t n = a[0].i, k = a[1].i;
    if (n < 0 || k < 0) rtError(c, std::string(ordered ? "perm" : "comb") + "에는 음수를 쓸 수 없습니다");
    if (k > n) { a[0] = SI(0); return; }
    if (!ordered) k = std::min(k, n - k);
    room(c, (double)k * std::log2((double)n + 1));
    Tmp r;
    mpz_bin_ui(r, View(bigFrom(n, false)), (unsigned long)k);
    if (ordered) {
        mpz_t f;
        mpz_init(f);
        mpz_fac_ui(f, (unsigned long)k);
        mpz_mul(r, r, f);
        mpz_clear(f);
    }
    a[0] = pack(r);
}
NATIVE("math::comb") { choose(c, a, false); }
NATIVE("math::perm") { choose(c, a, true); }
NATIVE("math::is_prime") { auto* b = (Big*)a[0].p; a[0].i = b && b->size > 0 && mpz_probab_prime_p(View(a[0]), 30) != 0; }
