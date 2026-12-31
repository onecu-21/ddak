// python module: CPython inside the program. Nothing of Python is needed to build ddak: the library that belongs to
// the python3 of the user (or of the virtual environment that is active) is opened when the first import runs.
#include "port.h"
#include "runtime.h"
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace fs = std::filesystem;

namespace {

struct PyObject;  // opaque: only functions of the stable interface are used, so any Python 3 will do
struct PyThreadState;
#define PY_API(X) \
    X(void, Py_InitializeEx, (int)) X(PyThreadState*, PyEval_SaveThread, ()) X(void, PyEval_RestoreThread, (PyThreadState*)) \
    X(void, Py_IncRef, (PyObject*)) X(void, Py_DecRef, (PyObject*)) \
    X(PyObject*, PyErr_Occurred, ()) X(void, PyErr_Clear, ()) X(void, PyErr_Fetch, (PyObject**, PyObject**, PyObject**)) \
    X(void, PyErr_NormalizeException, (PyObject**, PyObject**, PyObject**)) X(int, PyErr_GivenExceptionMatches, (PyObject*, PyObject*)) \
    X(PyObject*, PyObject_GetAttr, (PyObject*, PyObject*)) X(int, PyObject_SetAttr, (PyObject*, PyObject*, PyObject*)) \
    X(PyObject*, PyObject_GetAttrString, (PyObject*, const char*)) X(PyObject*, PyObject_Call, (PyObject*, PyObject*, PyObject*)) \
    X(PyObject*, PyObject_GetItem, (PyObject*, PyObject*)) X(int, PyObject_SetItem, (PyObject*, PyObject*, PyObject*)) \
    X(PyObject*, PyObject_GetIter, (PyObject*)) X(PyObject*, PyIter_Next, (PyObject*)) \
    X(PyObject*, PyObject_Str, (PyObject*)) X(PyObject*, PyObject_Repr, (PyObject*)) X(int, PyObject_IsTrue, (PyObject*)) \
    X(PyObject*, PyObject_RichCompare, (PyObject*, PyObject*, int)) X(PyObject*, PyObject_Type, (PyObject*)) X(unsigned long, PyType_GetFlags, (PyObject*)) \
    X(PyObject*, PyTuple_New, (intptr_t)) X(int, PyTuple_SetItem, (PyObject*, intptr_t, PyObject*)) X(PyObject*, PySequence_List, (PyObject*)) \
    X(PyObject*, PyList_New, (intptr_t)) X(int, PyList_SetItem, (PyObject*, intptr_t, PyObject*)) X(intptr_t, PyList_Size, (PyObject*)) X(PyObject*, PyList_GetItem, (PyObject*, intptr_t)) \
    X(PyObject*, PyDict_New, ()) X(int, PyDict_SetItem, (PyObject*, PyObject*, PyObject*)) X(PyObject*, PyDict_GetItemString, (PyObject*, const char*)) \
    X(PyObject*, PySet_New, (PyObject*)) X(int, PySet_Add, (PyObject*, PyObject*)) X(PyObject*, PySlice_New, (PyObject*, PyObject*, PyObject*)) \
    X(PyObject*, PyLong_FromLongLong, (long long)) X(PyObject*, PyLong_FromUnsignedLongLong, (unsigned long long)) X(PyObject*, PyLong_FromString, (const char*, char**, int)) \
    X(long long, PyLong_AsLongLongAndOverflow, (PyObject*, int*)) X(PyObject*, PyNumber_Long, (PyObject*)) \
    X(PyObject*, PyFloat_FromDouble, (double)) X(double, PyFloat_AsDouble, (PyObject*)) X(PyObject*, PyBool_FromLong, (long)) \
    X(PyObject*, PyUnicode_DecodeUTF8, (const char*, intptr_t, const char*)) X(PyObject*, PyUnicode_AsEncodedString, (PyObject*, const char*, const char*)) \
    X(int, PyBytes_AsStringAndSize, (PyObject*, char**, intptr_t*)) X(PyObject*, Py_BuildValue, (const char*, ...)) \
    X(PyObject*, PyImport_ImportModule, (const char*)) X(PyObject*, PyImport_AddModule, (const char*)) X(PyObject*, PyModule_GetDict, (PyObject*)) \
    X(PyObject*, Py_CompileString, (const char*, const char*, int)) X(PyObject*, PyEval_EvalCode, (PyObject*, PyObject*, PyObject*)) \
    X(PyObject*, PyNumber_Negative, (PyObject*)) X(PyObject*, PyNumber_Positive, (PyObject*)) X(PyObject*, PyNumber_Invert, (PyObject*)) \
    PY_BINARY(X, Add) PY_BINARY(X, Subtract) PY_BINARY(X, Multiply) PY_BINARY(X, TrueDivide) PY_BINARY(X, Remainder) \
    PY_BINARY(X, And) PY_BINARY(X, Or) PY_BINARY(X, Xor) PY_BINARY(X, Lshift) PY_BINARY(X, Rshift)
#define PY_BINARY(X, n) X(PyObject*, PyNumber_##n, (PyObject*, PyObject*)) X(PyObject*, PyNumber_InPlace##n, (PyObject*, PyObject*))
#define X(ret, name, args) ret (*name) args = nullptr;
PY_API(X)
#undef X

struct Failed {};                        // Python raised an error, which it still holds
struct Refused { std::string msg; };     // an error of our own
[[noreturn]] void refuse(const std::string& m) { throw Refused{m}; }
PyObject* ok(PyObject* o) { if (!o) throw Failed(); return o; }
void ok(int r) { if (r < 0) throw Failed(); }

struct Ref {  // owns one reference
    PyObject* o;
    explicit Ref(PyObject* x) : o(ok(x)) {}
    Ref(Ref&& r) : o(std::exchange(r.o, nullptr)) {}
    Ref& operator=(Ref&& r) { std::swap(o, r.o); return *this; }
    Ref(const Ref&) = delete;
    ~Ref() { if (o) Py_DecRef(o); }
    operator PyObject*() const { return o; }
    PyObject* give() { return std::exchange(o, nullptr); }
};

// ---------- finding and starting Python ----------
PyObject *None, *helpers, *systemExit;
PyThreadState* idle = nullptr;           // set while no Python code runs, so that threads of Python can
std::string startError;

const char* const probe = R"(
import sys, os, sysconfig
v = '%d.%d' % sys.version_info[:2]
libs = []
if os.name == 'nt':
    import ctypes
    b = ctypes.create_unicode_buffer(4096)
    ctypes.windll.kernel32.GetModuleFileNameW(ctypes.c_void_p(sys.dllhandle), b, 4096)
    libs.append(b.value)
else:
    g = lambda k: str(sysconfig.get_config_var(k) or '')
    fw = g('PYTHONFRAMEWORKPREFIX')
    if fw: libs.append(os.path.join(fw, g('LDLIBRARY')))
    dirs = [g('LIBDIR'), os.path.join(sys.base_prefix, 'lib'), os.path.join(g('LIBDIR'), g('MULTIARCH')), g('LIBPL')]
    names = [g('INSTSONAME'), g('LDLIBRARY'), 'libpython' + v + sys.abiflags + '.so.1.0', 'libpython' + v + sys.abiflags + '.dylib']
    names = [n for n in names if '.so' in n or n.endswith('.dylib')]
    libs += [os.path.join(d, n) for d in dirs for n in names if d]
    libs = [l for l in libs if os.path.exists(l)] + names[:1] + ['libpython' + v + sys.abiflags + '.so.1.0']
home = sys.base_prefix if os.name == 'nt' else sys.base_prefix + ':' + sys.base_exec_prefix
info = dict(path=[p for p in sys.path if p], executable=sys.executable, prefix=sys.prefix, exec_prefix=sys.exec_prefix)
out = [v, home] + libs + ['', ascii(info)]
sys.stdout.buffer.write('\n'.join(out).encode('utf-8', 'surrogateescape'))
)";

// Runs right after Python started. `info` is what the probe found, `script` the folder and `argv` the arguments of the program.
const char* const boot = R"(
import sys, os, site, traceback
if not had_home: os.environ.pop('PYTHONHOME', None)
if not unbuffered: os.environ.pop('PYTHONUNBUFFERED', None)
sys.executable, sys.prefix, sys.exec_prefix = info['executable'], info['prefix'], info['exec_prefix']
known = set(sys.path)
for p in info['path']:
    if p not in known and p.endswith(('site-packages', 'dist-packages')): site.addsitedir(p)
sys.path[:] = [script] + info['path'] + [p for p in sys.path if p not in info['path'] and p not in known]
sys.argv = argv
for s in (sys.stdout, sys.stderr):
    try: s.reconfigure(encoding='utf-8', newline='\n')
    except Exception: pass

def describe(t, v, tb):
    text = ''.join(traceback.format_exception_only(t, v)).strip()
    if isinstance(v, SyntaxError): return '%s: %s' % (t.__name__, v)  # says where by itself
    where = [f for f in traceback.extract_tb(tb) if f.filename == '<python>' or f.filename.startswith(script + os.sep)]
    where = [f for f in where if 'site-packages' not in f.filename]
    if where: text += ' (%s:%d)' % (os.path.basename(where[-1].filename), where[-1].lineno)
    name = getattr(v, 'name', None)
    if isinstance(v, ModuleNotFoundError) and name and '.' not in name and name not in getattr(sys, 'stdlib_module_names', ()):
        pip = {'cv2': 'opencv-python', 'PIL': 'pillow', 'sklearn': 'scikit-learn', 'yaml': 'pyyaml', 'bs4': 'beautifulsoup4'}.get(name, name)
        text += '. 설치: "%s" -m pip install %s' % (sys.executable, pip)
    return text

def finish():
    import threading, atexit
    for f in (threading._shutdown, atexit._run_exitfuncs):
        try: f()
        except Exception: traceback.print_exc()
)";

std::string run(const std::string& exe) {
    std::string cmd = "\"" + exe + "\" -c \"exec(bytes.fromhex('";
    for (const char* p = probe; *p; p++) { char b[3]; snprintf(b, sizeof b, "%02x", (unsigned char)*p); cmd += b; }
    cmd += "'))\"";
#ifdef _WIN32
    FILE* f = _wpopen((L"\"" + fs::path(std::u8string((const char8_t*)cmd.c_str())).wstring() + L" 2>NUL\"").c_str(), L"rb");
#else
    FILE* f = popen((cmd + " 2>/dev/null").c_str(), "r");
#endif
    if (!f) return "";
    std::string out;
    char b[4096];
    for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) out.append(b, n);
#ifdef _WIN32
    return _pclose(f) ? "" : out;
#else
    return pclose(f) ? "" : out;
#endif
}
std::string pyQuote(const std::string& s) {
    std::string o = "bytes.fromhex('";
    for (unsigned char c : s) { char b[3]; snprintf(b, sizeof b, "%02x", c); o += b; }
    return o + "').decode('utf-8', 'surrogateescape')";
}
PyObject* text(const std::string& s) { return PyUnicode_DecodeUTF8(s.data(), (intptr_t)s.size(), "surrogateescape"); }

void open() {
    std::string found;
    if (const char* e = getenv("DDAK_PYTHON"); e && *e) {
        found = run(e);
        if (found.empty()) refuse("DDAK_PYTHON의 파이썬을 실행할 수 없습니다: " + std::string(e));
    }
    for (const char* n : {"python3", "python"}) if (found.empty()) found = run(n);
    if (found.empty()) refuse("파이썬을 찾을 수 없습니다. python3를 설치하거나, 환경 변수 DDAK_PYTHON에 파이썬의 경로를 적으세요");
    std::vector<std::string> lines(1);
    for (char c : found) if (c == '\n') lines.emplace_back(); else lines.back() += c;
    const std::string version = lines[0], home = lines[1], info = lines.back();
    void* lib = nullptr;
    std::string why;
    for (size_t i = 2; i + 2 < lines.size() && !lib; i++) if (!(lib = openLib(lines[i])) && why.empty()) why = libError();
    if (!lib) refuse("파이썬 " + version + "의 공유 라이브러리(libpython)를 열 수 없습니다. Debian, Ubuntu: sudo apt install libpython" + version + "-dev, 다른 파이썬을 쓰려면 환경 변수 DDAK_PYTHON (" + why + ")");
#define X(ret, name, args) if (!(name = (decltype(name))libSymbol(lib, #name))) refuse("파이썬 " + version + "은(는) 쓸 수 없습니다: " #name "이 없습니다");
    PY_API(X)
#undef X
    // What print writes must not stay in a buffer of Python: cout may be next, or the end of the program
    const char* u = getenv("PYTHONUNBUFFERED");
    const bool hadHome = getenv("PYTHONHOME"), unbuffered = u && *u;
    if (!unbuffered) setEnv("PYTHONUNBUFFERED", "1");
    if (!hadHome) setEnv("PYTHONHOME", home);
    Py_InitializeEx(0);
    // A script is run from its own folder; a program that was built has only itself
    fs::path self = fs::path(gArgs[0]).extension() == ".ddak" ? fs::absolute(gArgs[0]) : exePath();
    std::string code = "info = " + info + "\nhad_home = " + (hadHome ? "True" : "False") + "\nunbuffered = " + (unbuffered ? "True" : "False") + "\nscript = " + pyQuote(self.parent_path().string()) + "\nargv = [";
    for (auto& a : gArgs) code += pyQuote(a) + ", ";
    code += "]\n";
    None = Py_BuildValue("");
    helpers = PyDict_New();
    Ref builtins(PyImport_ImportModule("builtins")), key(text("__builtins__"));
    ok(PyDict_SetItem(helpers, key, builtins));
    Ref c(Py_CompileString((code + boot).c_str(), "<ddak>", 257));
    Ref r(PyEval_EvalCode(c, helpers, helpers));
    systemExit = Ref(PyObject_GetAttrString(builtins, "SystemExit")).give();
    // What python.exec and python.eval share
    PyObject* main = PyModule_GetDict(PyImport_AddModule("__main__"));
    ok(PyDict_SetItem(main, key, builtins));
}

std::string str(PyObject* o) {  // of a str or of bytes
    Ref b(PyType_GetFlags(Ref(PyObject_Type(o))) & 1ul << 27 ? (Py_IncRef(o), o) : PyUnicode_AsEncodedString(o, "utf-8", "surrogateescape"));
    char* p;
    intptr_t n;
    ok(PyBytes_AsStringAndSize(b, &p, &n));
    return std::string(p, (size_t)n);
}
void finish() {
    PyErr_Clear();
    try { Ref t(PyTuple_New(0)), r(PyObject_Call(PyDict_GetItemString(helpers, "finish"), t, nullptr)); } catch (Failed&) { PyErr_Clear(); }
}
std::string pending() {  // the text of the error Python holds; it is gone afterwards
    PyObject *t = nullptr, *v = nullptr, *tb = nullptr;
    PyErr_Fetch(&t, &v, &tb);
    if (!t) return "파이썬 에러";
    PyErr_NormalizeException(&t, &v, &tb);
    try {
        if (PyErr_GivenExceptionMatches(t, systemExit)) {  // sys.exit(3)
            Ref code(PyObject_GetAttrString(v, "code"));
            int rc = 0;
            if (code != None) {
                int over = 0;
                rc = (int)PyLong_AsLongLongAndOverflow(code, &over);
                if (PyErr_Occurred()) { PyErr_Clear(); fprintf(stderr, "%s\n", str(Ref(PyObject_Str(code))).c_str()); rc = 1; }
            }
            finish();
            rtFlush();
            fflush(nullptr);
            _exit(rc);
        }
        Ref a(PyTuple_New(3));
        PyObject* part[3] = {t, v, tb ? tb : None};
        for (int i = 0; i < 3; i++) { Py_IncRef(part[i]); PyTuple_SetItem(a, i, part[i]); }
        std::string s = "파이썬 " + str(Ref(PyObject_Call(PyDict_GetItemString(helpers, "describe"), a, nullptr)));
        for (auto* o : {t, v, tb}) if (o) Py_DecRef(o);
        return s;
    } catch (Failed&) { PyErr_Clear(); return "파이썬 에러"; }
}

// ---------- values ----------
// python.Value is a pointer to a Box, or nullptr for None. The garbage collector frees the box and with it the reference;
// it may do so in any thread, so the reference waits in `dead` until Python is entered again.
struct Box { PyObject* o; };
std::mutex deadLock;
std::vector<PyObject*> dead;
bool made = false;                       // boxes since the last collection
Slot box(PyObject* o) {                  // takes the reference
    auto* b = (Box*)GC_MALLOC_ATOMIC(sizeof(Box));
    b->o = o;
    GC_register_finalizer_no_order(b, [](void* p, void*) { std::lock_guard<std::mutex> l(deadLock); dead.push_back(((Box*)p)->o); }, nullptr, nullptr, nullptr);
    made = true;
    return SP(b);
}
PyObject* unbox(Slot s) { return s.p ? ((Box*)s.p)->o : None; }  // borrowed
// A box is tiny while the array behind it may be huge, so the collector would wait far too long by itself.
// This spends at most about a twentieth of the time on it.
void collect() {
    using clock = std::chrono::steady_clock;
    static clock::time_point last = clock::now();
    static clock::duration cost = std::chrono::milliseconds(1);
    auto now = clock::now();
    if (!made || now - last < cost * 20) return;
    made = false;
    GC_gcollect();
    GC_invoke_finalizers();
    last = clock::now();
    cost = last - now;
}

bool inPython = false;                   // on the stack of the thread already
// Python measures its own stack, so its code runs on that of the thread. An error becomes one of Ddak.
template <class F> void py(Ctx* c, bool runsCode, F f) {
    std::string err;
    bool failed = false;
    collect();
    if (runsCode) rtFlush();             // what cout wrote comes before what print writes
    auto body = [&] {
        try {
            if (!idle && !inPython) {
                if (startError.empty()) try { open(); } catch (Refused& r) { startError = r.msg; }
                if (!startError.empty()) refuse(startError);
            } else if (idle) PyEval_RestoreThread(std::exchange(idle, nullptr));
            inPython = true;
            std::vector<PyObject*> old;
            { std::lock_guard<std::mutex> l(deadLock); old.swap(dead); }
            for (auto* o : old) Py_DecRef(o);
            f();
        } catch (Failed&) { failed = true; err = pending(); }
        catch (Refused& r) { failed = true; err = r.msg; if (PyErr_Clear && inPython) PyErr_Clear(); }
        if (inPython) { inPython = false; idle = PyEval_SaveThread(); }
    };
    onMainStack(body);
    if (failed) rtError(c, err);
}

PyObject* toPy(Type* t, Slot s);  // a new reference
PyObject* jsonToPy(JsonVal* v) {
    switch (v->t) {
        case JsonVal::Null: Py_IncRef(None); return None;
        case JsonVal::Bool: return ok(PyBool_FromLong((long)v->i));
        case JsonVal::Num:
            if (v->s) return ok(PyLong_FromString(toStd(SP(v->s)).c_str(), nullptr, 10));
            return ok(v->isInt ? PyLong_FromLongLong(v->i) : PyFloat_FromDouble(v->d));
        case JsonVal::Str: return ok(text(toStd(SP(v->s))));
        case JsonVal::Arr: {
            Ref l(PyList_New((intptr_t)v->arr.size()));
            for (size_t i = 0; i < v->arr.size(); i++) ok(PyList_SetItem(l, (intptr_t)i, jsonToPy(v->arr[i])));
            return l.give();
        }
        case JsonVal::Obj: {
            Ref d(PyDict_New());
            for (auto& [k, x] : v->obj) { Ref a(text(toStd(SP(k)))), b(jsonToPy(x)); ok(PyDict_SetItem(d, a, b)); }
            return d.give();
        }
    }
    return nullptr;
}
bool isPair(Type* t) { return t->name.rfind("pair<", 0) == 0; }
PyObject* toPy(Type* t, Slot s) {
    switch (t->k) {
        case K::Bool: return ok(PyBool_FromLong(s.i != 0));
        case K::Char: if (t->uns) return ok(PyLong_FromLongLong(s.i)); return ok(text(std::string(1, (char)s.i)));
        case K::Int: case K::Enum: return ok(PyLong_FromLongLong(s.i));
        case K::ULong: return ok(PyLong_FromUnsignedLongLong((unsigned long long)s.i));
        case K::BigInt: return ok(PyLong_FromString(bigStr(s, 16).c_str(), nullptr, 16));
        case K::Double: return ok(PyFloat_FromDouble(s.d));
        case K::Number: { int64_t v; return ok(numIsInt(s, &v) ? PyLong_FromLongLong(v) : PyFloat_FromDouble(numToD(s))); }
        case K::String: return ok(text(toStd(s)));
        case K::Json: return jsonToPy((JsonVal*)s.p);
        case K::Vector: {
            auto* v = (Vec*)s.p;
            Ref l(PyList_New((intptr_t)v->len));
            for (int64_t i = 0; i < v->len; i++) ok(PyList_SetItem(l, (intptr_t)i, toPy(t->elem, v->data[i])));
            return l.give();
        }
        case K::Set: {
            Ref o(PySet_New(nullptr));
            onMap(s.p, [&](auto& m) { for (auto& kv : m) { Ref k(toPy(t->key, kv.first)); ok(PySet_Add(o, k)); } });
            return o.give();
        }
        case K::Map: {
            Ref o(PyDict_New());
            onMap(s.p, [&](auto& m) { for (auto& kv : m) { Ref k(toPy(t->key, kv.first)), v(toPy(t->elem, kv.second)); ok(PyDict_SetItem(o, k, v)); } });
            return o.give();
        }
        case K::Struct: {
            auto* x = (StructObj*)s.p;
            if (isPair(t)) {
                Ref p(PyTuple_New(2));
                for (int i = 0; i < 2; i++) ok(PyTuple_SetItem(p, i, toPy(t->fields[i], x->f[i])));
                return p.give();
            }
            Ref o(PyDict_New());
            for (size_t i = 0; i < t->fields.size(); i++) { Ref k(text(t->fieldNames[i])), v(toPy(t->fields[i], x->f[i])); ok(PyDict_SetItem(o, k, v)); }
            return o.give();
        }
        default: { PyObject* o = t->k == K::Native ? unbox(s) : None; Py_IncRef(o); return o; }
    }
}

enum { LongFlag = 1 << 24, ListFlag = 1 << 25, TupleFlag = 1 << 26, BytesFlag = 1 << 27, StrFlag = 1 << 28, DictFlag = 1 << 29 };
unsigned long flags(PyObject* o) { return PyType_GetFlags(Ref(PyObject_Type(o))); }
std::string typeName(PyObject* o) { return str(Ref(PyObject_GetAttrString(Ref(PyObject_Type(o)), "__name__"))); }
[[noreturn]] void mismatch(PyObject* o, Type* t) { refuse("파이썬 " + typeName(o) + "을(를) " + t->str() + "(으)로 바꿀 수 없습니다"); }
template <class F> void each(PyObject* o, F f) {
    Ref it(PyObject_GetIter(o));
    while (PyObject* x = PyIter_Next(it)) { Ref r(x); f(x); }
    if (PyErr_Occurred()) throw Failed();
}
Ref items(PyObject* o) { Ref f(PyObject_GetAttrString(o, "items")), t(PyTuple_New(0)); return Ref(PyObject_Call(f, t, nullptr)); }
Ref list(PyObject* o, size_t n) {
    Ref l(PySequence_List(o));
    size_t k = (size_t)PyList_Size(l);
    if (k != n) refuse("파이썬 값 " + std::to_string(k) + "개를 " + std::to_string(n) + "개로 나눌 수 없습니다");
    return l;
}
JsonVal* pyToJson(PyObject* o, int depth = 0) {
    auto* v = new (GC) JsonVal();
    unsigned long f = flags(o);
    if (depth > 200) refuse("json으로 바꾸기에는 너무 깊습니다");
    if (o == None) return v;
    if (f & StrFlag) { v->t = JsonVal::Str; v->s = mkStr(str(o)); return v; }
    if (f & LongFlag) {
        if (typeName(o) == "bool") { v->t = JsonVal::Bool; v->i = PyObject_IsTrue(o); return v; }
        int over = 0;
        v->t = JsonVal::Num;
        v->i = PyLong_AsLongLongAndOverflow(o, &over);
        v->isInt = !over;
        v->d = over ? PyFloat_AsDouble(o) : (double)v->i;
        if (PyErr_Occurred()) throw Failed();
        if (over) { v->i = 0; v->s = mkStr(str(Ref(PyObject_Str(o)))); }
        return v;
    }
    if (f & DictFlag) {
        v->t = JsonVal::Obj;
        each(items(o), [&](PyObject* kv) { Ref l(list(kv, 2)); Str* k = mkStr(str(Ref(PyObject_Str(PyList_GetItem(l, 0))))); v->obj.push_back({k, pyToJson(PyList_GetItem(l, 1), depth + 1)}); });
        return v;
    }
    if (f & (ListFlag | TupleFlag)) { v->t = JsonVal::Arr; each(o, [&](PyObject* x) { v->arr.push_back(pyToJson(x, depth + 1)); }); return v; }
    if (typeName(o) == "float") { v->t = JsonVal::Num; v->d = PyFloat_AsDouble(o); return v; }
    if (PyObject* m = PyObject_GetAttrString(o, "tolist")) {  // arrays and numbers of NumPy, tensors
        Ref g(m), t(PyTuple_New(0)), l(PyObject_Call(g, t, nullptr));
        return pyToJson(l, depth + 1);
    }
    PyErr_Clear();
    refuse("파이썬 " + typeName(o) + "을(를) json으로 바꿀 수 없습니다");
}
Slot fromPy(Type* t, PyObject* o) {
    unsigned long f = flags(o);
    if (t->k != K::Bool && t->k != K::Json && t->k != K::Native && o == None) mismatch(o, t);
    switch (t->k) {
        case K::Native: Py_IncRef(o); return box(o);
        case K::Json: return SP(pyToJson(o));
        case K::Bool: { int r = PyObject_IsTrue(o); ok(r); return SI(r); }
        case K::Double: {
            if (f & (StrFlag | BytesFlag)) mismatch(o, t);
            double d = PyFloat_AsDouble(o);
            if (PyErr_Occurred()) throw Failed();
            return SD(t->bits == 32 ? (float)d : d);
        }
        case K::Char: if (!t->uns && f & StrFlag) { std::string s = str(o); if (s.size() != 1) refuse("파이썬 문자열 \"" + s + "\"은(는) char 하나가 아닙니다"); return SI(s[0]); }
            [[fallthrough]];
        case K::Int: case K::ULong: case K::BigInt: case K::Number: {
            if (f & (StrFlag | BytesFlag)) mismatch(o, t);
            if (t->k == K::Number && !(f & LongFlag)) {
                double d = PyFloat_AsDouble(o);
                if (PyErr_Occurred()) throw Failed();
                return numFromD(d);
            }
            Ref n(PyNumber_Long(o));  // drops a fraction, as (int)x does
            int over = 0;
            int64_t v = PyLong_AsLongLongAndOverflow(n, &over);
            if (PyErr_Occurred()) throw Failed();
            if (t->k == K::BigInt && !over) return bigFrom(v, false);
            if (t->k == K::Number && !over) return numFromI(v, false);
            if (over || (t->k == K::ULong ? v < 0 : wrapInt(v, t->wrap()) != v)) {
                Slot b;
                std::string s = str(Ref(PyObject_Str(n)));
                if (t->k == K::Number) { if (numParse(s, &b)) return b; }
                else if (bigParse(s, &b)) { if (t->k == K::BigInt) return b; if (t->k == K::ULong && bigToI(b, t, &v)) return SI(v); }
                refuse("파이썬 숫자 " + s + "은(는) " + t->str() + " 범위를 벗어났습니다");
            }
            return SI(v);
        }
        case K::String: if (!(f & (StrFlag | BytesFlag))) refuse("파이썬 " + typeName(o) + "은(는) 문자열이 아닙니다. to_string(...)을 쓰세요"); return SP(mkStr(str(o)));
        case K::Vector: { Vec* v = mkVec(t, 0); each(o, [&](PyObject* x) { vecPush(v, fromPy(t->elem, x)); }); return SP(v); }
        case K::Set: { Slot s = defaultVal(t); each(o, [&](PyObject* x) { Slot k = fromPy(t->key, x); onMap(s.p, [&](auto& m) { m.emplace(k, SI(0)); }); }); return s; }
        case K::Map: {
            Slot s = defaultVal(t);
            each(items(o), [&](PyObject* kv) {
                Ref l(list(kv, 2));
                Slot k = fromPy(t->key, PyList_GetItem(l, 0)), v = fromPy(t->elem, PyList_GetItem(l, 1));
                onMap(s.p, [&](auto& m) { m[k] = v; });
            });
            return s;
        }
        case K::Struct: {
            Slot s = defaultVal(t);
            auto* x = (StructObj*)s.p;
            if (isPair(t)) { Ref l(list(o, 2)); for (int i = 0; i < 2; i++) x->f[i] = fromPy(t->fields[i], PyList_GetItem(l, i)); return s; }
            for (size_t i = 0; i < t->fields.size(); i++) {  // a dict may leave out members, an object has them as attributes
                const char* n = t->fieldNames[i].c_str();
                if (f & DictFlag) { if (PyObject* v = PyDict_GetItemString(o, n)) x->f[i] = fromPy(t->fields[i], v); }
                else x->f[i] = fromPy(t->fields[i], Ref(PyObject_GetAttrString(o, n)));
            }
            return s;
        }
        default: mismatch(o, t);
    }
}
Type* typeAt(Ctx* c, Slot s) { return c->prog->types[s.i]; }
Ref arg(Ctx* c, Slot* a) { return Ref(toPy(typeAt(c, a[1]), a[0])); }  // a value and its type

std::string shown(Slot s, bool nested) {
    std::string out;
    py(currentCtx(), false, [&] { out = str(Ref((nested ? PyObject_Repr : PyObject_Str)(unbox(s)))); });
    return out;
}
bool same(Slot a, Slot b) {
    bool r = false;
    py(currentCtx(), false, [&] { int t = PyObject_IsTrue(Ref(PyObject_RichCompare(unbox(a), unbox(b), 2))); ok(t); r = t; });
    return r;
}
void atExit() {
    if (!idle) return;
    PyEval_RestoreThread(std::exchange(idle, nullptr));
    finish();
}
struct Hooks { Hooks() { gPython = {shown, same, atExit}; } } hooks;

PyObject* import(const std::string& name) { return ok(PyImport_ImportModule(name.c_str())); }
Ref code(const std::string& s, bool value) {
    PyObject* d = PyModule_GetDict(ok(PyImport_AddModule("__main__")));
    Ref c(Py_CompileString(s.c_str(), "<python>", value ? 258 : 257));
    return Ref(PyEval_EvalCode(c, d, d));
}
}  // namespace

// ---------- called by compiled programs ----------
NATIVE("python::__import") {  // import a.b as x, or import a.b, which makes a known
    std::string n = toStd(a[0]);
    py(c, true, [&] {
        Ref m(import(n));
        a[0] = box(a[1].i ? import(n.substr(0, n.find('.'))) : m.give());
    });
}
NATIVE("python::__from") {
    std::string m = toStd(a[0]), n = toStd(a[1]);
    py(c, true, [&] {
        Ref mod(import(m));
        PyObject* v = PyObject_GetAttrString(mod, n.c_str());
        if (!v) {  // a module inside the package, else the first error
            PyObject *t, *e, *tb;
            PyErr_Fetch(&t, &e, &tb);
            if (!(v = PyImport_ImportModule((m + "." + n).c_str()))) { PyErr_Clear(); refuse("파이썬 '" + m + "'에 '" + n + "'이(가) 없습니다"); }
            for (auto* o : {t, e, tb}) if (o) Py_DecRef(o);
        }
        a[0] = box(v);
    });
}
NATIVE("python::eval") { std::string s = toStd(a[0]); py(c, true, [&] { a[0] = box(code(s, true).give()); }); }
NATIVE("python::exec") { std::string s = toStd(a[0]); py(c, true, [&] { code(s, false); }); }
NATIVE("python::version") {
    py(c, false, [&] { Ref m(import("platform")), f(PyObject_GetAttrString(m, "python_version")), t(PyTuple_New(0)); a[0] = SP(mkStr(str(Ref(PyObject_Call(f, t, nullptr))))); });
}
NATIVE("python::__of") { py(c, false, [&] { a[0] = box(arg(c, a).give()); }); }
NATIVE("python::__to") { py(c, false, [&] { a[0] = fromPy(typeAt(c, a[1]), unbox(a[0])); }); }
NATIVE("python::__attr") { py(c, false, [&] { Ref n(text(toStd(a[1]))); a[0] = box(ok(PyObject_GetAttr(unbox(a[0]), n))); }); }
NATIVE("python::__setattr") { py(c, false, [&] { Ref n(text(toStd(a[1]))); ok(PyObject_SetAttr(unbox(a[0]), n, unbox(a[2]))); }); }
NATIVE("python::__item") { py(c, false, [&] { a[0] = box(ok(PyObject_GetItem(unbox(a[0]), unbox(a[1])))); }); }
NATIVE("python::__setitem") { py(c, false, [&] { ok(PyObject_SetItem(unbox(a[0]), unbox(a[1]), unbox(a[2]))); }); }
// object, name of the method or nullptr, number of arguments, number of named ones; then value, type ...; then name, value, type ...
NATIVE("python::__call") {
    py(c, true, [&] {
        PyObject* o = unbox(a[0]);
        Py_IncRef(o);
        Ref f(o);
        if (a[1].p) { Ref n(text(toStd(a[1]))); f = Ref(PyObject_GetAttr(f, n)); }
        const int64_t n = a[2].i, k = a[3].i;
        Slot* x = a + 4;
        Ref args(PyTuple_New((intptr_t)n));
        for (int64_t i = 0; i < n; i++, x += 2) ok(PyTuple_SetItem(args, (intptr_t)i, arg(c, x).give()));
        if (!k) { a[0] = box(ok(PyObject_Call(f, args, nullptr))); return; }
        Ref named(PyDict_New());
        for (int64_t i = 0; i < k; i++, x += 3) { Ref key(text(toStd(x[0]))), v(arg(c, x + 1)); ok(PyDict_SetItem(named, key, v)); }
        a[0] = box(ok(PyObject_Call(f, args, named)));
    });
}
NATIVE("python::__op") {  // number of the operator (compiler.cpp has the same list), left value and type, right value and type
    using Bin = PyObject* (*)(PyObject*, PyObject*);
    py(c, false, [&] {
        const Bin plain[] = {PyNumber_Add, PyNumber_Subtract, PyNumber_Multiply, PyNumber_TrueDivide, PyNumber_Remainder, PyNumber_And, PyNumber_Or, PyNumber_Xor, PyNumber_Lshift, PyNumber_Rshift};
        const Bin place[] = {PyNumber_InPlaceAdd, PyNumber_InPlaceSubtract, PyNumber_InPlaceMultiply, PyNumber_InPlaceTrueDivide, PyNumber_InPlaceRemainder, PyNumber_InPlaceAnd, PyNumber_InPlaceOr, PyNumber_InPlaceXor, PyNumber_InPlaceLshift, PyNumber_InPlaceRshift};
        int64_t op = a[0].i;
        Ref x(arg(c, a + 1)), y(arg(c, a + 3));
        a[0] = box(ok(op >= 32 ? PyObject_RichCompare(x, y, (int)op - 32) : (op >= 16 ? place[op - 16] : plain[op])(x, y)));
    });
}
NATIVE("python::__unary") { py(c, false, [&] { a[0] = box(ok((a[1].i == '-' ? PyNumber_Negative : a[1].i == '~' ? PyNumber_Invert : PyNumber_Positive)(unbox(a[0])))); }); }
NATIVE("python::__isnone") { py(c, false, [&] { a[0].i = unbox(a[0]) == None; }); }
NATIVE("python::__list") {  // tuple or not, count, then value, type ...
    py(c, false, [&] {
        const int64_t n = a[1].i;
        Ref l(a[0].i ? PyTuple_New((intptr_t)n) : PyList_New((intptr_t)n));
        for (int64_t i = 0; i < n; i++) ok((a[0].i ? PyTuple_SetItem : PyList_SetItem)(l, (intptr_t)i, arg(c, a + 2 + 2 * i).give()));
        a[0] = box(l.give());
    });
}
NATIVE("python::__dict") {  // count, then key, type, value, type ...
    py(c, false, [&] {
        Ref d(PyDict_New());
        for (int64_t i = 0; i < a[0].i; i++) { Ref k(arg(c, a + 1 + 4 * i)), v(arg(c, a + 3 + 4 * i)); ok(PyDict_SetItem(d, k, v)); }
        a[0] = box(d.give());
    });
}
NATIVE("python::__slice") { py(c, false, [&] { Ref x(arg(c, a)), y(arg(c, a + 2)), z(arg(c, a + 4)); a[0] = box(ok(PySlice_New(x, y, z))); }); }
NATIVE("python::__iter") { py(c, false, [&] { a[0] = box(ok(PyObject_GetIter(unbox(a[0])))); }); }
NATIVE("python::__next") {  // nullptr at the end; None is a box here
    py(c, true, [&] {
        PyObject* x = PyIter_Next(unbox(a[0]));
        if (!x && PyErr_Occurred()) throw Failed();
        a[0] = x ? box(x) : SP(nullptr);
    });
}
NATIVE("python::__unpack") { py(c, false, [&] { a[0] = box(list(unbox(a[0]), (size_t)a[1].i).give()); }); }
NATIVE("python::__part") {  // of what __unpack made, or nullptr when it failed
    if (a[0].p) py(c, false, [&] { PyObject* o = PyList_GetItem(unbox(a[0]), (intptr_t)a[1].i); Py_IncRef(ok(o)); a[0] = box(o); });
}
