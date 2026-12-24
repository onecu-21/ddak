// numddak module: arrays on the CPU, with a few threads for the big ones.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>
#include "runtime.h"

namespace nm = std;
namespace ex {
constexpr bool rows = true;  // loops over whole rows are better than over single elements
inline bool fp64() { return true; }
inline void* alloc(size_t n) { void* p = malloc(n); if (!p) { fprintf(stderr, "메모리가 부족합니다\n"); _Exit(1); } return p; }
inline void release(void* p, size_t) { free(p); }
inline void toHost(void* d, const void* s, size_t n) { memcpy(d, s, n); }
inline void toDev(void* d, const void* s, size_t n) { memcpy(d, s, n); }
template <class F> void enter(Ctx*, F f) { f(); }

// Threads that wait for the parts of one loop at a time. They never touch collected memory.
class Pool {
    std::mutex m;
    std::condition_variable wake, done;
    const std::function<void(int64_t)>* job = nullptr;
    int64_t parts = 0, left = 0;
    std::atomic<int64_t> next{0};
    uint64_t round = 0;
    int busy = 0;
    void work() {
        uint64_t seen = 0;
        std::unique_lock<std::mutex> l(m);
        while (true) {
            wake.wait(l, [&] { return round != seen; });
            seen = round;
            if (!job) continue;
            auto* f = job;
            int64_t n = parts;
            busy++;
            l.unlock();
            for (int64_t i; (i = next++) < n;) (*f)(i);
            l.lock();
            if (!--busy) done.notify_one();
        }
    }
public:
    int threads;
    Pool() : threads((int)std::clamp(std::thread::hardware_concurrency(), 1u, 64u)) { for (int i = 1; i < threads; i++) std::thread([this] { work(); }).detach(); }
    void run(int64_t n, const std::function<void(int64_t)>& f) {
        { std::lock_guard<std::mutex> l(m); job = &f; parts = n; next = 0; round++; }
        wake.notify_all();
        for (int64_t i; (i = next++) < n;) f(i);
        std::unique_lock<std::mutex> l(m);
        done.wait(l, [&] { return !busy; });
        job = nullptr;
    }
};
inline Pool& pool() { static Pool* p = new Pool; return *p; }
constexpr int64_t CHUNK = 1 << 16;  // simple operations worth handing to a thread

template <class F> void par(int64_t n, F f, int64_t cost = 1) {
    int64_t per = std::max<int64_t>(1, CHUNK / std::max<int64_t>(cost, 1)), parts = (n + per - 1) / per;
    if (parts < 3) { for (int64_t i = 0; i < n; i++) f(i); return; }
    int64_t most = 8 * pool().threads;
    if (parts > most) { parts = most; per = (n + parts - 1) / parts; }
    pool().run(parts, [&](int64_t k) { F g = f; for (int64_t i = k * per, e = std::min(n, i + per); i < e; i++) g(i); });
}
template <class T, class F, class O> T reduce(int64_t n, T id, F f, O op) {
    // The parts are the same on every machine, and so is the rounding.
    auto part = [&](int64_t k) { T r = id; for (int64_t i = k * CHUNK, e = std::min(n, i + CHUNK); i < e; i++) r = op(r, f(i)); return r; };
    int64_t parts = (n + CHUNK - 1) / CHUNK;
    T r = id;
    if (parts < 3) { for (int64_t k = 0; k < parts; k++) r = op(r, part(k)); return r; }
    struct Cell { T v; };  // vector<bool> would share bytes between threads
    std::vector<Cell> v((size_t)parts, Cell{id});
    pool().run(parts, [&](int64_t k) { v[k].v = part(k); });
    for (auto& x : v) r = op(r, x.v);
    return r;
}
}  // namespace ex

#define ND_MOD "numddak"
#include "nd.h"
NATIVE("numddak::Array.get") {}  // the array itself; in the sycl module this copies from the GPU
