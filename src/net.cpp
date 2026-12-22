// http client and curl module on libcurl's multi interface, plus a small HTTP/1.1 server on goroutines.
#include "runtime.h"
#include <arpa/inet.h>
#include <cstring>
#include <curl/curl.h>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

static Slot R(const std::string& s) { return SP(mkStr(s)); }

// ---------- transfers ----------
struct Transfer { Goroutine* g; CURLcode rc = CURLE_OK; bool done = false; };
static CURLM* multi = nullptr;
static int active = 0;

static int pump(pollfd* fds, int n, int timeout) {
    std::vector<curl_waitfd> w(n);
    for (int i = 0; i < n; i++) w[i] = {fds[i].fd, (short)(fds[i].events & POLLOUT ? CURL_WAIT_POLLOUT : CURL_WAIT_POLLIN), 0};
    int running = 0;
    curl_multi_poll(multi, w.data(), n, timeout < 0 ? 1000 : timeout, nullptr);
    if (n) poll(fds, n, 0);  // exact revents, including hangups
    curl_multi_perform(multi, &running);
    int left;
    while (CURLMsg* m = curl_multi_info_read(multi, &left)) {
        if (m->msg != CURLMSG_DONE) continue;
        Transfer* t = nullptr;
        CURL* h = m->easy_handle;
        curl_easy_getinfo(h, CURLINFO_PRIVATE, &t);
        t->rc = m->data.result;
        t->done = true;
        curl_multi_remove_handle(multi, h);
        active--;
        ready(t->g);
    }
    if (!active) gCurlPoll = nullptr;
    return 0;
}
static CURLcode perform(CURL* h) {
    if (!multi) { curl_global_init(CURL_GLOBAL_DEFAULT); multi = curl_multi_init(); }
    Transfer t{currentG()};
    curl_easy_setopt(h, CURLOPT_PRIVATE, &t);
    if (curl_multi_add_handle(multi, h) != CURLM_OK) return CURLE_FAILED_INIT;
    active++;
    gCurlPoll = pump;
    int running;
    curl_multi_perform(multi, &running);
    while (!t.done) park();
    return t.rc;
}
static size_t toString(char* p, size_t s, size_t n, void* u) { ((std::string*)u)->append(p, s * n); return s * n; }

// ---------- http client ----------
static size_t onHeader(char* p, size_t s, size_t n, void* u) {
    std::string l(p, s * n);
    auto& m = *(std::map<std::string, std::string>*)u;
    if (l.rfind("HTTP/", 0) == 0) { m.clear(); return s * n; }  // new response after a redirect
    size_t c = l.find(':');
    if (c == l.npos) return s * n;
    std::string k = l.substr(0, c), v = l.substr(c + 1);
    for (auto& ch : k) ch = (char)tolower((unsigned char)ch);
    while (!v.empty() && isspace((unsigned char)v.back())) v.pop_back();
    while (!v.empty() && isspace((unsigned char)v.front())) v.erase(0, 1);
    m[k] = v;
    return s * n;
}
static void doRequest(Ctx* c, Slot* a, const std::string& method, const std::string& url, const std::string* body, MapObj* hs) {
    CURL* h = curl_easy_init();
    std::string out;
    std::map<std::string, std::string> rh;
    curl_slist* l = nullptr;
    for (auto& [k, v] : hs->m) l = curl_slist_append(l, (toStd(k) + ": " + toStd(v)).c_str());
    curl_easy_setopt(h, CURLOPT_URL, url.c_str());
    curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(h, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(h, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(h, CURLOPT_USERAGENT, "ddak");
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    if (l) curl_easy_setopt(h, CURLOPT_HTTPHEADER, l);
    if (body) {
        curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)body->size());
        curl_easy_setopt(h, CURLOPT_POSTFIELDS, body->c_str());
    }
    if (method == "HEAD") curl_easy_setopt(h, CURLOPT_NOBODY, 1L);
    else if (method != "GET" && !(method == "POST" && body)) curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, method.c_str());
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, toString);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &out);
    curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, onHeader);
    curl_easy_setopt(h, CURLOPT_HEADERDATA, &rh);
    int64_t line = c->line, file = c->file;
    CURLcode rc = perform(h);
    c->line = line;
    c->file = file;
    long code = 0;
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(h);
    curl_slist_free_all(l);
    if (rc != CURLE_OK) rtError(c, "http 요청 실패 (" + url + "): " + curl_easy_strerror(rc));
    auto* o = (StructObj*)defaultVal(findType(K::Struct, "http::Response")).p;
    o->f[0].i = code;
    o->f[1] = R(out);
    auto* m = (MapObj*)o->f[2].p;
    for (auto& [k, v] : rh) m->m[R(k)] = R(v);
    a[0].p = o;
}
NATIVE("http::get") { doRequest(c, a, "GET", toStd(a[0]), nullptr, (MapObj*)a[1].p); }
NATIVE("http::post") { std::string b = toStd(a[1]); doRequest(c, a, "POST", toStd(a[0]), &b, (MapObj*)a[2].p); }
NATIVE("http::request") {
    std::string b = toStd(a[2]);
    doRequest(c, a, toStd(a[0]), toStd(a[1]), b.empty() ? nullptr : &b, (MapObj*)a[3].p);
}

// ---------- http server ----------
struct Conn { int fd; Slot handler; bool full; };
static bool sendAll(int fd, const std::string& s) {
    size_t p = 0;
    while (p < s.size()) {
        ssize_t n = send(fd, s.data() + p, s.size() - p, MSG_NOSIGNAL);
        if (n > 0) { p += n; continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) { waitFd(fd, true); continue; }
        return false;
    }
    return true;
}
static bool recvMore(int fd, std::string& in) {
    char b[16384];
    while (true) {
        ssize_t n = recv(fd, b, sizeof b, 0);
        if (n > 0) { in.append(b, n); return true; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) { waitFd(fd, false); continue; }
        return false;
    }
}
static const char* reason(int64_t s) {
    switch (s) {
        case 200: return "OK"; case 201: return "Created"; case 204: return "No Content"; case 301: return "Moved Permanently";
        case 302: return "Found"; case 304: return "Not Modified"; case 400: return "Bad Request"; case 401: return "Unauthorized";
        case 403: return "Forbidden"; case 404: return "Not Found"; case 413: return "Content Too Large"; case 500: return "Internal Server Error";
        default: return "Status";
    }
}
static std::string unescape(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) { o += (char)std::stoi(s.substr(i + 1, 2), nullptr, 16); i += 2; }
        else o += s[i];
    }
    return o;
}
static std::string clean(std::string s) { for (auto& c : s) if (c == '\r' || c == '\n') c = ' '; return s; }
static void serveConn(Ctx* c, void* data) {
    auto* k = (Conn*)data;
    int fd = k->fd;
    std::string in;
    auto refuse = [&](int code) { sendAll(fd, "HTTP/1.1 " + std::to_string(code) + " " + reason(code) + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"); };
    Type* rt = findType(K::Struct, "http::Request");
    while (true) {
        size_t e;
        while ((e = in.find("\r\n\r\n")) == in.npos) {
            if (in.size() > 64 * 1024) { refuse(413); close(fd); return; }
            if (!recvMore(fd, in)) { close(fd); return; }
        }
        std::string head = in.substr(0, e);
        in.erase(0, e + 4);
        size_t le = head.find("\r\n");
        std::string first = head.substr(0, le);
        size_t s1 = first.find(' '), s2 = first.rfind(' ');
        if (s1 == first.npos || s2 <= s1) { refuse(400); close(fd); return; }
        std::map<std::string, std::string> hs;
        for (size_t p = le; p != head.npos;) {
            p += 2;
            size_t n = head.find("\r\n", p);
            std::string l = head.substr(p, n == head.npos ? n : n - p);
            onHeader(l.data(), 1, l.size(), &hs);
            p = n;
        }
        if (hs.count("transfer-encoding")) { refuse(400); close(fd); return; }  // chunked uploads are not supported
        size_t len = 0;
        if (hs.count("content-length")) {
            const std::string& v = hs["content-length"];
            if (v.empty() || v.size() > 9 || v.find_first_not_of("0123456789") != v.npos) { refuse(413); close(fd); return; }
            len = std::stoul(v);
            if (len > 64u << 20) { refuse(413); close(fd); return; }
        }
        if (len > in.size() && hs["expect"] == "100-continue") sendAll(fd, "HTTP/1.1 100 Continue\r\n\r\n");
        while (in.size() < len) if (!recvMore(fd, in)) { close(fd); return; }
        std::string target = first.substr(s1 + 1, s2 - s1 - 1);
        bool http10 = first.substr(s2 + 1) == "HTTP/1.0";
        size_t q = target.find('?');
        auto* req = (StructObj*)defaultVal(rt).p;
        std::string method = first.substr(0, s1);
        req->f[0] = R(method);
        req->f[1] = R(unescape(target.substr(0, q)));
        req->f[2] = R(q == target.npos ? "" : target.substr(q + 1));
        for (auto& [n, v] : hs) ((MapObj*)req->f[3].p)->m[R(n)] = R(v);
        req->f[4] = R(in.substr(0, len));
        in.erase(0, len);
        Slot r = callClosure(c, k->handler, {SP(req)});
        int64_t code = 200;
        std::string body, extra;
        bool ct = false;
        if (k->full) {
            auto* o = (StructObj*)r.p;
            code = o->f[0].i ? o->f[0].i : 200;
            body = toStd(o->f[1]);
            for (auto& [n, v] : ((MapObj*)o->f[2].p)->m) {
                std::string name = clean(toStd(n));
                ct |= !strcasecmp(name.c_str(), "content-type");
                if (strcasecmp(name.c_str(), "content-length")) extra += name + ": " + clean(toStd(v)) + "\r\n";
            }
        } else body = toStd(r);
        bool keep = http10 ? hs["connection"] == "keep-alive" : hs["connection"] != "close";
        if (!ct) extra += std::string("Content-Type: ") + (!body.empty() && body[0] == '<' ? "text/html" : "text/plain") + "; charset=utf-8\r\n";
        std::string res = "HTTP/1.1 " + std::to_string(code) + " " + reason(code) + "\r\n" + extra + "Content-Length: " + std::to_string(body.size()) +
                          "\r\nConnection: " + (keep ? "keep-alive" : "close") + "\r\n\r\n";
        if (method != "HEAD") res += body;
        if (!sendAll(fd, res) || !keep) { close(fd); return; }
    }
}
static void serve(Ctx* c, Slot* a, bool full) {
    if (a[0].i < 1 || a[0].i > 65535) rtError(c, "포트 번호는 1~65535여야 합니다");
    int s = socket(AF_INET6, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), one = 1, zero = 0;
    if (s >= 0) {
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof zero);
        sockaddr_in6 ad{};
        ad.sin6_family = AF_INET6;
        ad.sin6_port = htons((uint16_t)a[0].i);
        ad.sin6_addr = in6addr_any;
        if (bind(s, (sockaddr*)&ad, sizeof ad) || listen(s, 512)) { close(s); s = -1; }
    }
    if (s < 0) rtError(c, "포트 " + std::to_string(a[0].i) + "을(를) 열 수 없습니다: " + strerror(errno));
    Slot h = a[1];
    while (true) {
        int fd = accept4(s, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EMFILE || errno == ENFILE) sleepMs(50);
            else if (errno == EAGAIN) waitFd(s, false);
            continue;
        }
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        auto* k = (Conn*)GC_MALLOC(sizeof(Conn));
        *k = {fd, h, full};
        spawnNative(serveConn, k);
    }
}
NATIVE("http::serve") { serve(c, a, false); }
NATIVE("http::serve__2") { serve(c, a, true); }

// ---------- curl module ----------
struct Easy {
    CURL* h;
    std::string* body;
    std::vector<curl_slist*>* lists;
    Slot onWrite;
    int64_t rc;
    std::string* chunks;
};
static Easy* easy(Ctx* c, Slot s) { if (!s.p) rtError(c, "curl 핸들이 nullptr입니다"); return (Easy*)s.p; }
static void defaults(Easy* e) {
    curl_easy_setopt(e->h, CURLOPT_WRITEFUNCTION, toString);
    curl_easy_setopt(e->h, CURLOPT_WRITEDATA, e->body);
    curl_easy_setopt(e->h, CURLOPT_NOSIGNAL, 1L);
}
NATIVE("curl::easy_init") {
    auto* e = (Easy*)GC_MALLOC(sizeof(Easy));
    e->h = curl_easy_init();
    e->body = new std::string;
    e->chunks = new std::string;
    e->lists = new std::vector<curl_slist*>;
    defaults(e);
    GC_register_finalizer_no_order(e, [](void* p, void*) {
        auto* e = (Easy*)p;
        curl_easy_cleanup(e->h);
        for (auto* l : *e->lists) curl_slist_free_all(l);
        delete e->body;
        delete e->chunks;
        delete e->lists;
    }, nullptr, nullptr, nullptr);
    a[0].p = e;
}
static const curl_easyoption* opt(Ctx* c, int64_t id) {
    auto* o = curl_easy_option_by_id((CURLoption)id);
    if (!o) rtError(c, "알 수 없는 curl 옵션: " + std::to_string(id));
    return o;
}
NATIVE("curl::easy_setopt") {
    auto* e = easy(c, a[0]);
    auto* o = opt(c, a[1].i);
    if (o->id == CURLOPT_POSTFIELDS) {  // libcurl keeps only the pointer for this one
        auto* s = (Str*)a[2].p;
        curl_easy_setopt(e->h, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)s->len);
        a[0].i = curl_easy_setopt(e->h, CURLOPT_COPYPOSTFIELDS, s->data);
        return;
    }
    if (o->type != CURLOT_STRING) rtError(c, std::string("curl 옵션 ") + o->name + "에는 string을 쓸 수 없습니다");
    a[0].i = curl_easy_setopt(e->h, o->id, toStd(a[2]).c_str());
}
static void setInt(Ctx* c, Slot* a) {
    auto* e = easy(c, a[0]);
    auto* o = opt(c, a[1].i);
    if (o->type == CURLOT_OFF_T) a[0].i = curl_easy_setopt(e->h, o->id, (curl_off_t)a[2].i);
    else if (o->type == CURLOT_LONG || o->type == CURLOT_VALUES) a[0].i = curl_easy_setopt(e->h, o->id, (long)a[2].i);
    else rtError(c, std::string("curl 옵션 ") + o->name + "에는 숫자를 쓸 수 없습니다");
}
NATIVE("curl::easy_setopt__2") { setInt(c, a); }
NATIVE("curl::easy_setopt__3") { setInt(c, a); }
NATIVE("curl::easy_setopt__4") {
    auto* e = easy(c, a[0]);
    auto* o = opt(c, a[1].i);
    if (o->type != CURLOT_SLIST) rtError(c, std::string("curl 옵션 ") + o->name + "에는 vector<string>을 쓸 수 없습니다");
    curl_slist* l = nullptr;
    auto* v = (Vec*)a[2].p;
    for (int64_t i = 0; i < v->len; i++) l = curl_slist_append(l, toStd(v->data[i]).c_str());
    e->lists->push_back(l);
    a[0].i = curl_easy_setopt(e->h, o->id, l);
}
NATIVE("curl::easy_setopt__5") {
    auto* e = easy(c, a[0]);
    if (a[1].i != CURLOPT_WRITEFUNCTION) rtError(c, "함수는 OPT_WRITEFUNCTION에만 쓸 수 있습니다");
    e->onWrite = a[2];
    a[0].i = 0;
}
NATIVE("curl::easy_perform") {
    auto* e = easy(c, a[0]);
    e->body->clear();
    int64_t line = c->line, file = c->file;
    e->rc = perform(e->h);
    c->line = line;
    c->file = file;
    if (e->onWrite.p && e->rc == CURLE_OK) callClosure(c, e->onWrite, {R(*e->body)});
    a[0].i = e->rc;
}
NATIVE("curl::easy_reset") { auto* e = easy(c, a[0]); curl_easy_reset(e->h); e->onWrite.p = nullptr; defaults(e); }
NATIVE("curl::easy_escape") { std::string s = toStd(a[0]); char* p = curl_easy_escape(nullptr, s.c_str(), (int)s.size()); a[0] = R(p ? p : ""); curl_free(p); }
NATIVE("curl::easy_strerror") { a[0] = R(curl_easy_strerror((CURLcode)a[0].i)); }
NATIVE("curl::version") { a[0] = R(curl_version()); }
NATIVE("curl::Handle.get_body") { a[0] = R(*easy(c, a[0])->body); }
NATIVE("curl::Handle.get_status") { long v = 0; curl_easy_getinfo(easy(c, a[0])->h, CURLINFO_RESPONSE_CODE, &v); a[0].i = v; }
NATIVE("curl::Handle.get_total_time") { double v = 0; curl_easy_getinfo(easy(c, a[0])->h, CURLINFO_TOTAL_TIME, &v); a[0].d = v; }
NATIVE("curl::Handle.get_error") { a[0] = R(curl_easy_strerror((CURLcode)easy(c, a[0])->rc)); }
