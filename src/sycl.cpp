// sycl module: the arrays of nd.h on a GPU, through SYCL. Built with a SYCL compiler, as a plugin.
#include <sycl/sycl.hpp>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include "runtime.h"

namespace nm = sycl;
namespace ex {
constexpr bool rows = false;  // one element per work item
inline std::string wantedDevice;
inline sycl::queue* made = nullptr;
inline std::string nameOf(const sycl::device& d) { return d.get_info<sycl::info::device::name>(); }
// The GPUs first. One GPU can appear once for each driver that runs it; the first is taken.
inline std::vector<sycl::device> devices() {
    std::vector<sycl::device> r;
    auto add = [&](sycl::info::device_type t) {
        for (auto& d : sycl::device::get_devices(t)) {
            bool seen = false;
            for (auto& x : r) seen |= nameOf(x) == nameOf(d) && x.get_backend() != d.get_backend();
            if (!seen) r.push_back(d);
        }
    };
    add(sycl::info::device_type::gpu);
    add(sycl::info::device_type::accelerator);
    add(sycl::info::device_type::cpu);
    return r;
}
inline bool matches(const sycl::device& d, const std::string& s) { return s == "gpu" ? d.is_gpu() : s == "cpu" ? d.is_cpu() : nameOf(d).find(s) != std::string::npos; }
// In order: a loop starts after the ones before it, so memory can be used again without waiting.
inline sycl::queue& q() {
    if (!made) {
        auto ds = devices();
        if (ds.empty()) throw sycl::exception(sycl::make_error_code(sycl::errc::runtime), "SYCL로 쓸 수 있는 장치가 없습니다. GPU 드라이버를 설치하세요");
        sycl::device d = ds[0];
        for (auto& x : ds) if (!wantedDevice.empty() && matches(x, wantedDevice)) { d = x; break; }
        made = new sycl::queue(d, [](sycl::exception_list l) { for (auto& e : l) std::rethrow_exception(e); }, sycl::property::queue::in_order());
    }
    return *made;
}
inline bool fp64() { return q().get_device().has(sycl::aspect::fp64); }

inline std::multimap<size_t, void*> spare;
inline size_t spareBytes = 0;
inline void trim() {
    q().wait();
    for (auto& [n, p] : spare) sycl::free(p, q());
    spare.clear(); spareBytes = 0;
}
inline size_t whole(size_t n) { return (n + 255) / 256 * 256; }
inline void* alloc(size_t n) {
    n = whole(n);
    if (auto it = spare.find(n); it != spare.end()) { void* p = it->second; spare.erase(it); spareBytes -= n; return p; }
    void* p = sycl::malloc_device(n, q());
    if (!p) { trim(); p = sycl::malloc_device(n, q()); }
    if (!p) throw sycl::exception(sycl::make_error_code(sycl::errc::memory_allocation), "장치의 메모리가 부족합니다 (" + std::to_string(n >> 20) + "MB)");
    return p;
}
inline void release(void* p, size_t n) {
    n = whole(n);
    spare.emplace(n, p); spareBytes += n;
}
inline void toHost(void* d, const void* s, size_t n) { if (n) q().memcpy(d, s, n).wait_and_throw(); }
inline void toDev(void* d, const void* s, size_t n) { if (n) q().memcpy(d, s, n).wait_and_throw(); }
template <class F> void par(int64_t n, F f, int64_t = 1) {
    if (n > 0) q().parallel_for(sycl::range<1>((size_t)n), [=](sycl::item<1> i) { f((int64_t)i.get_linear_id()); });
}
template <class T, class F, class O> T reduce(int64_t n, T id, F f, O op) {
    if (n <= 0) return id;
    T* r = (T*)alloc(sizeof(T));
    q().parallel_for(sycl::range<1>((size_t)n), sycl::reduction(r, id, op, sycl::property::reduction::initialize_to_identity()),
        [=](sycl::item<1> i, auto& acc) { acc.combine(f((int64_t)i.get_linear_id())); });
    T v;
    toHost(&v, r, sizeof(T));
    release(r, sizeof(T));
    return v;
}
// On the thread's own stack: drivers need more than a goroutine has.
template <class F> void enter(Ctx* c, F f) {
    std::optional<std::string> bad;
    onMainStack([&] {
        try {
            f();
            if (spareBytes > (512u << 20)) trim();
        } catch (sycl::exception& e) { bad = e.what(); }
    });
    if (bad) rtError(c, "sycl: " + *bad);
}
}  // namespace ex

#define ND_MOD "sycl"
#include "nd.h"

namespace {
ND("devices") { Vec* v = mkVec(vecOf(K::String), 0); for (auto& d : ex::devices()) vecPush(v, SP(mkStr(ex::nameOf(d)))); a[0] = SP(v); }
ND("device") { a[0] = SP(mkStr(ex::nameOf(ex::q().get_device()))); }
ND("use") {
    std::string s = toStd(a[0]), all;
    for (auto& d : ex::devices()) {
        if (!ex::matches(d, s)) { all += (all.empty() ? "" : ", ") + ex::nameOf(d); continue; }
        if (ex::made && ex::made->get_device() == d) return;
        GC_gcollect(); GC_invoke_finalizers();
        if (live) rtError(c, "sycl.use는 배열을 만들기 전에 부르세요");
        if (ex::made) { ex::trim(); delete ex::made; ex::made = nullptr; }
        ex::wantedDevice = s;
        return;
    }
    rtError(c, "'" + s + "'에 맞는 장치가 없습니다. 있는 장치: " + all);
}
ND("sync") { ex::q().wait_and_throw(); }
// Between the numddak and the sycl module
ND("__fromnp") {
    Arr& x = arr(c, a[0]);
    if (!x.buf) { Arr y = x; a[0] = box(y); return; }
    DT t = x.t == DT::F64 ? defF() : x.t;
    Arr r = make(x.t == t ? t : DT::F32, x.shape);
    if (x.t == t) ex::toDev(r.buf->p, x.buf->p, x.n * dtSize(t));
    else { std::vector<float> h((double*)x.buf->p, (double*)x.buf->p + x.n); ex::toDev(r.buf->p, h.data(), 4 * h.size()); }
    a[0] = box(r);
}
ND("__tonp", "Array.get") {
    Arr& x = arr(c, a[0]);
    Arr r = x;
    if (x.buf) {
        size_t n = std::max<size_t>(1, x.n * dtSize(x.t));
        r.buf = std::shared_ptr<NdBuf>(new NdBuf{malloc(n), n, [](void* p, size_t) { free(p); }});
        ex::toHost(r.buf->p, x.buf->p, x.n * dtSize(x.t));
    }
    a[0] = box(r);
}
}  // namespace
