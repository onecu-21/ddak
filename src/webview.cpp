// webview module: the system WebKitGTK view, with Ddak functions callable from JavaScript.
#include "runtime.h"
#include <utility>
#include <deque>
#include <filesystem>
#include <gtk/gtk.h>
#include <locale.h>
#include <webkit2/webkit2.h>

struct View {
    GtkWidget* win;
    WebKitWebView* web;
    WebKitUserContentManager* ucm;
    Slot* onClose;
    std::map<std::string, std::pair<Slot*, int>>* fns;  // kind: 1 string(string) 2 void(string) 3 string() 4 void()
    bool closed;
};
// GTK and WebKit run on the thread's own stack; Ddak functions run on goroutine stacks.
// Events are therefore queued by the GTK side and handled by Window.run.
struct Event { View* v; bool closed; std::string text; };
static std::deque<Event> events;
static int open_ = 0;
static Slot* hold(Slot f) { auto* s = (Slot*)GC_MALLOC_UNCOLLECTABLE(sizeof(Slot)); *s = f; return s; }
static View* view(Ctx* c, Slot s) { auto* v = (View*)s.p; if (v->closed) rtError(c, "이미 닫힌 창입니다"); return v; }
static void evalJs(View* v, const std::string& js) { webkit_web_view_evaluate_javascript(v->web, js.data(), (gssize)js.size(), nullptr, nullptr, nullptr, nullptr, nullptr); }
static std::string quote(const std::string& s) { JsonVal j; j.t = JsonVal::Str; j.s = mkStr(s); return jsonDump(&j, -1); }

// Messages look like {"id":1,"name":"save","arg":"..."}.
static void onMessage(WebKitUserContentManager*, WebKitJavascriptResult* r, gpointer d) {
    auto* v = (View*)d;
    char* raw = jsc_value_to_string(webkit_javascript_result_get_js_value(r));
    std::string text = raw ? raw : "";
    g_free(raw);
    events.push_back({v, false, text});
}
static void handle(Ctx* c, View* v, const std::string& text) {
    JsonVal* m = jsonParse(c, text);
    std::string name, arg;
    int64_t id = 0;
    for (auto& [k, x] : m->obj) {
        std::string key(k->data, k->len);
        if (key == "id") id = x->i;
        else if (x->t == JsonVal::Str) (key == "name" ? name : arg) = std::string(x->s->data, x->s->len);
    }
    auto it = v->fns->find(name);
    if (it == v->fns->end()) return;
    auto [f, kind] = it->second;
    Slot out = callClosure(c, *f, kind <= 2 ? std::vector<Slot>{SP(mkStr(arg))} : std::vector<Slot>{});
    if (v->closed) return;
    std::string js = "window.__ddak.done(" + std::to_string(id) + "," + (kind & 1 ? quote(toStd(out)) : "null") + ")";
    onMainStack([&] { evalJs(v, js); });
}
static void script(View* v, const std::string& js) {
    auto* s = webkit_user_script_new(js.c_str(), WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, nullptr, nullptr);
    webkit_user_content_manager_add_script(v->ucm, s);
    webkit_user_script_unref(s);
}

NATIVE("webview::Window.init") {
    bool failed = false;
    onMainStack([&] {
    if (!gtk_init_check(nullptr, nullptr)) { failed = true; return; }
    setlocale(LC_NUMERIC, "C");
    auto* v = (View*)GC_MALLOC_UNCOLLECTABLE(sizeof(View));
    v->fns = new std::map<std::string, std::pair<Slot*, int>>;
    v->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(v->win), toStd(a[0]).c_str());
    gtk_window_set_default_size(GTK_WINDOW(v->win), a[1].i > 0 ? (int)a[1].i : 800, a[2].i > 0 ? (int)a[2].i : 600);
    v->ucm = webkit_user_content_manager_new();
    v->web = WEBKIT_WEB_VIEW(webkit_web_view_new_with_user_content_manager(v->ucm));
    g_signal_connect(v->ucm, "script-message-received::ddak", G_CALLBACK(onMessage), v);
    webkit_user_content_manager_register_script_message_handler(v->ucm, "ddak");
    script(v, "window.__ddak={n:0,p:{},call(name,arg){const id=++this.n;return new Promise(r=>{this.p[id]=r;"
              "window.webkit.messageHandlers.ddak.postMessage(JSON.stringify({id,name,arg:arg===undefined?'':typeof arg==='string'?arg:JSON.stringify(arg)}))})},"
              "done(id,v){const r=this.p[id];delete this.p[id];if(r)r(v)}};");
    gtk_container_add(GTK_CONTAINER(v->win), GTK_WIDGET(v->web));
    open_++;
    g_signal_connect(v->win, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer d) {
        auto* v = (View*)d;
        v->closed = true;
        open_--;
        events.push_back({v, true, ""});
    }), v);
    a[0].p = v;
    });
    if (failed) rtError(c, "화면에 연결할 수 없습니다");
}
NATIVE("webview::Window.get_title") { onMainStack([&] { a[0] = SP(mkStr(gtk_window_get_title(GTK_WINDOW(view(c, a[0])->win)))); }); }
NATIVE("webview::Window.set_title") { onMainStack([&] { gtk_window_set_title(GTK_WINDOW(view(c, a[0])->win), toStd(a[1]).c_str()); }); }
NATIVE("webview::Window.set_on_close") { view(c, a[0])->onClose = hold(a[1]); }
NATIVE("webview::Window.load") { onMainStack([&] {
    std::string u = toStd(a[1]);
    if (u.find("://") == u.npos) {  // a local file
        std::error_code e;
        auto p = std::filesystem::absolute(u, e);
        if (!std::filesystem::exists(p, e)) rtError(c, "파일이 없습니다: " + u);
        char* f = g_filename_to_uri(p.c_str(), nullptr, nullptr);
        u = f ? f : u;
        g_free(f);
    }
    webkit_web_view_load_uri(view(c, a[0])->web, u.c_str());
}); }
NATIVE("webview::Window.html") { onMainStack([&] { webkit_web_view_load_html(view(c, a[0])->web, toStd(a[1]).c_str(), nullptr); }); }
NATIVE("webview::Window.eval") { onMainStack([&] { evalJs(view(c, a[0]), toStd(a[1])); }); }
static void bind(Ctx* c, Slot* a, int kind) {
    View* v = view(c, a[0]);
    std::string n = toStd(a[1]);
    if (n.empty() || isdigit((unsigned char)n[0])) rtError(c, "bind 이름이 잘못되었습니다: " + n);
    for (unsigned char ch : n) if (!isalnum(ch) && ch != '_') rtError(c, "bind 이름은 영문, 숫자, _만 쓸 수 있습니다: " + n);
    (*v->fns)[n] = {hold(a[2]), kind};
    script(v, "window." + n + "=x=>window.__ddak.call('" + n + "',x);");
}
NATIVE("webview::Window.bind") { onMainStack([&] { bind(c, a, 1); }); }
NATIVE("webview::Window.bind__2") { onMainStack([&] { bind(c, a, 2); }); }
NATIVE("webview::Window.bind__3") { onMainStack([&] { bind(c, a, 3); }); }
NATIVE("webview::Window.bind__4") { onMainStack([&] { bind(c, a, 4); }); }
NATIVE("webview::Window.close") { onMainStack([&] { View* v = view(c, a[0]); gtk_widget_destroy(v->win); }); }
NATIVE("webview::Window.run") {
    View* v = view(c, a[0]);
    onMainStack([&] { gtk_widget_show_all(v->win); });
    while (open_ > 0 || !events.empty()) {
        onMainStack([] { for (int i = 0; i < 64 && gtk_events_pending(); i++) gtk_main_iteration_do(FALSE); });
        while (!events.empty()) {
            Event e = events.front();
            events.pop_front();
            if (!e.closed) handle(c, e.v, e.text);
            else if (e.v->onClose && e.v->onClose->p) callClosure(c, *e.v->onClose, {});
        }
        sleepMs(4);  // goroutines run here
    }
}
