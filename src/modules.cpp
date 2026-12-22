// Built-in modules. Each prelude is Ddak source; functions without a body are the natives below.
#include "runtime.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <curl/curl.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <random>
#include <regex>
#include <set>
#include <spawn.h>
#include <sqlite3.h>
#include <sstream>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;

static const std::map<std::string, std::string>& preludes() {
    static const std::map<std::string, std::string> m = {
{"json", R"(
Value parse(string s);
string dump(Value v, int indent);
)"},
{"fs", R"(
string read(string path);
void write(string path, string data);
void append(string path, string data);
bool exists(string path);
bool is_dir(string path);
int size(string path);
void remove(string path);
void mkdir(string path);
void copy(string from, string to);
void rename(string from, string to);
vector<string> list(string path);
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
)"},
{"time", R"(
double now();
int now_ms();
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
int range(int low, int high);
double real();
void seed(int n);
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
{"kv", R"(
import json;
native Store {
    void init(string path);
    void set(string key, json::Value value);
    json::Value get(string key, json::Value fallback);
    bool has(string key);
    bool remove(string key);
    int incr(string key);
    int incr__2(string key, int by);
    vector<string> keys(string prefix);
    map<string, json::Value> items(string prefix);
    int size();
    void clear();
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
int easy_setopt__2(Handle h, int option, int value);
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

const char* modulePrelude(const std::string& n) {
    if (n == "curl") { static std::string c = curlPrelude(); return c.c_str(); }
    auto it = preludes().find(n);
    return it == preludes().end() ? nullptr : it->second.c_str();
}

void loadPlugin(const std::string& m) {
    if (m != "gui" && m != "webview") return;
    std::string f = "libddak_" + m + ".so", err;
    std::error_code ec;
    fs::path exe = fs::read_symlink("/proc/self/exe", ec).parent_path();
    for (fs::path p : {exe / f, exe / "../lib/ddak" / f, fs::path(f)}) {
        if (dlopen(p.c_str(), RTLD_NOW | RTLD_GLOBAL)) return;
        err = dlerror();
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

// ---------- fs ----------
NATIVE("fs::read") {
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
NATIVE("fs::write") { put(c, a, std::ios::trunc); }
NATIVE("fs::append") { put(c, a, std::ios::app); }
NATIVE("fs::exists") { std::error_code e; a[0].i = fs::exists(STR(0), e); }
NATIVE("fs::is_dir") { std::error_code e; a[0].i = fs::is_directory(STR(0), e); }
NATIVE("fs::size") { std::error_code e; auto p = STR(0); a[0].i = (int64_t)fs::file_size(p, e); check(c, e, p); }
NATIVE("fs::remove") { std::error_code e; auto p = STR(0); bool ok = fs::remove(p, e); check(c, e, p); if (!ok) rtError(c, "지울 파일이 없습니다: " + p); }
NATIVE("fs::mkdir") { std::error_code e; fs::create_directories(STR(0), e); check(c, e, STR(0)); }
NATIVE("fs::copy") { std::error_code e; fs::copy(STR(0), STR(1), fs::copy_options::overwrite_existing, e); check(c, e, STR(0)); }
NATIVE("fs::rename") { std::error_code e; fs::rename(STR(0), STR(1), e); check(c, e, STR(0)); }
NATIVE("fs::list") {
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
NATIVE("os::set_env") { setenv(STR(0).c_str(), STR(1).c_str(), 1); }
NATIVE("os::cwd") { std::error_code e; a[0] = R(fs::current_path(e).string()); }
NATIVE("os::platform") { a[0] = R("linux"); }
NATIVE("os::cpu_count") { a[0].i = std::thread::hardware_concurrency(); }
NATIVE("os::exit") { rtFlush(); _exit((int)a[0].i); }
NATIVE("os::run") {
    rtFlush();
    int p[2];
    if (pipe2(p, O_CLOEXEC)) rtError(c, "pipe 실패");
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
    auto* o = mkStruct(findType(K::Struct, "os::Result"));
    o->f[0].i = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    o->f[1] = R(out);
    a[0].p = o;
}

// ---------- time / random ----------
static double epoch() { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }
NATIVE("time::now") { a[0].d = epoch(); }
NATIVE("time::now_ms") { a[0].i = (int64_t)(epoch() * 1000); }
NATIVE("time::sleep") { sleepMs(std::max<int64_t>(0, a[0].i)); }
NATIVE("time::format") {
    time_t t = (time_t)a[0].d;
    tm r;
    localtime_r(&t, &r);
    std::string f = STR(1);
    if (f.empty()) f = "%Y-%m-%d %H:%M:%S";
    char buf[512];
    a[0].p = mkStr(buf, strftime(buf, sizeof buf, f.c_str(), &r));
}
std::mt19937_64& rng() { static std::mt19937_64 g(std::random_device{}()); return g; }
NATIVE("random::range") {
    if (a[0].i > a[1].i) rtError(c, "random::range의 범위가 거꾸로입니다");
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

// ---------- kv ----------
// One SQLite table. Keys are raw bytes in order, values are JSON text.
struct Stmt {
    Ctx* c;
    sqlite3* d;
    sqlite3_stmt* s = nullptr;
    Stmt(Ctx* c, sqlite3* d, const char* sql) : c(c), d(d) { if (sqlite3_prepare_v2(d, sql, -1, &s, nullptr) != SQLITE_OK) rtError(c, std::string("kv: ") + sqlite3_errmsg(d)); }
    ~Stmt() { sqlite3_finalize(s); }
    Stmt& bind(int i, const std::string& v) { sqlite3_bind_blob64(s, i, v.data(), v.size(), SQLITE_TRANSIENT); return *this; }
    bool row() {
        int rc = sqlite3_step(s);
        if (rc != SQLITE_ROW && rc != SQLITE_DONE) rtError(c, std::string("kv: ") + sqlite3_errmsg(d));
        return rc == SQLITE_ROW;
    }
    std::string text(int i) { auto* p = (const char*)sqlite3_column_blob(s, i); return std::string(p ? p : "", sqlite3_column_bytes(s, i)); }
};
NATIVE("kv::Store.init") {
    std::string path = STR(0);
    sqlite3* d = nullptr;
    char* e = nullptr;
    if (sqlite3_open(path.c_str(), &d) != SQLITE_OK || (sqlite3_busy_timeout(d, 5000), false) ||
        sqlite3_exec(d, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; CREATE TABLE IF NOT EXISTS kv(k BLOB PRIMARY KEY, v BLOB NOT NULL) WITHOUT ROWID", nullptr, nullptr, &e) != SQLITE_OK) {
        std::string m = sqlite3_errmsg(d);
        sqlite3_free(e);
        sqlite3_close(d);
        rtError(c, "kv 저장소를 열 수 없습니다 (" + path + "): " + m);
    }
    auto* o = (NativeObj*)GC_MALLOC(sizeof(NativeObj));
    o->ptr = d;
    GC_register_finalizer_no_order(o, [](void* p, void*) { if (auto* d = (sqlite3*)((NativeObj*)p)->ptr) sqlite3_close_v2(d); }, nullptr, nullptr, nullptr);
    a[0].p = o;
}
static bool kvGet(Ctx* c, sqlite3* d, const std::string& k, std::string& v) {
    Stmt s(c, d, "SELECT v FROM kv WHERE k = ?");
    if (!s.bind(1, k).row()) return false;
    v = s.text(0);
    return true;
}
static void kvSet(Ctx* c, sqlite3* d, const std::string& k, const std::string& v) { Stmt(c, d, "INSERT OR REPLACE INTO kv VALUES (?, ?)").bind(1, k).bind(2, v).row(); }
NATIVE("kv::Store.set") { kvSet(c, db(c, a[0]), STR(1), jsonDump((JsonVal*)a[2].p, -1)); }
NATIVE("kv::Store.get") { std::string v; a[0].p = kvGet(c, db(c, a[0]), STR(1), v) ? jsonParse(c, v) : a[2].p; }
NATIVE("kv::Store.has") { std::string v; a[0].i = kvGet(c, db(c, a[0]), STR(1), v); }
NATIVE("kv::Store.remove") { sqlite3* d = db(c, a[0]); Stmt(c, d, "DELETE FROM kv WHERE k = ?").bind(1, STR(1)).row(); a[0].i = sqlite3_changes(d) > 0; }
static void incr(Ctx* c, Slot* a, int64_t by) {
    sqlite3* d = db(c, a[0]);
    std::string k = STR(1), v;
    Stmt(c, d, "BEGIN IMMEDIATE").row();  // other processes may use the same file
    struct End { sqlite3* d; const char* how = "ROLLBACK"; ~End() { sqlite3_exec(d, how, nullptr, nullptr, nullptr); } } end{d};
    int64_t n = 0;
    if (kvGet(c, d, k, v)) {
        JsonVal* j = jsonParse(c, v);
        if (j->t != JsonVal::Num || !j->isInt) rtError(c, "kv: \"" + k + "\"의 값이 정수가 아닙니다");
        n = j->i;
    }
    n = (int64_t)((uint64_t)n + (uint64_t)by);
    kvSet(c, d, k, std::to_string(n));
    end.how = "COMMIT";
    a[0].i = n;
}
NATIVE("kv::Store.incr") { incr(c, a, 1); }
NATIVE("kv::Store.incr__2") { incr(c, a, a[2].i); }
template <class F> static void kvScan(Ctx* c, Slot* a, F f) {
    std::string p = STR(1);
    Stmt s(c, db(c, a[0]), "SELECT k, v FROM kv WHERE k >= ? ORDER BY k");
    s.bind(1, p);
    while (s.row()) {
        std::string k = s.text(0);
        if (k.compare(0, p.size(), p)) break;
        f(k, s);
    }
}
NATIVE("kv::Store.keys") { std::vector<std::string> v; kvScan(c, a, [&](const std::string& k, Stmt&) { v.push_back(k); }); a[0] = strs(v); }
NATIVE("kv::Store.items") {
    Type* t = nullptr;
    for (auto* x : c->prog->types) if (x->k == K::Map && x->key->k == K::String && x->elem->k == K::Json) t = x;
    auto* m = (MapObj*)defaultVal(t).p;
    kvScan(c, a, [&](const std::string& k, Stmt& s) { m->m[R(k)].p = jsonParse(c, s.text(1)); });
    a[0].p = m;
}
NATIVE("kv::Store.size") { Stmt s(c, db(c, a[0]), "SELECT count(*) FROM kv"); s.row(); a[0].i = sqlite3_column_int64(s.s, 0); }
NATIVE("kv::Store.clear") { Stmt(c, db(c, a[0]), "DELETE FROM kv").row(); }
NATIVE("kv::Store.close") { auto* o = (NativeObj*)a[0].p; if (o->ptr) sqlite3_close_v2((sqlite3*)o->ptr); o->ptr = nullptr; }
