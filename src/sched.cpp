// Single OS thread, stackful goroutines (ucontext), channels, select, wait_group, mutex.
#include "runtime.h"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <deque>
#include <exception>
#include <poll.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <utility>
#include <gc/gc_mark.h>
#include <unistd.h>

struct Goroutine {
    ucontext_t uc;          // allocated uncollectable, so saved registers are scanned by the GC
    char* stack = nullptr;
    size_t stackSize = 0;
    char* sp = nullptr;     // valid while suspended
    Ctx ctx{};
    Function* fn = nullptr;
    Slot clo{};
    Slot* regs = nullptr;
    int nargs = 0;
    void (*mainFn)(Ctx*) = nullptr;
    void (*natFn)(Ctx*, void*) = nullptr;
    bool done = false;
    // channel wait state
    Slot val{};
    int which = -1;
    bool ok = false;
    int64_t ticket = 0;
    Goroutine *prev = nullptr, *next = nullptr;
};

namespace {
template <class T> using GcDeque = std::deque<T, traceable_allocator<T>>;
template <class T> using GcVector = std::vector<T, traceable_allocator<T>>;

GcDeque<Goroutine*> runq;
Goroutine* cur = nullptr;
Goroutine* all = nullptr;
ucontext_t schedUc;
char* schedSp = nullptr;
void* gcHandle = nullptr;
GC_stack_base schedBase;
struct Timer { double at; Goroutine* g; };
std::vector<Timer> timers;
struct FdWait { int fd; short ev; Goroutine* g; };
std::vector<FdWait> fdWaits;
std::vector<char*> freeStacks;
constexpr size_t kStack = 2u << 20, kMainStack = 512u << 20;

double nowMs() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

GC_push_other_roots_proc oldPush = nullptr;
void pushStacks() {
    if (oldPush) oldPush();
    for (Goroutine* g = all; g; g = g->next)
        if (g != cur && g->sp) GC_push_all_eager(g->sp, g->stack + g->stackSize);
    if (cur && schedSp) GC_push_all_eager(schedSp, (char*)schedBase.mem_base);
}

__attribute__((noinline)) void toSched() {
    char marker;
    Goroutine* g = cur;
    g->sp = &marker - 512;
    cur = nullptr;
    GC_set_stackbottom(gcHandle, &schedBase);
    swapcontext(&g->uc, &schedUc);
}

int64_t ticketCounter = 0;
GcVector<Goroutine*> freeGs;

// Returns true when the goroutine finished.
__attribute__((noinline)) bool runG(Goroutine* g) {
    char marker;
    schedSp = &marker - 512;
    GC_stack_base sb;
    sb.mem_base = g->stack + g->stackSize;
    cur = g;
    GC_set_stackbottom(gcHandle, &sb);
    swapcontext(&schedUc, &g->uc);
    cur = nullptr;
    if (!g->done) return false;
    {
        if (g->prev) g->prev->next = g->next; else all = g->next;
        if (g->next) g->next->prev = g->prev;
        if (g->stackSize == kStack && freeStacks.size() < 256) {
            madvise(g->stack, kStack - 65536, MADV_DONTNEED);
            freeStacks.push_back(g->stack);
        } else munmap(g->stack - 4096, g->stackSize + 4096);
        g->ticket = ++ticketCounter;  // invalidates leftover select waiters
        freeGs.push_back(g);
    }
    return true;
}

void entry() {
    Goroutine* g = cur;
    if (g->mainFn) g->mainFn(&g->ctx);
    else if (g->natFn) g->natFn(&g->ctx, g->clo.p);
    else ddakCall(&g->ctx, g->fn, g->regs);
    g = cur;
    g->done = true;
    toSched();
}

Goroutine* newG(size_t stackSize, int64_t nslots) {
    void* mem;
    if (freeGs.empty()) mem = GC_MALLOC_UNCOLLECTABLE(sizeof(Goroutine));
    else { mem = freeGs.back(); freeGs.pop_back(); }
    auto* g = new (mem) Goroutine();
    g->ticket = ++ticketCounter;
    g->regs = (Slot*)GC_MALLOC(nslots * sizeof(Slot));
    if (stackSize == kStack && !freeStacks.empty()) { g->stack = freeStacks.back(); freeStacks.pop_back(); }
    else {
        void* m = mmap(nullptr, stackSize + 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (m == MAP_FAILED) { fprintf(stderr, "goroutine 스택을 만들 수 없습니다: %s\n", strerror(errno)); _exit(1); }
        mprotect(m, 4096, PROT_NONE);
        g->stack = (char*)m + 4096;
    }
    g->stackSize = stackSize;
    g->ctx.prog = gProg;
    g->ctx.globals = gProg->globals;
    g->ctx.regsEnd = g->regs + nslots;
    g->ctx.stackLimit = g->stack + std::min<size_t>(stackSize / 4, 1u << 20);
    getcontext(&g->uc);
    g->uc.uc_stack.ss_sp = g->stack;
    g->uc.uc_stack.ss_size = stackSize;
    g->uc.uc_link = nullptr;
    makecontext(&g->uc, entry, 0);
    g->next = all;
    if (all) all->prev = g;
    all = g;
    return g;
}

void pollIO(int timeout) {
    std::vector<pollfd> p;
    for (auto& f : fdWaits) p.push_back({f.fd, f.ev, 0});
    if (gCurlPoll) gCurlPoll(p.data(), (int)p.size(), timeout);
    else if (!p.empty() || timeout > 0) poll(p.data(), p.size(), timeout);
    size_t j = 0;
    for (size_t i = 0; i < p.size(); i++) {
        if (p[i].revents) runq.push_back(fdWaits[i].g);
        else fdWaits[j++] = fdWaits[i];
    }
    fdWaits.erase(fdWaits.begin() + j, fdWaits.begin() + p.size());
    if (timers.empty()) return;
    double now = nowMs();
    std::vector<Timer> due;
    for (size_t i = 0; i < timers.size();) {
        if (timers[i].at <= now) { due.push_back(timers[i]); timers.erase(timers.begin() + i); }
        else i++;
    }
    std::stable_sort(due.begin(), due.end(), [](auto& a, auto& b) { return a.at < b.at; });
    for (auto& t : due) runq.push_back(t.g);
}
}  // namespace

int (*gCurlPoll)(pollfd*, int, int) = nullptr;

Goroutine* currentG() { return cur; }
void ready(Goroutine* g) { runq.push_back(g); }
void park() { toSched(); }
static const std::function<void()>* mainReq = nullptr;
static Goroutine* mainReqG = nullptr;
void onMainStack(const std::function<void()>& f) {
    std::exception_ptr err;  // exceptions cannot unwind from one stack into another
    std::function<void()> g = [&] { try { f(); } catch (...) { err = std::current_exception(); } };
    mainReq = &g;
    mainReqG = cur;
    toSched();
    if (err) std::rethrow_exception(err);
}
void yieldNow() { runq.push_back(cur); toSched(); }
void sleepMs(double ms) { timers.push_back({nowMs() + ms, cur}); toSched(); }
void waitFd(int fd, bool write) { fdWaits.push_back({fd, (short)(write ? POLLOUT : POLLIN), cur}); toSched(); }

void schedRunMain(void (*f)(Ctx*)) {
    gcHandle = GC_get_my_stackbottom(&schedBase);
    oldPush = GC_get_push_other_roots();
    GC_set_push_other_roots(pushStacks);
    Goroutine* m = newG(kMainStack, 1 << 16);
    m->mainFn = f;
    runq.push_back(m);
    while (true) {
        for (size_t n = runq.size(); n--;) {
            Goroutine* g = runq.front();
            runq.pop_front();
            if (runG(g) && g == m) return;
            while (mainReq) {
                auto* f = std::exchange(mainReq, nullptr);
                (*f)();
                runG(mainReqG);
                if (mainReqG == m && mainReqG->done) return;
            }
        }
        if (!runq.empty()) {
            if (gCurlPoll || !fdWaits.empty() || !timers.empty()) pollIO(0);
            continue;
        }
        rtFlush();
        if (timers.empty() && fdWaits.empty() && !gCurlPoll) {
            m->ctx.catching = false;
            rtError(&m->ctx, "모든 goroutine이 서로 기다리며 멈췄습니다 (deadlock)");
        }
        int timeout = -1;
        if (!timers.empty()) {
            double at = timers[0].at;
            for (auto& t : timers) at = std::min(at, t.at);
            timeout = std::max(0, (int)(at - nowMs() + 0.999));
        }
        pollIO(timeout < 0 && gCurlPoll ? 1000 : timeout);
    }
}

void spawn(Ctx*, Function* f, const std::vector<Slot>& args, Slot clo) {
    Goroutine* g = newG(kStack, std::max<int64_t>(256, f->nregs + 160));
    g->fn = f;
    g->clo = clo;
    size_t n = 0;
    for (auto& a : args) g->regs[n++] = a;
    if (clo.p) for (int64_t i = 0; i < ((Closure*)clo.p)->ncap; i++) g->regs[n++] = ((Closure*)clo.p)->caps[i];
    runq.push_back(g);
}

void spawnNative(void (*f)(Ctx*, void*), void* data) {
    Goroutine* g = newG(kStack, 256);
    g->natFn = f;
    g->clo.p = data;
    runq.push_back(g);
}
Ctx* currentCtx() { return &cur->ctx; }

// ---------- channels ----------
struct Waiter { Goroutine* g; int64_t ticket; int idx; Slot val; };
struct Chan {
    Type* t;
    int64_t cap;
    bool closed = false;
    std::deque<Slot, gc_allocator<Slot>> buf;
    std::deque<Waiter, gc_allocator<Waiter>> recvq, sendq;
};

Chan* mkChan(Type* t, int64_t cap) {
    auto* c = new (GC) Chan();
    c->t = t;
    c->cap = cap;
    return c;
}
Type* chanType(Chan* c) { return c->t; }
int64_t chanLen(Chan* c) { return (int64_t)c->buf.size(); }

// A waiter is stale once its goroutine woke up through another select case.
static bool popWaiter(std::deque<Waiter, gc_allocator<Waiter>>& q, Waiter* out) {
    while (!q.empty()) {
        *out = q.front();
        q.pop_front();
        if (out->g->ticket == out->ticket) return true;
    }
    return false;
}
static void wake(const Waiter& w, Slot v, bool ok) {
    w.g->ticket = ++ticketCounter;
    w.g->which = w.idx;
    w.g->val = v;
    w.g->ok = ok;
    ready(w.g);
}
static bool trySend(Ctx* c, Chan* ch, Slot v) {
    if (ch->closed) rtError(c, "닫힌 channel에 보낼 수 없습니다");
    Waiter w;
    if (popWaiter(ch->recvq, &w)) { wake(w, v, true); return true; }
    if ((int64_t)ch->buf.size() < ch->cap) { ch->buf.push_back(v); return true; }
    return false;
}
static bool tryRecv(Chan* ch, Slot* out, bool* ok) {
    Waiter w;
    if (!ch->buf.empty()) {
        *out = ch->buf.front();
        ch->buf.pop_front();
        *ok = true;
        if (popWaiter(ch->sendq, &w)) { ch->buf.push_back(w.val); wake(w, w.val, true); }
        return true;
    }
    if (popWaiter(ch->sendq, &w)) { *out = w.val; *ok = true; wake(w, w.val, true); return true; }
    if (ch->closed) { *out = defaultVal(ch->t->elem); *ok = false; return true; }
    return false;
}
void chanSend(Ctx* c, Chan* ch, Slot v) {
    if (trySend(c, ch, v)) return;
    ch->sendq.push_back({cur, cur->ticket, 0, v});
    park();
    if (!cur->ok) rtError(c, "보내는 중에 channel이 닫혔습니다");
}
bool chanRecv(Ctx*, Chan* ch, Slot* out) {
    bool ok;
    if (tryRecv(ch, out, &ok)) return ok;
    ch->recvq.push_back({cur, cur->ticket, 0, {}});
    park();
    *out = cur->val;
    return cur->ok;
}
void chanClose(Ctx* c, Chan* ch) {
    if (ch->closed) rtError(c, "이미 닫힌 channel입니다");
    ch->closed = true;
    Waiter w;
    while (popWaiter(ch->recvq, &w)) wake(w, defaultVal(ch->t->elem), false);
    while (popWaiter(ch->sendq, &w)) wake(w, w.val, false);
}
int chanSelect(Ctx* c, Slot* chans, Slot* vals, int64_t n, int64_t sendMask, bool hasDefault, Slot* out) {
    static unsigned seed = 1;
    int64_t off = n ? (seed = seed * 1103515245u + 12345u) / 65536 % n : 0;
    for (int64_t k = 0; k < n; k++) {
        int64_t i = (k + off) % n;
        auto* ch = (Chan*)chans[i].p;
        bool ok;
        if (sendMask >> i & 1 ? trySend(c, ch, vals[i]) : tryRecv(ch, out, &ok)) return (int)i;
    }
    if (hasDefault) return (int)n;
    for (int64_t i = 0; i < n; i++) {
        auto* ch = (Chan*)chans[i].p;
        if (sendMask >> i & 1) ch->sendq.push_back({cur, cur->ticket, (int)i, vals[i]});
        else ch->recvq.push_back({cur, cur->ticket, (int)i, {}});
    }
    park();
    if ((sendMask >> cur->which & 1) && !cur->ok) rtError(c, "보내는 중에 channel이 닫혔습니다");
    *out = cur->val;
    return cur->which;
}

// ---------- wait_group / mutex ----------
using GQ = std::deque<Goroutine*, gc_allocator<Goroutine*>>;
struct WG { int64_t n = 0; GQ q; };
struct Mtx { bool locked = false; GQ q; };
void* mkWaitGroup() { return new (GC) WG(); }
void* mkMutex() { return new (GC) Mtx(); }

static void wgAdd(Ctx* c, WG* w, int64_t d) {
    w->n += d;
    if (w->n < 0) rtError(c, "wait_group의 done()이 add()보다 많습니다");
    if (w->n == 0) { for (auto* g : w->q) ready(g); w->q.clear(); }
}
NATIVE("wait_group.add") { wgAdd(c, (WG*)a[0].p, a[1].i); }
NATIVE("wait_group.done") { wgAdd(c, (WG*)a[0].p, -1); }
NATIVE("wait_group.wait") { auto* w = (WG*)a[0].p; if (w->n) { w->q.push_back(cur); park(); } }
NATIVE("mutex.lock") {
    auto* m = (Mtx*)a[0].p;
    if (!m->locked) m->locked = true;
    else { m->q.push_back(cur); park(); }
}
NATIVE("mutex.try_lock") { auto* m = (Mtx*)a[0].p; bool ok = !m->locked; m->locked = true; a[0] = SI(ok); }
NATIVE("mutex.unlock") {
    auto* m = (Mtx*)a[0].p;
    if (!m->locked) rtError(c, "잠기지 않은 mutex를 unlock했습니다");
    if (m->q.empty()) m->locked = false;
    else { auto* g = m->q.front(); m->q.pop_front(); ready(g); }
}
NATIVE("channel.close") { chanClose(c, (Chan*)a[0].p); }
NATIVE("channel.size") { a[0] = SI(chanLen((Chan*)a[0].p)); }
NATIVE("yield") { yieldNow(); }
