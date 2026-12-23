// gui module, on the Qt of qt.cpp. The code in gui.window(...) { } runs from the top after every event. Each statement asks
// for its widget: one made by the same statement in an earlier run is used again, and what was not asked for goes away.
#include "runtime.h"
#include <algorithm>
#include <utility>
#include <QAbstractButton>
#include <QApplication>
#include <QBoxLayout>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QEventLoop>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QScrollArea>
#include <QSlider>
#include <QTimer>
#include <deque>
#include <map>
#include <memory>

QApplication* app();
static QString Q(Slot s) { auto* x = (Str*)s.p; return QString::fromUtf8(x->data, x->len); }
static Slot S(const QString& q) { QByteArray b = q.toUtf8(); return SP(mkStr(b.data(), b.size())); }

namespace {
struct Look {
    QString color, background, tooltip, align;
    int size = 0, width = 0, height = 0, gap = -1, padding = -1;
    bool bold = false, enabled = true, password = false;
    bool operator==(const Look&) const = default;
};
struct Node {
    int64_t site = 0;
    int nth = 0;             // the same statement can run several times: loops, functions
    std::string kind;
    QWidget* w = nullptr;    // none for timers and keys
    QWidget* inner = nullptr;  // where the children go
    std::unique_ptr<QTimer> timer;
    QString shown;           // what the program last said a field contains
    QStringList items;
    bool ok = true;
    Look look, applied;
    std::vector<std::unique_ptr<Node>> kids, next;  // of the last run, of this run
    std::vector<QWidget*> placed;
    int cols = 0;
    ~Node() { timer.reset(); kids.clear(); next.clear(); delete w; }
};
struct Event { Node* n; int type; QString key; int64_t id; };
enum { Click, Edit, Enter, Tick, Key };

struct Win : QWidget {
    bool closed = false, running = false, shown = false, again = true, handler = false;
    Node root;
    std::vector<Node*> path;
    Node* last = nullptr;
    std::deque<Event> events;
    std::vector<QString> keys, nextKeys;
    int64_t site = 0, ids = 0, offered = 0;  // offered: the event this run was for
    QEventLoop loop;
    Win() { root.inner = this; root.kind = "window"; new QVBoxLayout(this); qApp->installEventFilter(this); }
    ~Win() override { root.w = nullptr; }
    void push(Node* n, int type, QString key = {}) { events.push_back({n, type, key, ++ids}); loop.quit(); }
    void closeEvent(QCloseEvent* e) override { closed = true; e->accept(); loop.quit(); }
    bool eventFilter(QObject* o, QEvent* e) override {
        if (e->type() != QEvent::KeyPress || !o->isWidgetType() || static_cast<QWidget*>(o)->window() != this) return false;
        auto* f = QApplication::focusWidget();
        if (qobject_cast<QLineEdit*>(f) || qobject_cast<QPlainTextEdit*>(f)) return false;
        QString k = QKeySequence(static_cast<QKeyEvent*>(e)->key()).toString();
        if (std::find(keys.begin(), keys.end(), k) == keys.end()) return false;
        push(nullptr, Key, k);
        return true;
    }
    void forget(Node* n) {
        for (auto& k : n->kids) forget(k.get());
        events.erase(std::remove_if(events.begin(), events.end(), [&](Event& e) { return e.n == n; }), events.end());
    }
};
std::vector<std::unique_ptr<Win>> wins;

Win& win(Ctx* c) {
    if (wins.empty() || !wins.back()->running) rtError(c, "gui.window(...) { } 안에서만 쓸 수 있습니다");
    return *wins.back();
}

void applyLook(Node* n) {
    if (!n->w || n->look == n->applied) return;
    const Look &l = n->look, &o = n->applied;
    bool holds = n->inner != nullptr;
    QString box, text;
    if (!l.color.isEmpty()) text += "color:" + l.color + ";";
    if (l.size) text += "font-size:" + QString::number(l.size) + "px;";
    if (l.bold) text += "font-weight:bold;";
    if (!l.background.isEmpty()) box += "background:" + l.background + ";";
    if (!holds && l.padding >= 0) box += "padding:" + QString::number(l.padding) + "px;";
    QString id = "n" + QString::number((quintptr)n, 16), css;
    if (holds) {  // the text of everything inside, but the background only of this one
        if (!box.isEmpty()) css += "#" + id + "{" + box + "}";
        if (!text.isEmpty()) css += "QWidget{" + text + "}";
    } else if (!(box + text).isEmpty()) css = "#" + id + "{" + box + text + "}";
    n->w->setObjectName(id);
    if (holds) n->w->setAttribute(Qt::WA_StyledBackground, !box.isEmpty());
    n->w->setStyleSheet(css);
    if (l.width != o.width && l.width) n->w->setFixedWidth(l.width);
    if (l.height != o.height && l.height) n->w->setFixedHeight(l.height);
    n->w->setToolTip(l.tooltip);
    if (l.enabled != o.enabled) n->w->setEnabled(l.enabled);
    if (l.align != o.align) {
        Qt::Alignment a = l.align == "center" ? Qt::AlignHCenter : l.align == "right" ? Qt::AlignRight : Qt::AlignLeft;
        if (auto* x = qobject_cast<QLabel*>(n->w)) x->setAlignment(a | Qt::AlignVCenter);
        else if (auto* x = qobject_cast<QLineEdit*>(n->w)) x->setAlignment(a | Qt::AlignVCenter);
        else if (auto* p = n->w->parentWidget(); p && p->layout()) p->layout()->setAlignment(n->w, a);
    }
    if (holds) {
        if (l.gap >= 0) n->inner->layout()->setSpacing(l.gap);
        if (l.padding >= 0) n->inner->layout()->setContentsMargins(l.padding, l.padding, l.padding, l.padding);
    }
    if (auto* x = qobject_cast<QLineEdit*>(n->w)) x->setEchoMode(l.password ? QLineEdit::Password : QLineEdit::Normal);
    n->applied = l;
}
void done(Win& w) { if (w.last) applyLook(w.last); w.last = nullptr; }

// The run of a container is over: put its widgets in order and drop the rest.
void finish(Win& w, Node* n) {
    done(w);
    for (auto& k : n->kids) if (k) w.forget(k.get());
    std::vector<QWidget*> now;
    for (auto& k : n->next) if (k->w) now.push_back(k->w);
    if (now != n->placed) {
        auto* l = n->inner->layout();
        for (auto* x : n->placed) l->removeWidget(x);
        int i = 0;
        for (auto* x : now) {
            if (n->cols) static_cast<QGridLayout*>(l)->addWidget(x, i / n->cols, i % n->cols);
            else l->addWidget(x);
            i++;
        }
        for (auto& k : n->next) if (k->w) k->applied.align.clear();  // belongs to the place in the layout
        n->placed = now;
    }
    n->kids = std::move(n->next);
    n->next.clear();
    for (auto& k : n->kids) applyLook(k.get());
}

// The widget of the statement that is running, made with `make` the first time.
template <class F> Node* node(Ctx* c, const char* kind, F make) {
    Win& w = win(c);
    if (w.handler) rtError(c, "누르거나 입력했을 때 실행되는 { } 안에는 화면을 만들 수 없습니다. 변수를 바꾸고, 화면에서 그 변수를 쓰세요");
    done(w);
    Node* p = w.path.back();
    int nth = 0;
    for (auto& k : p->next) if (k->site == w.site) nth++;
    std::unique_ptr<Node> n;
    for (auto& k : p->kids) if (k && k->site == w.site && k->nth == nth && k->kind == kind) { n = std::move(k); break; }
    if (n) p->kids.erase(std::remove(p->kids.begin(), p->kids.end(), nullptr), p->kids.end());
    else {
        n = std::make_unique<Node>();
        n->site = w.site;
        n->nth = nth;
        n->kind = kind;
        n->w = make(n.get());
    }
    n->look = Look();
    w.last = n.get();
    p->next.push_back(std::move(n));
    return w.last;
}
bool take(Win& w, Node* n, int type) {
    if (w.events.empty() || w.events.front().n != n || w.events.front().type != type) return false;
    w.events.pop_front();
    w.again = true;  // the lines above this one have to see what changes now
    return true;
}
Node* last(Ctx* c) { Win& w = win(c); if (!w.last) rtError(c, "gui: 잘못된 순서입니다"); return w.last; }
template <class L> QWidget* box(Node* n) {
    auto* w = new QWidget;
    (new L(w))->setContentsMargins(0, 0, 0, 0);
    n->inner = w;
    return w;
}
}  // namespace

NATIVE("gui::__begin") {
    app();
    if (!wins.empty() && !wins.back()->running) rtError(c, "다른 goroutine에서 창을 열 수 없습니다. 창을 여는 곳은 한 곳이어야 합니다");
    auto w = std::make_unique<Win>();
    w->root.w = w.get();
    if (!wins.empty()) {
        w->setParent(wins.back().get(), Qt::Window);
        w->setWindowModality(Qt::ApplicationModal);
    }
    wins.push_back(std::move(w));
}
NATIVE("gui::__end") {
    Win* w = wins.back().get();
    w->hide();
    w->root.w = nullptr;
    w->root.kids.clear();
    w->root.next.clear();
    wins.pop_back();
}
NATIVE("gui::window") {  // true: run the code of the window
    Win& w = *wins.back();
    if (w.windowTitle() != Q(a[0])) w.setWindowTitle(Q(a[0]));
    if (w.running) {
        // `return` may have left containers open
        while (w.path.size() > 1) { finish(w, w.path.back()); w.path.pop_back(); }
        finish(w, &w.root);
        w.keys.swap(w.nextKeys);
        w.running = w.handler = false;
        applyLook(&w.root);
        if (!w.events.empty() && w.events.front().id == w.offered) w.events.pop_front();  // its statement did not run this time
        if (!w.shown) { w.show(); w.shown = true; }
    } else w.resize((int)a[1].i, (int)a[2].i);
    if (!w.closed && !w.again && w.events.empty()) {
        // Wait. Other goroutines run meanwhile, and the window follows what they change.
        Goroutine* self = currentG();
        QTimer t;
        int idle = 0;
        QObject::connect(&t, &QTimer::timeout, [&] {
            if (currentG() != self) return;
            int64_t n = schedTurns();
            yieldNow();
            if (schedTurns() > n + 1) idle = std::max(idle, 1);
            if (idle && ++idle > 4) w.loop.quit();
        });
        t.start(4);
        rtFlush();
        w.loop.exec();
    }
    if (w.closed) { a[0].i = false; return; }
    w.offered = w.events.empty() ? 0 : w.events.front().id;
    w.again = false;
    w.running = true;
    w.nextKeys.clear();
    w.path = {&w.root};
    w.root.look = Look();
    w.last = &w.root;
    a[0].i = true;
}
NATIVE("gui::__at") { win(c).site = a[0].i; }
NATIVE("gui::__open") { Win& w = win(c); Node* n = last(c); done(w); w.path.push_back(n); }
NATIVE("gui::__close") { Win& w = win(c); finish(w, w.path.back()); w.path.pop_back(); }
NATIVE("gui::__handler") { Win& w = win(c); done(w); w.handler = true; }
NATIVE("gui::__handled") { Win& w = win(c); w.handler = false; w.again = true; }

NATIVE("gui::row") { node(c, "row", box<QHBoxLayout>); }
NATIVE("gui::column") { node(c, "column", box<QVBoxLayout>); }
NATIVE("gui::grid") {
    int cols = (int)std::max<int64_t>(1, a[0].i);
    Node* n = node(c, "grid", box<QGridLayout>);
    if (n->cols != cols) { for (auto* x : n->placed) n->inner->layout()->removeWidget(x); n->placed.clear(); n->cols = cols; }
}
NATIVE("gui::scroll") {
    node(c, "scroll", [](Node* n) -> QWidget* {
        auto* s = new QScrollArea;
        auto* in = new QWidget;
        new QVBoxLayout(in);
        s->setWidgetResizable(true);
        s->setWidget(in);
        n->inner = in;
        return s;
    });
}
NATIVE("gui::group") {
    Node* n = node(c, "group", [](Node* n) -> QWidget* { auto* g = new QGroupBox; new QVBoxLayout(g); n->inner = g; return g; });
    static_cast<QGroupBox*>(n->w)->setTitle(Q(a[0]));
}
NATIVE("gui::__label") {
    Node* n = node(c, "label", [](Node*) -> QWidget* { auto* l = new QLabel; l->setTextFormat(Qt::PlainText); return l; });
    static_cast<QLabel*>(n->w)->setText(Q(a[0]));
}
NATIVE("gui::__num") { a[0] = S(QString::number(a[0].d, 'g', 15)); }
NATIVE("gui::button") {
    Win& w = win(c);
    Node* n = node(c, "button", [&](Node* n) -> QWidget* { auto* b = new QPushButton; QObject::connect(b, &QPushButton::clicked, [&w, n] { w.push(n, Click); }); return b; });
    static_cast<QPushButton*>(n->w)->setText(Q(a[0]));
    a[0].i = take(w, n, Click);
}
NATIVE("gui::__input") {
    Win& w = win(c);
    Node* n = node(c, "input", [&](Node* n) -> QWidget* {
        auto* e = new QLineEdit;
        QObject::connect(e, &QLineEdit::textEdited, [&w, n] { w.push(n, Edit); });
        QObject::connect(e, &QLineEdit::returnPressed, [&w, n] { w.push(n, Enter); });
        if (a[1].i) e->setValidator(new QRegularExpressionValidator(QRegularExpression(a[1].i == 1 ? "[-+]?[0-9]*" : "[-+]?[0-9]*([.][0-9]*)?([eE][-+]?[0-9]*)?"), e));
        if (a[3].i && ((Str*)a[2].p)->len) n->shown = Q(a[0]);  // nothing entered yet: show the hint, not 0
        return e;
    });
    auto* e = static_cast<QLineEdit*>(n->w);
    e->setPlaceholderText(Q(a[2]));
    if (QString s = Q(a[0]); s != n->shown) { n->shown = s; n->ok = true; e->setText(s); }
    if (!n->ok) { n->look.color = "#d03030"; }
}
NATIVE("gui::__textarea") {
    Win& w = win(c);
    Node* n = node(c, "textarea", [&](Node* n) -> QWidget* { auto* e = new QPlainTextEdit; QObject::connect(e, &QPlainTextEdit::textChanged, [&w, n] { w.push(n, Edit); }); return e; });
    auto* e = static_cast<QPlainTextEdit*>(n->w);
    e->setPlaceholderText(Q(a[1]));
    if (QString s = Q(a[0]); s != n->shown) { n->shown = s; QSignalBlocker b(e); e->setPlainText(s); }
}
NATIVE("gui::__sync") { Node* n = last(c); n->shown = Q(a[0]); n->ok = a[1].i; if (n->ok) n->look.color.clear(); else n->look.color = "#d03030"; }
NATIVE("gui::__edited") { Node* n = last(c); a[0].i = take(win(c), n, Edit); }
NATIVE("gui::__entered") { Node* n = last(c); a[0].i = take(win(c), n, Enter); }
NATIVE("gui::__text") {
    QWidget* w = last(c)->w;
    if (auto* e = qobject_cast<QLineEdit*>(w)) a[0] = S(e->text());
    else a[0] = S(static_cast<QPlainTextEdit*>(w)->toPlainText());
}
NATIVE("gui::__value") {
    QWidget* w = last(c)->w;
    if (auto* b = qobject_cast<QCheckBox*>(w)) a[0].i = b->isChecked();
    else if (auto* s = qobject_cast<QComboBox*>(w)) a[0].i = s->currentIndex();
    else a[0].i = static_cast<QSlider*>(w)->value();
}
// A widget with a value: while a change by the user waits for its turn, the variable is behind and must not win.
static bool waiting(Win& w, Node* n) { for (auto& e : w.events) if (e.n == n && e.type == Edit) return true; return false; }
NATIVE("gui::__checkbox") {
    Win& w = win(c);
    Node* n = node(c, "checkbox", [&](Node* n) -> QWidget* { auto* b = new QCheckBox; QObject::connect(b, &QCheckBox::toggled, [&w, n] { w.push(n, Edit); }); return b; });
    auto* b = static_cast<QCheckBox*>(n->w);
    b->setText(Q(a[0]));
    if (!waiting(w, n)) { QSignalBlocker s(b); b->setChecked(a[1].i); }
}
NATIVE("gui::__choices") {
    Win& w = win(c);
    Node* n = node(c, "select", [&](Node* n) -> QWidget* { auto* b = new QComboBox; QObject::connect(b, &QComboBox::currentIndexChanged, [&w, n] { w.push(n, Edit); }); return b; });
    auto* b = static_cast<QComboBox*>(n->w);
    QStringList items;
    auto* v = (Vec*)a[0].p;
    for (int64_t i = 0; i < v->len; i++) items << Q(v->data[i]);
    QSignalBlocker s(b);
    if (items != n->items) { b->clear(); b->addItems(items); n->items = items; }
    if (!waiting(w, n)) b->setCurrentIndex((int)a[1].i);
}
NATIVE("gui::__slider") {
    Win& w = win(c);
    Node* n = node(c, "slider", [&](Node* n) -> QWidget* { auto* b = new QSlider(Qt::Horizontal); QObject::connect(b, &QSlider::valueChanged, [&w, n] { if (!waiting(w, n)) w.push(n, Edit); }); return b; });
    auto* b = static_cast<QSlider*>(n->w);
    if (waiting(w, n)) return;
    QSignalBlocker s(b);
    b->setRange((int)a[1].i, (int)a[2].i);
    b->setValue((int)a[0].i);
}
NATIVE("gui::timer") {
    Win& w = win(c);
    int ms = (int)std::max<int64_t>(1, a[0].i);
    Node* n = node(c, "timer", [&](Node* n) -> QWidget* {
        n->timer = std::make_unique<QTimer>();
        QObject::connect(n->timer.get(), &QTimer::timeout, [&w, n] {
            for (auto& e : w.events) if (e.n == n) return;  // still busy with the last one
            w.push(n, Tick);
        });
        return nullptr;
    });
    if (!n->timer->isActive() || n->timer->interval() != ms) n->timer->start(ms);
    a[0].i = take(w, n, Tick);
}
NATIVE("gui::key") {
    Win& w = win(c);
    QString k = QKeySequence(Q(a[0])).toString();
    if (k.isEmpty()) rtError(c, "gui.key: 모르는 키입니다: " + toStd(a[0]));
    node(c, "key", [](Node*) -> QWidget* { return nullptr; });
    w.nextKeys.push_back(k);
    a[0].i = !w.events.empty() && w.events.front().type == Key && w.events.front().key == k;
    if (a[0].i) { w.events.pop_front(); w.again = true; }
}
NATIVE("gui::progress") { static_cast<QProgressBar*>(node(c, "progress", [](Node*) -> QWidget* { return new QProgressBar; })->w)->setValue((int)a[0].i); }
NATIVE("gui::image") {
    Node* n = node(c, "image", [](Node*) -> QWidget* { return new QLabel; });
    if (QString s = Q(a[0]); s != n->shown) {
        QPixmap p(s);
        if (p.isNull()) rtError(c, "이미지를 열 수 없습니다: " + toStd(a[0]));
        n->shown = s;
        static_cast<QLabel*>(n->w)->setPixmap(p);
    }
}
NATIVE("gui::space") {
    Node* n = node(c, "space", [](Node*) -> QWidget* { return new QWidget; });
    int px = (int)a[0].i;
    if (px > 0) n->w->setFixedSize(px, px);
    else n->w->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}
NATIVE("gui::line") { node(c, "line", [](Node*) -> QWidget* { auto* f = new QFrame; f->setFrameShape(QFrame::HLine); f->setFrameShadow(QFrame::Sunken); return f; }); }

NATIVE("gui::__color") { last(c)->look.color = Q(a[0]); }
NATIVE("gui::__background") { last(c)->look.background = Q(a[0]); }
NATIVE("gui::__size") { last(c)->look.size = (int)a[0].i; }
NATIVE("gui::__bold") { last(c)->look.bold = a[0].i; }
NATIVE("gui::__width") { last(c)->look.width = (int)a[0].i; }
NATIVE("gui::__height") { last(c)->look.height = (int)a[0].i; }
NATIVE("gui::__tooltip") { last(c)->look.tooltip = Q(a[0]); }
NATIVE("gui::__enabled") { last(c)->look.enabled = a[0].i; }
NATIVE("gui::__align") {
    QString s = Q(a[0]);
    if (s != "left" && s != "center" && s != "right") rtError(c, "align은 \"left\", \"center\", \"right\" 중 하나입니다");
    last(c)->look.align = s;
}
NATIVE("gui::__gap") { last(c)->look.gap = (int)a[0].i; }
NATIVE("gui::__padding") { last(c)->look.padding = (int)a[0].i; }
NATIVE("gui::__password") { last(c)->look.password = a[0].i; }

static QWidget* parentWin() { return wins.empty() ? nullptr : wins.back().get(); }
NATIVE("gui::message") { app(); QMessageBox::information(parentWin(), "", Q(a[0])); }
NATIVE("gui::confirm") { app(); a[0].i = QMessageBox::question(parentWin(), "", Q(a[0])) == QMessageBox::Yes; }
NATIVE("gui::close") {
    if (wins.empty()) rtError(c, "열린 창이 없습니다");
    wins.back()->closed = true;
    wins.back()->loop.quit();
}
// For tests: what a user would do
NATIVE("gui::__press") {
    if (!wins.empty()) for (auto* b : wins.back()->findChildren<QAbstractButton*>()) if (b->text() == Q(a[0])) { b->click(); return; }
    rtError(c, "버튼이 없습니다: " + toStd(a[0]));
}
NATIVE("gui::__type") {
    QList<QLineEdit*> l;
    if (!wins.empty()) l = wins.back()->findChildren<QLineEdit*>();
    if (a[0].i < 0 || a[0].i >= l.size()) rtError(c, "입력 칸이 없습니다");
    auto* e = l[(int)a[0].i];
    QString s = Q(a[1]);
    bool enter = s.endsWith('\n');
    if (enter) s.chop(1);
    e->setText(s);
    emit e->textEdited(s);
    if (enter) emit e->returnPressed();
}
