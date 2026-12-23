#include "port.h"
#include <cstdlib>
#include <cstdio>
#include <cerrno>
#include <algorithm>
#include <csetjmp>
#include <cstring>
#include <ctime>
#include <random>
#ifdef _WIN32
#include <fcntl.h>
#include <process.h>
#else
#include <dlfcn.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
namespace fs = std::filesystem;

fs::path makeTempDir() {
    std::error_code e;
    fs::path base = fs::temp_directory_path(e);
    if (e) return {};
    std::random_device rd;
    for (int i = 0; i < 100; i++) {
        fs::path p = base / ("ddak-" + std::to_string(rd()) + std::to_string(rd()));
        if (fs::create_directory(p, e)) { fs::permissions(p, fs::perms::owner_all, e); return p; }
    }
    return {};
}
static int listenOn(int s, int port) {
    int zero = 0;
    setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (const char*)&zero, sizeof zero);
    sockaddr_in6 ad{};
    ad.sin6_family = AF_INET6;
    ad.sin6_port = htons((uint16_t)port);
    ad.sin6_addr = in6addr_any;
    if (!bind(s, (sockaddr*)&ad, sizeof ad) && !listen(s, 512)) return s;
    int e = errno;
    netClose(s);
    errno = e;
    return -1;
}

#ifdef _WIN32
// ---------- Windows ----------
const char* const platformName = "windows";
fs::path exePath() { wchar_t b[32768]; return fs::path(std::wstring(b, GetModuleFileNameW(nullptr, b, 32768))); }
void* openLib(const std::string& p) { return (void*)LoadLibraryW(fs::path(p).c_str()); }
void* libSymbol(void* l, const char* n) { return (void*)GetProcAddress((HMODULE)l, n); }
std::string libError() { return "오류 " + std::to_string(GetLastError()); }
int runCommand(const std::vector<std::string>& argv) {
    std::vector<std::wstring> q;
    for (auto& a : argv) {  // the C runtime joins the arguments without quoting them
        std::wstring w = fs::path(a).wstring(), o;
        if (!w.empty() && w.find_first_of(L" \t\"") == w.npos) { q.push_back(w); continue; }
        size_t back = 0;
        o = L"\"";
        for (wchar_t c : w) {
            if (c == L'\\') { back++; continue; }
            o.append(c == L'"' ? back * 2 + 1 : back, L'\\');
            back = 0;
            o += c;
        }
        o.append(back * 2, L'\\');
        q.push_back(o + L"\"");
    }
    std::vector<const wchar_t*> av;
    for (auto& s : q) av.push_back(s.c_str());
    av.push_back(nullptr);
    intptr_t r = _wspawnvp(_P_WAIT, fs::path(argv[0]).c_str(), av.data());
    if (r == -1) fprintf(stderr, "실행할 수 없습니다: %s\n", argv[0].c_str());
    return r == -1 ? 127 : (int)r;
}
void setEnv(const std::string& n, const std::string& v) { _putenv_s(n.c_str(), v.c_str()); }
struct tm localTime(time_t t) { struct tm r{}; localtime_s(&r, &t); return r; }
void initConsole() {
    // A program with windows has no console of its own. Started from one, it writes there.
    if (!GetStdHandle(STD_OUTPUT_HANDLE) && AttachConsole(ATTACH_PARENT_PROCESS)) {
        int in = _open("CONIN$", _O_RDWR), out = _open("CONOUT$", _O_RDWR);
        if (in >= 0) _dup2(in, 0);
        if (out >= 0) { _dup2(out, 1); _dup2(out, 2); }
    }
    for (int fd = 0; fd < 3; fd++) _setmode(fd, _O_BINARY);
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
}
static void netInit() { static bool done = [] { WSADATA d; return WSAStartup(MAKEWORD(2, 2), &d) == 0; }(); (void)done; }
static void unblock(SOCKET s) { u_long on = 1; ioctlsocket(s, FIONBIO, &on); }
int netOpenServer(int port) {
    netInit();
    SOCKET s = socket(AF_INET6, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&one, sizeof one);  // SO_REUSEADDR would let two servers share a port
    unblock(s);
    return listenOn((int)s, port);
}
int netAccept(int server) {
    SOCKET s = accept(server, nullptr, nullptr);
    if (s == INVALID_SOCKET) return -1;
    unblock(s);
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof one);
    return (int)s;
}
int netSend(int fd, const char* p, size_t n) { return send(fd, p, (int)std::min<size_t>(n, 1 << 30), 0); }
int netRecv(int fd, char* p, size_t n) { return recv(fd, p, (int)n, 0); }
bool netAgain() { return WSAGetLastError() == WSAEWOULDBLOCK; }
bool netFull() { return WSAGetLastError() == WSAEMFILE; }
std::string netError() { return std::system_category().message(WSAGetLastError()); }
void netClose(int fd) { int e = WSAGetLastError(); closesocket(fd); WSASetLastError(e); }
int pollFds(pollfd* p, size_t n, int timeout) {
    if (!n) { Sleep(timeout < 0 ? INFINITE : timeout); return 0; }
    return WSAPoll(p, (ULONG)n, timeout);
}

// Fibers: Windows keeps the bounds of the stack in the thread block, and grows it page by page.
static void fiberMain(void* entry) { ((void (*)())entry)(); }
bool stackNew(Stack& s, size_t size, void (*entry)()) {
    s = {};
    s.fiber = CreateFiberEx(64 << 10, size, FIBER_FLAG_FLOAT_SWITCH, (LPFIBER_START_ROUTINE)fiberMain, (void*)entry);
    return s.fiber;
}
void stackFree(Stack& s) { if (s.fiber) DeleteFiber(s.fiber); s = {}; }
void stackIdle(Stack& s) { stackFree(s); }
void stackEnter(Stack& s) {
    ULONG_PTR lo, hi;
    GetCurrentThreadStackLimits(&lo, &hi);
    s.low = (char*)lo;
    s.size = hi - lo;
}
__attribute__((noinline)) void stackSwitch(Stack& from, Stack& to) {
    if (!from.fiber) from.fiber = ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);
    jmp_buf regs;  // SwitchToFiber keeps the registers out of sight of the GC, so leave a copy on the stack
    __builtin_unwind_init();
    memset(&regs, 0, sizeof regs);
#ifdef __aarch64__
    __asm__ volatile("stp x19, x20, [%0]\n stp x21, x22, [%0, #16]\n stp x23, x24, [%0, #32]\n stp x25, x26, [%0, #48]\n stp x27, x28, [%0, #64]\n str x29, [%0, #80]" : : "r"(&regs) : "memory");
#else
    __asm__ volatile("movq %%rbx, 0(%0)\n movq %%rsi, 8(%0)\n movq %%rdi, 16(%0)\n movq %%r12, 24(%0)\n movq %%r13, 32(%0)\n movq %%r14, 40(%0)\n movq %%r15, 48(%0)\n movq %%rbp, 56(%0)" : : "r"(&regs) : "memory");
#endif
    from.sp = (char*)__builtin_alloca(16);
    SwitchToFiber(to.fiber);
    __asm__ volatile("" : : "r"(&regs) : "memory");
}
#else
// ---------- Linux, macOS ----------
#ifdef __APPLE__
const char* const platformName = "macos";
fs::path exePath() {
    char b[4096];
    uint32_t n = sizeof b;
    std::error_code e;
    return _NSGetExecutablePath(b, &n) ? fs::path() : fs::canonical(b, e);
}
#else
const char* const platformName = "linux";
fs::path exePath() { std::error_code e; return fs::read_symlink("/proc/self/exe", e); }
#endif
void* openLib(const std::string& p) { return dlopen(p.c_str(), RTLD_NOW | RTLD_GLOBAL); }
void* libSymbol(void* l, const char* n) { return dlsym(l, n); }
std::string libError() { const char* e = dlerror(); return e ? e : ""; }
int runCommand(const std::vector<std::string>& argv) {
    std::vector<char*> av;
    for (auto& s : argv) av.push_back(const_cast<char*>(s.c_str()));
    av.push_back(nullptr);
    pid_t p = fork();
    if (!p) { execvp(av[0], av.data()); fprintf(stderr, "실행할 수 없습니다: %s\n", av[0]); _exit(127); }
    int st = 0;
    waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}
void setEnv(const std::string& n, const std::string& v) { setenv(n.c_str(), v.c_str(), 1); }
struct tm localTime(time_t t) { struct tm r{}; localtime_r(&t, &r); return r; }
void initConsole() {}
static int prepared(int s) {
    if (s < 0) return s;
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    fcntl(s, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    return s;
}
int netOpenServer(int port) {
    int s = prepared(socket(AF_INET6, SOCK_STREAM, 0)), one = 1;
    if (s < 0) return -1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    return listenOn(s, port);
}
int netAccept(int server) {
    int s = prepared(accept(server, nullptr, nullptr)), one = 1;
    if (s >= 0) setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return s;
}
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
int netSend(int fd, const char* p, size_t n) { ssize_t k; while ((k = send(fd, p, std::min<size_t>(n, 1 << 30), MSG_NOSIGNAL)) < 0 && errno == EINTR) {} return (int)k; }
int netRecv(int fd, char* p, size_t n) { ssize_t k; while ((k = recv(fd, p, n, 0)) < 0 && errno == EINTR) {} return (int)k; }
bool netAgain() { return errno == EAGAIN || errno == EWOULDBLOCK; }
bool netFull() { return errno == EMFILE || errno == ENFILE; }
std::string netError() { return strerror(errno); }
void netClose(int fd) { close(fd); }
int pollFds(pollfd* p, size_t n, int timeout) { return poll(p, (nfds_t)n, timeout); }

// The registers a call must preserve go on the old stack, where the GC sees them.
extern "C" void ddak_switch(char** save, char* to);
#ifdef __APPLE__
#define SWITCH_SYM "_ddak_switch"
#else
#define SWITCH_SYM "ddak_switch"
#endif
#if defined(__x86_64__)
__asm__(".text\n.globl " SWITCH_SYM "\n.p2align 4\n" SWITCH_SYM ":\n"
        "pushq %rbp\n pushq %rbx\n pushq %r12\n pushq %r13\n pushq %r14\n pushq %r15\n subq $8, %rsp\n stmxcsr (%rsp)\n fnstcw 4(%rsp)\n"
        "movq %rsp, (%rdi)\n movq %rsi, %rsp\n"
        "ldmxcsr (%rsp)\n fldcw 4(%rsp)\n addq $8, %rsp\n popq %r15\n popq %r14\n popq %r13\n popq %r12\n popq %rbx\n popq %rbp\n ret\n");
static char* prepare(char* top, void (*entry)()) {
    auto* p = (void**)top;
    *--p = nullptr;          // return address of entry: the end for unwinders
    *--p = (void*)entry;
    for (int i = 0; i < 6; i++) *--p = nullptr;
    --p;
    __asm__ volatile("stmxcsr (%0)\n fnstcw 4(%0)" : : "r"(p) : "memory");
    return (char*)p;
}
#elif defined(__aarch64__)
__asm__(".text\n.globl " SWITCH_SYM "\n.p2align 4\n" SWITCH_SYM ":\n"
        "sub sp, sp, #160\n stp x19, x20, [sp, #0]\n stp x21, x22, [sp, #16]\n stp x23, x24, [sp, #32]\n stp x25, x26, [sp, #48]\n"
        "stp x27, x28, [sp, #64]\n stp x29, x30, [sp, #80]\n stp d8, d9, [sp, #96]\n stp d10, d11, [sp, #112]\n stp d12, d13, [sp, #128]\n stp d14, d15, [sp, #144]\n"
        "mov x9, sp\n str x9, [x0]\n mov sp, x1\n"
        "ldp x19, x20, [sp, #0]\n ldp x21, x22, [sp, #16]\n ldp x23, x24, [sp, #32]\n ldp x25, x26, [sp, #48]\n"
        "ldp x27, x28, [sp, #64]\n ldp x29, x30, [sp, #80]\n ldp d8, d9, [sp, #96]\n ldp d10, d11, [sp, #112]\n ldp d12, d13, [sp, #128]\n ldp d14, d15, [sp, #144]\n"
        "add sp, sp, #160\n ret\n");
static char* prepare(char* top, void (*entry)()) {
    auto* p = (void**)top - 20;
    memset(p, 0, 160);
    p[11] = (void*)entry;    // x30
    return (char*)p;
}
#elif defined(__riscv) && __riscv_xlen == 64 && defined(__riscv_float_abi_double)
__asm__(".text\n.globl " SWITCH_SYM "\n.p2align 4\n" SWITCH_SYM ":\n"
        "addi sp, sp, -208\n sd ra, 0(sp)\n sd s0, 8(sp)\n sd s1, 16(sp)\n sd s2, 24(sp)\n sd s3, 32(sp)\n sd s4, 40(sp)\n sd s5, 48(sp)\n sd s6, 56(sp)\n sd s7, 64(sp)\n sd s8, 72(sp)\n sd s9, 80(sp)\n sd s10, 88(sp)\n sd s11, 96(sp)\n"
        "fsd fs0, 104(sp)\n fsd fs1, 112(sp)\n fsd fs2, 120(sp)\n fsd fs3, 128(sp)\n fsd fs4, 136(sp)\n fsd fs5, 144(sp)\n fsd fs6, 152(sp)\n fsd fs7, 160(sp)\n fsd fs8, 168(sp)\n fsd fs9, 176(sp)\n fsd fs10, 184(sp)\n fsd fs11, 192(sp)\n"
        "sd sp, 0(a0)\n mv sp, a1\n"
        "ld ra, 0(sp)\n ld s0, 8(sp)\n ld s1, 16(sp)\n ld s2, 24(sp)\n ld s3, 32(sp)\n ld s4, 40(sp)\n ld s5, 48(sp)\n ld s6, 56(sp)\n ld s7, 64(sp)\n ld s8, 72(sp)\n ld s9, 80(sp)\n ld s10, 88(sp)\n ld s11, 96(sp)\n"
        "fld fs0, 104(sp)\n fld fs1, 112(sp)\n fld fs2, 120(sp)\n fld fs3, 128(sp)\n fld fs4, 136(sp)\n fld fs5, 144(sp)\n fld fs6, 152(sp)\n fld fs7, 160(sp)\n fld fs8, 168(sp)\n fld fs9, 176(sp)\n fld fs10, 184(sp)\n fld fs11, 192(sp)\n"
        "addi sp, sp, 208\n ret\n");
static char* prepare(char* top, void (*entry)()) {
    auto* p = (void**)top - 26;
    memset(p, 0, 208);
    p[0] = (void*)entry;     // ra
    return (char*)p;
}
#else
// Any other 64-bit CPU: what the C library has. Slower, because it also saves the signal mask.
#include <ucontext.h>
extern "C" __attribute__((noinline)) void ddak_switch(char** save, char* to) {
    ucontext_t me;
    *save = (char*)&me;
    swapcontext(&me, (ucontext_t*)to);
}
static char* prepare(char* top, void (*entry)()) {
    auto* u = (ucontext_t*)(((uintptr_t)top - sizeof(ucontext_t)) & ~(uintptr_t)63);
    char* low = (char*)u - 65536;  // makecontext only needs the end of the stack, so the start does not have to be the real one
    getcontext(u);
    u->uc_stack.ss_sp = low;
    u->uc_stack.ss_size = 65536;
    u->uc_link = nullptr;
    makecontext(u, entry, 0);
    return (char*)u;
}
#endif
static size_t guard() { static size_t n = (size_t)sysconf(_SC_PAGESIZE); return n; }
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
bool stackNew(Stack& s, size_t size, void (*entry)()) {
    if (!s.low) {
        void* m = mmap(nullptr, size + guard(), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (m == MAP_FAILED) return false;
        mprotect(m, guard(), PROT_NONE);
        s.low = (char*)m + guard();
        s.size = size;
    }
    s.sp = prepare(s.low + s.size, entry);
    return true;
}
void stackFree(Stack& s) { if (s.low) munmap(s.low - guard(), s.size + guard()); s = {}; }
void stackIdle(Stack& s) { madvise(s.low, s.size - 65536, MADV_DONTNEED); }
void stackEnter(Stack&) {}
void stackSwitch(Stack& from, Stack& to) { ddak_switch(&from.sp, to.sp); }
#endif
