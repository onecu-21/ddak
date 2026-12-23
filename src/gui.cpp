// gui module on Qt Widgets. Loaded only when a program imports gui.
#include "runtime.h"
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QGridLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QSlider>
#include <QTimer>
#ifdef _WIN32
#include <windows.h>
#undef TEXT
#endif

static QApplication* app() {
    static int argc = 1;
    static char name[] = "ddak";
    static char* argv[] = {name, nullptr};
    static QApplication* a = nullptr;
    if (!a) {
        setlocale(LC_NUMERIC, "C");
#ifdef _WIN32
        // Next to the Qt of a downloaded ddak, also for programs made by `ddak build`
        wchar_t p[32768];
        if (DWORD n = GetModuleFileNameW(GetModuleHandleW(L"Qt6Core.dll"), p, 32768)) {
            QDir d = QFileInfo(QString::fromWCharArray(p, (int)n)).dir();
            if (d.cd("../lib/ddak/qt")) QCoreApplication::addLibraryPath(d.absolutePath());
        }
#endif
        a = new QApplication(argc, argv);
        a->setQuitOnLastWindowClosed(true);
        setlocale(LC_NUMERIC, "C");  // Qt switches to the user's locale, which would change number formats
    }
    return a;
}

// Event handlers are held by Qt objects the GC cannot see, so they live in uncollectable cells.
struct Handler {
    Slot* cell;
    explicit Handler(Slot f) : cell((Slot*)GC_MALLOC_UNCOLLECTABLE(sizeof(Slot))) { *cell = f; }
    void operator()(std::vector<Slot> args = {}) const { if (cell->p) callClosure(currentCtx(), *cell, args); }
};

class Win : public QWidget {
public:
    QVBoxLayout* box = new QVBoxLayout(this);
    std::function<void()> onClose;
    std::function<void(QString)> onKey;
    void closeEvent(QCloseEvent* e) override { if (onClose) onClose(); e->accept(); }
    void keyPressEvent(QKeyEvent* e) override {
        QString k = QKeySequence(e->key()).toString();
        if (onKey && !k.isEmpty()) onKey(k);
        QWidget::keyPressEvent(e);
    }
};
class Grid : public QWidget {
public:
    QGridLayout* g = new QGridLayout(this);
    int cols = 1, n = 0;
};

static QString Q(Slot s) { auto* x = (Str*)s.p; return QString::fromUtf8(x->data, x->len); }
static Slot S(const QString& q) { QByteArray b = q.toUtf8(); return SP(mkStr(b.data(), b.size())); }
#define W(T) ((T*)a[0].p)
#define TEXT(cls, T, get, set) \
    NATIVE_IMPL("gui::" #cls ".get_text", get_##cls) { a[0] = S(W(T)->get()); } \
    NATIVE_IMPL("gui::" #cls ".set_text", set_##cls) { W(T)->set(Q(a[1])); }

NATIVE("gui::message") { app(); QMessageBox::information(QApplication::activeWindow(), "", Q(a[0])); }
NATIVE("gui::timer") {
    app();
    auto* t = new QTimer(qApp);
    QObject::connect(t, &QTimer::timeout, [h = Handler(a[1])] { h(); });
    t->start((int)std::max<int64_t>(1, a[0].i));
}

// Widget: shared properties. Slot values are QWidget*, which is also the primary base of every class used here.
#define PROP_I(cls, T, name, getter, setter, cast) \
    NATIVE_IMPL("gui::" #cls ".get_" #name, get_##cls##name) { a[0] = SI(W(T)->getter()); } \
    NATIVE_IMPL("gui::" #cls ".set_" #name, set_##cls##name) { W(T)->setter((cast)a[1].i); }
PROP_I(Widget, QWidget, enabled, isEnabled, setEnabled, bool)
PROP_I(Widget, QWidget, visible, isVisible, setVisible, bool)
PROP_I(Widget, QWidget, width, width, setFixedWidth, int)
PROP_I(Widget, QWidget, height, height, setFixedHeight, int)
NATIVE("gui::Widget.get_tooltip") { a[0] = S(W(QWidget)->toolTip()); }
NATIVE("gui::Widget.set_tooltip") { W(QWidget)->setToolTip(Q(a[1])); }

NATIVE("gui::Window.init") {
    app();
    auto* w = new Win;
    w->setWindowTitle(Q(a[0]));
    w->resize(a[1].i > 0 ? (int)a[1].i : 400, a[2].i > 0 ? (int)a[2].i : 300);
    a[0].p = (QWidget*)w;
}
NATIVE("gui::Window.get_title") { a[0] = S(W(QWidget)->windowTitle()); }
NATIVE("gui::Window.set_title") { W(QWidget)->setWindowTitle(Q(a[1])); }
NATIVE("gui::Window.set_on_close") { static_cast<Win*>(W(QWidget))->onClose = [h = Handler(a[1])] { h(); }; }
NATIVE("gui::Window.set_on_key") { static_cast<Win*>(W(QWidget))->onKey = [h = Handler(a[1])](QString k) { h({S(k)}); }; }
NATIVE("gui::Window.add") { static_cast<Win*>(W(QWidget))->box->addWidget((QWidget*)a[1].p); }
NATIVE("gui::Window.show") { W(QWidget)->show(); }
NATIVE("gui::Window.close") { W(QWidget)->close(); }
NATIVE("gui::Window.run") {
    W(QWidget)->show();
    // Let goroutines run while the Qt event loop owns the thread.
    Goroutine* self = currentG();
    static bool nested = false;
    if (nested) rtError(c, "run()은 한 번만 호출하세요. 다른 창은 show()로 여세요");
    nested = true;
    QTimer t;
    QObject::connect(&t, &QTimer::timeout, [self] { if (currentG() == self) yieldNow(); });
    t.start(4);
    QApplication::exec();
    nested = false;
}

NATIVE("gui::Button.init") { app(); a[0].p = (QWidget*)new QPushButton(Q(a[0])); }
TEXT(Button, QPushButton, text, setText)
NATIVE("gui::Button.set_on_click") { W(QPushButton)->disconnect(SIGNAL(clicked(bool))); QObject::connect(W(QPushButton), &QPushButton::clicked, [h = Handler(a[1])] { h(); }); }
NATIVE("gui::Button.click") { W(QPushButton)->click(); }
NATIVE("gui::Label.init") { app(); auto* l = new QLabel(Q(a[0])); l->setTextFormat(Qt::PlainText); a[0].p = (QWidget*)l; }
TEXT(Label, QLabel, text, setText)
NATIVE("gui::Input.init") { app(); auto* l = new QLineEdit; l->setPlaceholderText(Q(a[0])); a[0].p = (QWidget*)l; }
TEXT(Input, QLineEdit, text, setText)
NATIVE("gui::Input.get_placeholder") { a[0] = S(W(QLineEdit)->placeholderText()); }
NATIVE("gui::Input.set_placeholder") { W(QLineEdit)->setPlaceholderText(Q(a[1])); }
NATIVE("gui::Input.get_password") { a[0] = SI(W(QLineEdit)->echoMode() == QLineEdit::Password); }
NATIVE("gui::Input.set_password") { W(QLineEdit)->setEchoMode(a[1].i ? QLineEdit::Password : QLineEdit::Normal); }
NATIVE("gui::Input.set_on_change") { W(QLineEdit)->disconnect(SIGNAL(textChanged(QString))); QObject::connect(W(QLineEdit), &QLineEdit::textChanged, [h = Handler(a[1])](const QString& s) { h({S(s)}); }); }
NATIVE("gui::Input.set_on_enter") { W(QLineEdit)->disconnect(SIGNAL(returnPressed())); QObject::connect(W(QLineEdit), &QLineEdit::returnPressed, [h = Handler(a[1])] { h(); }); }
NATIVE("gui::TextArea.init") { app(); a[0].p = (QWidget*)new QPlainTextEdit(Q(a[0])); }
TEXT(TextArea, QPlainTextEdit, toPlainText, setPlainText)
NATIVE("gui::TextArea.set_on_change") { W(QPlainTextEdit)->disconnect(SIGNAL(textChanged())); QObject::connect(W(QPlainTextEdit), &QPlainTextEdit::textChanged, [h = Handler(a[1])] { h(); }); }
NATIVE("gui::Checkbox.init") { app(); a[0].p = (QWidget*)new QCheckBox(Q(a[0])); }
TEXT(Checkbox, QCheckBox, text, setText)
PROP_I(Checkbox, QCheckBox, checked, isChecked, setChecked, bool)
NATIVE("gui::Checkbox.set_on_change") { W(QCheckBox)->disconnect(SIGNAL(toggled(bool))); QObject::connect(W(QCheckBox), &QCheckBox::toggled, [h = Handler(a[1])](bool b) { h({SI(b)}); }); }
NATIVE("gui::Select.init") {
    app();
    auto* s = new QComboBox;
    auto* v = (Vec*)a[0].p;
    for (int64_t i = 0; i < v->len; i++) s->addItem(Q(v->data[i]));
    a[0].p = (QWidget*)s;
}
TEXT(Select, QComboBox, currentText, setCurrentText)
PROP_I(Select, QComboBox, index, currentIndex, setCurrentIndex, int)
NATIVE("gui::Select.add_item") { W(QComboBox)->addItem(Q(a[1])); }
NATIVE("gui::Select.set_on_change") { W(QComboBox)->disconnect(SIGNAL(currentTextChanged(QString))); QObject::connect(W(QComboBox), &QComboBox::currentTextChanged, [h = Handler(a[1])](const QString& s) { h({S(s)}); }); }
NATIVE("gui::Slider.init") { app(); auto* s = new QSlider(Qt::Horizontal); s->setRange((int)a[0].i, a[1].i > a[0].i ? (int)a[1].i : 100); a[0].p = (QWidget*)s; }
PROP_I(Slider, QSlider, value, value, setValue, int)
NATIVE("gui::Slider.set_on_change") { W(QSlider)->disconnect(SIGNAL(valueChanged(int))); QObject::connect(W(QSlider), &QSlider::valueChanged, [h = Handler(a[1])](int v) { h({SI(v)}); }); }
NATIVE("gui::Progress.init") { app(); auto* p = new QProgressBar; p->setValue(0); a[0].p = (QWidget*)p; }
PROP_I(Progress, QProgressBar, value, value, setValue, int)
NATIVE("gui::Image.init") {
    app();
    QPixmap p(Q(a[0]));
    if (p.isNull()) rtError(c, "이미지를 열 수 없습니다: " + toStd(a[0]));
    auto* l = new QLabel;
    l->setPixmap(p);
    a[0].p = (QWidget*)l;
}
template <class L> static QWidget* lined() { app(); auto* w = new QWidget; auto* l = new L(w); l->setContentsMargins(0, 0, 0, 0); return w; }
NATIVE("gui::Row.init") { a[0].p = lined<QHBoxLayout>(); }
NATIVE("gui::Column.init") { a[0].p = lined<QVBoxLayout>(); }
NATIVE("gui::Row.add") { W(QWidget)->layout()->addWidget((QWidget*)a[1].p); }
NATIVE("gui::Column.add") { W(QWidget)->layout()->addWidget((QWidget*)a[1].p); }
NATIVE("gui::Grid.init") { app(); auto* g = new Grid; g->g->setContentsMargins(0, 0, 0, 0); g->cols = std::max<int>(1, (int)a[0].i); a[0].p = (QWidget*)g; }
NATIVE("gui::Grid.add") { auto* g = static_cast<Grid*>(W(QWidget)); g->g->addWidget((QWidget*)a[1].p, g->n / g->cols, g->n % g->cols); g->n++; }
