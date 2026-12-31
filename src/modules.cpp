// Built-in modules. Each prelude is Ddak source; functions without a body are the natives below.
#include "port.h"
#include "runtime.h"
#include <cerrno>
#include <cstdlib>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <curl/curl.h>
#include <filesystem>
#include <fstream>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <random>
#include <regex>
#include <set>
#include <sqlite3.h>
#include <sstream>
#include <thread>
#ifndef _WIN32
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

namespace fs = std::filesystem;

static const std::map<std::string, std::string>& preludes() {
    static const std::map<std::string, std::string> m = {
{"json", R"(
Value parse(string s);
string dump(Value v, int indent);
)"},
{"python", R"(
native Value { };
Value eval(string code);
void exec(string code);
string version();
Value __import(string name, bool top);
Value __from(string module, string name);
)"},
{"os", R"(
struct Result { int code; string out; };
vector<string> args();
string env(string name);
void set_env(string name, string value);
Result run(string command);
string cwd();
string platform();
int cpu_count();
void exit(int code);
string read(string path);
void write(string path, string data);
void append(string path, string data);
bool exists(string path);
bool is_dir(string path);
long long size(string path);
void remove(string path);
void mkdir(string path);
void copy(string from, string to);
void rename(string from, string to);
vector<string> list(string path);
)"},
{"math", R"(
const double pi = 3.141592653589793; const double tau = 6.283185307179586; const double e = 2.718281828459045;
const double phi = 1.618033988749895; const double sqrt2 = 1.4142135623730951; const double ln2 = 0.6931471805599453; const double ln10 = 2.302585092994046;
const double inf = stod("inf"); const double nan = stod("nan");
// Calls to these go to the global functions of the same name (see mathShared), which also take bigint.
double sqrt(double x);
double floor(double x);
double ceil(double x);
double round(double x);
double sin(double x);
double cos(double x);
double tan(double x);
double asin(double x);
double acos(double x);
double atan(double x);
double exp(double x);
double log(double x);
double log2(double x);
double log10(double x);
double fabs(double x);
double pow(double x, double y);
double atan2(double y, double x);
double hypot(double x, double y);
double fmod(double x, double y);
double abs(double x);
double min(double x, double y);
double max(double x, double y);
double clamp(double x, double low, double high);
long long gcd(long long a, long long b);
long long lcm(long long a, long long b);
// Only in this module.
double cbrt(double x);
double trunc(double x);
double sinh(double x);
double cosh(double x);
double tanh(double x);
double asinh(double x);
double acosh(double x);
double atanh(double x);
double exp2(double x);
double expm1(double x);
double log1p(double x);
double erf(double x);
double erfc(double x);
double tgamma(double x);
double lgamma(double x);
double remainder(double x, double y);
double copysign(double x, double y);
double fma(double x, double y, double z);
double lerp(double a, double b, double t);
double degrees(double radians);
double radians(double degrees);
long long llround(double x);
bool isnan(double x);
bool isinf(double x);
bool isfinite(double x);
long long isqrt(long long n);
bigint isqrt__2(bigint n);
bigint factorial(long long n);
bigint comb(long long n, long long k);
bigint perm(long long n, long long k);
bool is_prime(bigint n);
)"},
{"time", R"(
double now();
long long now_ms();
void sleep(int ms);
string format(double t, string fmt);
)"},
{"regex", R"(
bool match(string text, string pattern);
vector<string> search(string text, string pattern);
vector<string> find_all(string text, string pattern);
string replace(string text, string pattern, string to);
)"},
{"random", R"(
long long range(long long low, long long high);
double real();
void seed(long long n);
)"},
{"crypto", R"(
string sha256(string s);
string sha1(string s);
string md5(string s);
string hmac_sha256(string key, string s);
string base64_encode(string s);
string base64_decode(string s);
string random_hex(int bytes);
)"},
{"sqlite", R"(
import json;
native Db {
    void init(string path);
    void exec(string sql);
    json::Value query(string sql, vector<string> params);
    void close();
};
)"},
{"http", R"(
struct Request { string method; string path; string query; map<string, string> headers; string body; };
struct Response { int status; string body; map<string, string> headers; };
Response get(string url, map<string, string> headers);
Response post(string url, string body, map<string, string> headers);
Response request(string method, string url, string body, map<string, string> headers);
void serve(int port, func<string, Request> handler);
void serve__2(int port, func<Response, Request> handler);
)"},
{"gui", R"(
void __begin(); void __end(); bool window(string title = "", int width = 400, int height = 300);
void __at(long long site); void __open(); void __close(); void __handler(); void __handled();
bool __edited(); bool __entered(); string __text(); int __value(); void __sync(string shown, bool ok);
void row(); void column(); void grid(int columns); void scroll(); void group(string title);
void __label(string text);
void label(string text) { __label(text); }
string __num(double v);
void label(int v) { __label(to_string(v)); }
void label(long long v) { __label(to_string(v)); }
void label(unsigned long long v) { __label(to_string(v)); }
void label(double v) { __label(__num(v)); }
void label(number v) { __label(to_string(v)); }
void label(bigint v) { __label(to_string(v)); }
bool button(string text);
void __input(string shown, int kind, string hint, bool blank);
bool input(string& v, string hint = "") { __input(v, 0, hint, false); if (__edited()) { v = __text(); __sync(v, true); } return __entered(); }
bool input(int& v, string hint = "") {
    __input(to_string(v), 1, hint, v == 0);
    if (__edited()) {
        string s = __text();
        if (s.empty()) { v = 0; __sync(to_string(v), true); }
        else { auto [x, e] = stoi(s); if (!e) v = x; __sync(to_string(v), e == nullptr); }
    }
    return __entered();
}
bool input(long long& v, string hint = "") {
    __input(to_string(v), 1, hint, v == 0);
    if (__edited()) {
        string s = __text();
        if (s.empty()) { v = 0; __sync(to_string(v), true); }
        else { auto [x, e] = stoll(s); if (!e) v = x; __sync(to_string(v), e == nullptr); }
    }
    return __entered();
}
bool input(double& v, string hint = "") {
    __input(__num(v), 2, hint, v == 0);
    if (__edited()) {
        string s = __text();
        if (s.empty()) { v = 0; __sync(__num(v), true); }
        else { auto [x, e] = stod(s); if (!e) v = x; __sync(__num(v), e == nullptr); }
    }
    return __entered();
}
bool input(number& v, string hint = "") {
    __input(to_string(v), 2, hint, v == 0);
    if (__edited()) {
        string s = __text();
        if (s.empty()) { v = 0; __sync(to_string(v), true); }
        else { auto [x, e] = number(s); if (!e) v = x; __sync(to_string(v), e == nullptr); }
    }
    return __entered();
}
void __textarea(string shown, string hint);
bool textarea(string& v, string hint = "") { __textarea(v, hint); if (!__edited()) return false; v = __text(); __sync(v, true); return true; }
void __checkbox(string text, bool on);
bool checkbox(string text, bool& v) { __checkbox(text, v); if (!__edited()) return false; v = __value() != 0; return true; }
void __choices(vector<string> items, int index);
bool __select(vector<string> items, int& index) { __choices(items, index); if (!__edited()) return false; index = __value(); return true; }
bool __select(vector<string> items, string& v) {
    int at = -1;
    for (int i = 0; i < items.size(); i++) if (items[i] == v) { at = i; break; }
    __choices(items, at);
    if (!__edited()) return false;
    v = items[__value()];
    return true;
}
void __slider(int v, int low, int high);
bool slider(int& v, int low = 0, int high = 100) { __slider(v, low, high); if (!__edited()) return false; v = __value(); return true; }
bool timer(int ms); bool key(string name);
void progress(int percent); void image(string path); void space(int size = 0); void line();
void __color(string c); void __background(string c); void __size(int px); void __bold(bool on = true); void __width(int px); void __height(int px);
void __tooltip(string text); void __enabled(bool on); void __align(string where); void __gap(int px); void __padding(int px); void __password(bool on = true);
void message(string text); bool confirm(string text); void close();
void __press(string text); void __type(int nth, string text);
)"},
{"qt", R"(
void message(string text);
void timer(int ms, func<void> f);
native Widget { bool enabled; bool visible; string tooltip; int width; int height; };
native Window : Widget {
    string title; func<void> on_close; func<void, string> on_key;
    void init(string title, int width, int height);
    void add(Widget* w); void run(); void show(); void close();
};
native Button : Widget { string text; func<void> on_click; void init(string text); void click(); };
native Label : Widget { string text; void init(string text); };
native Input : Widget { string text; string placeholder; bool password; func<void, string> on_change; func<void> on_enter; void init(string placeholder); };
native TextArea : Widget { string text; func<void> on_change; void init(string text); };
native Checkbox : Widget { string text; bool checked; func<void, bool> on_change; void init(string text); };
native Select : Widget { int index; string text; func<void, string> on_change; void init(vector<string> items); void add_item(string item); };
native Slider : Widget { int value; func<void, int> on_change; void init(int low, int high); };
native Progress : Widget { int value; void init(); };
native Image : Widget { void init(string path); };
native Row : Widget { void init(); void add(Widget* w); };
native Column : Widget { void init(); void add(Widget* w); };
native Grid : Widget { void init(int columns); void add(Widget* w); };
)"},
{"webview", R"(
native Window {
    string title; func<void> on_close;
    void init(string title, int width, int height);
    void load(string url);
    void html(string code);
    void eval(string js);
    void bind(string name, func<string, string> f);
    void bind__2(string name, func<void, string> f);
    void bind__3(string name, func<string> f);
    void bind__4(string name, func<void> f);
    void run();
    void close();
};
)"},
    };
    return m;
}

static std::string curlPrelude() {
    std::string s = R"(
native Handle { string body; int status; double total_time; string error; };
Handle easy_init();
int easy_setopt(Handle h, int option, string value);
int easy_setopt__2(Handle h, int option, long long value);
int easy_setopt__3(Handle h, int option, bool value);
int easy_setopt__4(Handle h, int option, vector<string> value);
int easy_setopt__5(Handle h, int option, func<void, string> value);
int easy_perform(Handle h);
void easy_reset(Handle h);
string easy_escape(string s);
string easy_strerror(int code);
string version();
const int OK = 0;
)";
    std::set<std::string> seen;
    for (const curl_easyoption* o = curl_easy_option_next(nullptr); o; o = curl_easy_option_next(o))
        s += "const int OPT_" + std::string(o->name) + " = " + std::to_string((int)o->id) + ";\n";
    return s;
}


// numddak and sycl have the same functions, so that `import sycl as np;` instead of `import numddak as np;` moves a program to the GPU.
static std::string arrayPrelude(bool gpu) {
    std::string s = gpu ? "import numddak;\n" : "";
    s += "enum DType { default_type, float32, float64, int32, int64, bool8 };\nnative Array {\n"
         "    vector<int> shape; int ndim; long long size; string dtype; Array T;\n"
         "    Array reshape(int n); Array reshape__2(int n, int m); Array reshape__3(int n, int m, int k); Array reshape__4(vector<int> shape);\n"
         "    Array transpose(); Array transpose__2(vector<int> axes); Array flatten(); Array squeeze(); Array copy(); Array astype(DType t);\n"
         "    Array dot(Array b); void fill(Array v); double item(); vector<double> to_vector(); string to_string();\n";
    s += gpu ? "    numddak::Array get();\n" : "    Array get();\n";
    std::string f;
    for (std::string n : {"sum", "prod", "max", "min", "any", "all", "argmax", "argmin", "mean", "var", "std"}) {
        s += "    Array " + n + "(); Array " + n + "__2(int axis);\n";
        f += "Array " + n + "(Array a); Array " + n + "__2(Array a, int axis);\n";
    }
    s += "};\n" + f;
    for (std::string o : {"+", "-", "*", "/", "%", "&", "|", "^", "==", "!=", "<", "<=", ">", ">="}) s += "Array operator" + o + "(Array a, Array b);\n";
    for (std::string n : {"abs", "sign", "square", "floor", "ceil", "round", "trunc", "isnan", "isinf", "isfinite", "sin", "cos", "tan", "asin", "acos", "atan", "sinh", "cosh", "tanh",
                          "asinh", "acosh", "atanh", "exp", "exp2", "expm1", "log", "log2", "log10", "log1p", "sqrt", "cbrt", "erf", "zeros_like", "ones_like", "norm", "det", "inv", "sort", "argsort", "cumsum", "unique"})
        s += "Array " + n + "(Array a);\n";
    for (std::string n : {"pow", "maximum", "minimum", "atan2", "hypot", "matmul", "dot", "solve"}) s += "Array " + n + "(Array a, Array b);\n";
    for (std::string n : {"zeros", "ones", "rand", "randn"}) s += "Array " + n + "(int n, DType t); Array " + n + "__2(vector<int> shape, DType t);\n";
    s += R"(
Array array(Array values, DType t);
Array full(int n, Array value, DType t); Array full__2(vector<int> shape, Array value, DType t);
Array eye(int n, DType t);
Array arange(Array from, Array to, Array step, DType t);
Array linspace(double from, double to, int n);
void seed(long long n);
Array randint(long long low, long long high, int n); Array randint__2(long long low, long long high, vector<int> shape);
Array transpose(Array a); Array transpose__2(Array a, vector<int> axes);
Array where(Array condition, Array a, Array b);
Array clip(Array a, Array low, Array high);
Array concatenate(vector<Array> arrays, int axis);
Array stack(vector<Array> arrays, int axis);
)";
    if (gpu) s += "vector<string> devices(); string device(); void use(string name); void sync();\n";
    return s;
}

const char* modulePrelude(const std::string& n) {
    if (n == "curl") { static std::string c = curlPrelude(); return c.c_str(); }
    if (n == "numddak") { static std::string c = arrayPrelude(false); return c.c_str(); }
    if (n == "sycl") { static std::string c = arrayPrelude(true); return c.c_str(); }
    auto it = preludes().find(n);
    return it == preludes().end() ? nullptr : it->second.c_str();
}

void loadPlugin(const std::string& m) {
    if (m != "gui" && m != "qt" && m != "webview" && m != "sycl") return;
#ifdef _WIN32
    if (m == "webview" || m == "sycl") { fprintf(stderr, "Windows에서는 %s 모듈이 아직 안 됩니다\n", m.c_str()); _exit(1); }
    if (findNative("qt::message")) return;  // linked in by `ddak build`
    std::string f = "libddak_" + (m == "gui" ? "qt" : m) + ".dll", err;
#else
    std::string f = "libddak_" + (m == "gui" ? "qt" : m) + ".so", err;
#endif
    fs::path exe = exePath().parent_path();
    for (fs::path p : {exe / f, exe / "../lib/ddak" / f, fs::path(f)}) {
        if (openLib(p.string())) return;
        if (fs::path x = p; err.empty() || fs::exists(x)) err = libError();
    }
    fprintf(stderr, "%s 모듈을 불러올 수 없습니다: %s\n", m.c_str(), err.c_str());
    _exit(1);
}

// ---------- helpers ----------
#define STR(i) toStd(a[i])
static Slot R(const std::string& s) { return SP(mkStr(s)); }
static Slot strs(const std::vector<std::string>& v) {
    Vec* o = mkVec(vecOf(K::String), 0);
    for (auto& s : v) vecPush(o, R(s));
    return SP(o);
}
static void check(Ctx* c, const std::error_code& e, const std::string& what) { if (e) rtError(c, what + ": " + e.message()); }

// ---------- os: files ----------
NATIVE("os::read") {
    std::ifstream f(STR(0), std::ios::binary);
    std::error_code e;
    if (!f || fs::is_directory(STR(0), e)) rtError(c, "파일을 읽을 수 없습니다: " + STR(0));
    std::stringstream s;
    s << f.rdbuf();
    a[0] = R(s.str());
}
static void put(Ctx* c, Slot* a, std::ios::openmode m) {
    std::ofstream f(STR(0), std::ios::binary | m);
    f << STR(1);
    f.close();
    if (!f) rtError(c, "파일에 쓸 수 없습니다: " + STR(0));
}
NATIVE("os::write") { put(c, a, std::ios::trunc); }
NATIVE("os::append") { put(c, a, std::ios::app); }
NATIVE("os::exists") { std::error_code e; a[0].i = fs::exists(STR(0), e); }
NATIVE("os::is_dir") { std::error_code e; a[0].i = fs::is_directory(STR(0), e); }
NATIVE("os::size") { std::error_code e; auto p = STR(0); a[0].i = (int64_t)fs::file_size(p, e); check(c, e, p); }
NATIVE("os::remove") { std::error_code e; auto p = STR(0); bool ok = fs::remove(p, e); check(c, e, p); if (!ok) rtError(c, "지울 파일이 없습니다: " + p); }
NATIVE("os::mkdir") { std::error_code e; fs::create_directories(STR(0), e); check(c, e, STR(0)); }
NATIVE("os::copy") { std::error_code e; fs::copy(STR(0), STR(1), fs::copy_options::overwrite_existing, e); check(c, e, STR(0)); }
NATIVE("os::rename") { std::error_code e; fs::rename(STR(0), STR(1), e); check(c, e, STR(0)); }
NATIVE("os::list") {
    std::error_code e;
    std::vector<std::string> v;
    fs::directory_iterator it(STR(0), e);
    check(c, e, STR(0));
    for (auto& x : it) v.push_back(x.path().filename().string());
    std::sort(v.begin(), v.end());
    a[0] = strs(v);
}

// ---------- os ----------
NATIVE("os::args") { a[0] = strs(std::vector<std::string>(gArgs.begin() + 1, gArgs.end())); }
NATIVE("os::env") { const char* v = getenv(STR(0).c_str()); a[0] = R(v ? v : ""); }
NATIVE("os::set_env") { setEnv(STR(0), STR(1)); }
NATIVE("os::cwd") { std::error_code e; a[0] = R(fs::current_path(e).string()); }
NATIVE("os::platform") { a[0] = R(platformName); }
NATIVE("os::cpu_count") { a[0].i = std::thread::hardware_concurrency(); }
NATIVE("os::exit") { endProgram((int)a[0].i); }
static void ran(Slot* a, int code, const std::string& out) {
    auto* o = mkStruct(findType(K::Struct, "os::Result"));
    o->f[0].i = code;
    o->f[1] = R(out);
    a[0].p = o;
}
#ifdef _WIN32
NATIVE("os::run") {  // pipes cannot be polled, so a thread reads while other goroutines go on
    rtFlush();
    struct Job { std::wstring cmd; std::string out; int code = 1; std::atomic<bool> done{false}; } job;
    job.cmd = fs::path(STR(0)).wstring();
    std::thread t([&job] {
        if (FILE* f = _wpopen(job.cmd.c_str(), L"rb")) {
            char buf[4096];
            for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) job.out.append(buf, n);
            job.code = _pclose(f);
        }
        job.done = true;
    });
    while (!job.done) sleepMs(2);
    t.join();
    ran(a, job.code, job.out);
}
#else
NATIVE("os::run") {
    rtFlush();
    int p[2];
    if (pipe(p)) rtError(c, "pipe 실패");
    for (int fd : p) fcntl(fd, F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, p[1], 1);
    std::string cmd = STR(0);
    const char* av[] = {"sh", "-c", cmd.c_str(), nullptr};
    pid_t pid;
    int rc = posix_spawn(&pid, "/bin/sh", &fa, nullptr, (char**)av, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(p[1]);
    if (rc) { close(p[0]); rtError(c, "명령을 실행할 수 없습니다"); }
    std::string out;
    char buf[4096];
    while (true) {
        waitFd(p[0], false);
        ssize_t n = read(p[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        out.append(buf, n);
    }
    close(p[0]);
    int st = 0;
    while (waitpid(pid, &st, WNOHANG) == 0) sleepMs(2);
    ran(a, WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st), out);
}
#endif

// ---------- time / random ----------
static double epoch() { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }
NATIVE("time::now") { a[0].d = epoch(); }
NATIVE("time::now_ms") { a[0].i = (int64_t)(epoch() * 1000); }
NATIVE("time::sleep") { sleepMs(std::max<int64_t>(0, a[0].i)); }
NATIVE("time::format") {
    time_t t = (time_t)a[0].d;
    struct tm r = localTime(t);
    std::string f = STR(1);
    if (f.empty()) f = "%Y-%m-%d %H:%M:%S";
    char buf[512];
    a[0].p = mkStr(buf, strftime(buf, sizeof buf, f.c_str(), &r));
}
std::mt19937_64& rng() { static std::mt19937_64 g(std::random_device{}()); return g; }
NATIVE("random::range") {
    if (a[0].i > a[1].i) rtError(c, "random.range의 범위가 거꾸로입니다");
    a[0].i = std::uniform_int_distribution<int64_t>(a[0].i, a[1].i)(rng());
}
NATIVE("random::real") { a[0].d = std::uniform_real_distribution<double>(0, 1)(rng()); }
NATIVE("random::seed") { rng().seed(a[0].i); }

// ---------- regex ----------
static std::regex rx(Ctx* c, const std::string& p) {
    try { return std::regex(p); } catch (std::regex_error& e) { rtError(c, "잘못된 정규식 \"" + p + "\": " + e.what()); }
}
NATIVE("regex::match") { a[0].i = std::regex_match(STR(0), rx(c, STR(1))); }
NATIVE("regex::search") {
    std::string s = STR(0);
    std::smatch m;
    std::vector<std::string> v;
    if (std::regex_search(s, m, rx(c, STR(1)))) for (auto& x : m) v.push_back(x.str());
    a[0] = strs(v);
}
NATIVE("regex::find_all") {
    std::string s = STR(0);
    std::regex r = rx(c, STR(1));
    std::vector<std::string> v;
    for (std::sregex_iterator i(s.begin(), s.end(), r), e; i != e; ++i) v.push_back(i->str());
    a[0] = strs(v);
}
NATIVE("regex::replace") { a[0] = R(std::regex_replace(STR(0), rx(c, STR(1)), STR(2))); }

// ---------- crypto ----------
static std::string hex(const unsigned char* p, size_t n) {
    std::string o;
    char b[3];
    for (size_t i = 0; i < n; i++) { snprintf(b, 3, "%02x", p[i]); o += b; }
    return o;
}
static Slot digest(const std::string& s, const EVP_MD* md) {
    unsigned char b[EVP_MAX_MD_SIZE];
    unsigned n = 0;
    EVP_Digest(s.data(), s.size(), b, &n, md, nullptr);
    return R(hex(b, n));
}
NATIVE("crypto::sha256") { a[0] = digest(STR(0), EVP_sha256()); }
NATIVE("crypto::sha1") { a[0] = digest(STR(0), EVP_sha1()); }
NATIVE("crypto::md5") { a[0] = digest(STR(0), EVP_md5()); }
NATIVE("crypto::hmac_sha256") {
    std::string k = STR(0), s = STR(1);
    unsigned char b[EVP_MAX_MD_SIZE];
    unsigned n = 0;
    HMAC(EVP_sha256(), k.data(), (int)k.size(), (const unsigned char*)s.data(), s.size(), b, &n);
    a[0] = R(hex(b, n));
}
NATIVE("crypto::base64_encode") {
    std::string s = STR(0), o(4 * ((s.size() + 2) / 3) + 1, 0);
    o.resize(EVP_EncodeBlock((unsigned char*)o.data(), (const unsigned char*)s.data(), (int)s.size()));
    a[0] = R(o);
}
NATIVE("crypto::base64_decode") {
    std::string s = STR(0);
    s.erase(std::remove_if(s.begin(), s.end(), [](unsigned char x) { return isspace(x); }), s.end());
    std::string o(s.size() + 4, 0);
    int n = s.size() % 4 ? -1 : EVP_DecodeBlock((unsigned char*)o.data(), (const unsigned char*)s.data(), (int)s.size());
    if (n < 0) rtError(c, "잘못된 base64입니다");
    for (size_t i = s.size(); i > 0 && s[i - 1] == '=' && n > 0; i--) n--;
    a[0] = R(o.substr(0, n));
}
NATIVE("crypto::random_hex") {
    if (a[0].i < 0 || a[0].i > (1 << 20)) rtError(c, "random_hex 크기가 잘못되었습니다");
    std::vector<unsigned char> b(a[0].i + 1);
    if (RAND_bytes(b.data(), (int)a[0].i) != 1) rtError(c, "난수를 만들 수 없습니다");
    a[0] = R(hex(b.data(), a[0].i));
}

// ---------- sqlite ----------
#define DB(i) ((sqlite3*)((NativeObj*)a[i].p)->ptr)
static sqlite3* db(Ctx* c, Slot s) { auto* o = (NativeObj*)s.p; if (!o->ptr) rtError(c, "닫힌 데이터베이스입니다"); return (sqlite3*)o->ptr; }
NATIVE("sqlite::Db.init") {
    sqlite3* d = nullptr;
    if (sqlite3_open(STR(0).c_str(), &d) != SQLITE_OK) { std::string e = sqlite3_errmsg(d); sqlite3_close(d); rtError(c, "sqlite: " + e); }
    sqlite3_busy_timeout(d, 5000);
    auto* o = (NativeObj*)GC_MALLOC(sizeof(NativeObj));
    o->ptr = d;
    GC_register_finalizer_no_order(o, [](void* p, void*) { if (auto* d = (sqlite3*)((NativeObj*)p)->ptr) sqlite3_close_v2(d); }, nullptr, nullptr, nullptr);
    a[0].p = o;
}
NATIVE("sqlite::Db.close") { auto* o = (NativeObj*)a[0].p; if (o->ptr) sqlite3_close_v2((sqlite3*)o->ptr); o->ptr = nullptr; }
NATIVE("sqlite::Db.exec") {
    char* e = nullptr;
    if (sqlite3_exec(db(c, a[0]), STR(1).c_str(), nullptr, nullptr, &e) != SQLITE_OK) { std::string m = e ? e : "실패"; sqlite3_free(e); rtError(c, "sqlite: " + m); }
}
NATIVE("sqlite::Db.query") {
    sqlite3* d = db(c, a[0]);
    std::string sql = STR(1);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(d, sql.c_str(), (int)sql.size(), &st, nullptr) != SQLITE_OK) rtError(c, std::string("sqlite: ") + sqlite3_errmsg(d));
    Vec* ps = (Vec*)a[2].p;
    for (int64_t i = 0; i < ps->len; i++) {
        auto* s = (Str*)ps->data[i].p;
        if (sqlite3_bind_text(st, (int)i + 1, s->data, (int)s->len, SQLITE_TRANSIENT) != SQLITE_OK) { sqlite3_finalize(st); rtError(c, "sqlite: ? 개수보다 값이 많습니다"); }
    }
    auto* out = new (GC) JsonVal();
    out->t = JsonVal::Arr;
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        auto* row = new (GC) JsonVal();
        row->t = JsonVal::Obj;
        for (int i = 0; i < sqlite3_column_count(st); i++) {
            auto* v = new (GC) JsonVal();
            switch (sqlite3_column_type(st, i)) {
                case SQLITE_INTEGER: v->t = JsonVal::Num; v->isInt = true; v->i = sqlite3_column_int64(st, i); v->d = (double)v->i; break;
                case SQLITE_FLOAT: v->t = JsonVal::Num; v->d = sqlite3_column_double(st, i); break;
                case SQLITE_NULL: break;
                default: v->t = JsonVal::Str; { auto* b = (const char*)sqlite3_column_blob(st, i); v->s = mkStr(b ? b : "", sqlite3_column_bytes(st, i)); }
            }
            const char* n = sqlite3_column_name(st, i);
            row->obj.push_back({mkStr(n, strlen(n)), v});
        }
        out->arr.push_back(row);
    }
    std::string e = sqlite3_errmsg(d);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) rtError(c, "sqlite: " + e);
    a[0].p = out;
}
