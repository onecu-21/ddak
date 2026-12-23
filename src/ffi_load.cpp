// Finds the clang plugin and holds the C++ glue shared by the interpreter and `ddak build`.
#include "ffi.h"
#include "port.h"
#include <cstdlib>
#include <filesystem>
#include <iostream>

#ifdef __APPLE__
static const char* const kLibExt = ".dylib";
#else
static const char* const kLibExt = ".so";
#endif

FFI* loadFFI(const std::vector<std::string>& links, const std::string& dir) {
    static FFI* ffi = nullptr;
    namespace fs = std::filesystem;
    for (auto& l : links) {
        std::string so = l.find('/') != std::string::npos ? (fs::path(dir) / l).string() : "lib" + l + kLibExt;
        void* h = openLib((fs::path(dir) / so).string());
        if (!h) h = openLib(so);
        for (int v = 9; !h && v >= 0; v--) h = openLib(so + "." + std::to_string(v));
        if (!h) { std::cerr << "라이브러리를 불러올 수 없습니다: " << l << "\n"; exit(1); }
    }
    if (ffi) return ffi;
    fs::path exe = exePath().parent_path();
    for (fs::path p : {exe / "libddak_clang.so", exe / "../lib/ddak/libddak_clang.so"}) {
        void* h = fs::exists(p) ? openLib(p.string()) : nullptr;
        if (!h) continue;
        auto make = (FFI * (*)(const char*)) libSymbol(h, "ddak_ffi_create");
        return ffi = make(dir.c_str());
    }
    std::cerr << libError() << "\n";
    return nullptr;
}

const char* ffiPreamble = R"CPP(
#include <string>
#include <vector>
#include <functional>
#include <sstream>
#include <type_traits>
#include <utility>
#include <new>
union DSlot { long long i; double d; void* p; };
extern "C" {
void* ddak_mkstr(const char*, unsigned long);
const char* ddak_strdata(void*, unsigned long*);
void* ddak_mkvec(int kind, unsigned long n, DSlot** data);
DSlot* ddak_vecdata(void*, unsigned long*);
void* ddak_object(unsigned long size, void (*destroy)(void*));
void ddak_keep(void* obj, void** what, int n);
void ddak_callback(DSlot fn, DSlot* args, int n, DSlot* out);
void ddak_exception(const char*);
}
template <class T> T& ddak_lv();
template <class T> T ddak_rv();
template <class T> struct DdakIsVec : std::false_type {};
template <class E> struct DdakIsVec<std::vector<E>> : std::true_type {};
template <class T> struct DdakPrimVec : std::false_type {};
template <class E> struct DdakPrimVec<std::vector<E>> : std::bool_constant<std::is_arithmetic_v<E> || std::is_same_v<E, std::string>> {};
template <class T> struct DdakIsFn : std::false_type {};
template <class R, class... A> struct DdakIsFn<std::function<R(A...)>> : std::true_type {};
template <class T> constexpr int ddak_kind() {
    return std::is_same_v<T, bool> ? 1 : std::is_same_v<T, char> ? 2 : std::is_floating_point_v<T> ? 4 : std::is_same_v<T, std::string> ? 5 : (std::is_signed_v<T> ? 100 : 200) + 8 * (int)sizeof(T);
}
template <class T> decltype(auto) ddak_from(DSlot& s);
template <class T> void ddak_ret(DSlot& s, T&& v);
template <class R, class... A> std::function<R(A...)> ddak_fn(DSlot f, std::function<R(A...)>*) {
    // The boxed slot keeps the closure visible to the garbage collector.
    DSlot* keep; ddak_mkvec(3, 1, &keep); *keep = f;
    void* holder = ddak_object(sizeof(DSlot), nullptr);
    *(DSlot*)holder = f;
    return [f, holder](A... a) -> R {
        DSlot in[sizeof...(A) + 1], out; int n = 0;
        ((ddak_ret(in[n++], std::forward<A>(a))), ...);
        ddak_callback(f, in, n, &out);
        if constexpr (!std::is_void_v<R>) return ddak_from<R>(out);
    };
}
template <class T> decltype(auto) ddak_from(DSlot& s) {
    if constexpr (std::is_floating_point_v<T>) return (T)s.d;
    else if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>) return (T)s.i;
    else if constexpr (std::is_pointer_v<T>) return (T)s.p;
    else if constexpr (std::is_same_v<T, std::string>) { unsigned long n; const char* p = ddak_strdata(s.p, &n); return std::string(p, n); }
    else if constexpr (DdakIsVec<T>::value) {
        unsigned long n; DSlot* d = ddak_vecdata(s.p, &n); T v; v.reserve(n);
        for (unsigned long i = 0; i < n; i++) v.push_back(ddak_from<typename T::value_type>(d[i]));
        return v;
    }
    else if constexpr (DdakIsFn<T>::value) return ddak_fn(s, (T*)nullptr);
    else return *(T*)s.p;
}
template <class T> void ddak_ret(DSlot& s, T&& v) {
    using U = std::remove_cv_t<std::remove_reference_t<T>>;
    if constexpr (std::is_floating_point_v<U>) s.d = v;
    else if constexpr (std::is_same_v<U, char*> || std::is_same_v<U, const char*>) s.p = ddak_mkstr(v ? v : "", v ? __builtin_strlen(v) : 0);
    else if constexpr (std::is_array_v<U>) ddak_ret(s, (const std::remove_extent_t<U>*)v);
    else if constexpr (std::is_arithmetic_v<U> || std::is_enum_v<U>) s.i = (long long)v;
    else if constexpr (std::is_pointer_v<U>) s.p = (void*)v;
    else if constexpr (std::is_same_v<U, std::nullptr_t>) s.p = nullptr;
    else if constexpr (std::is_same_v<U, std::string>) s.p = ddak_mkstr(v.data(), v.size());
    else if constexpr (DdakPrimVec<U>::value) {
        DSlot* d; void* o = ddak_mkvec(ddak_kind<typename U::value_type>(), v.size(), &d);
        s.p = o;
        for (unsigned long i = 0; i < v.size(); i++) ddak_ret(d[i], (typename U::value_type)v[i]);
    }
    else if constexpr (std::is_constructible_v<U, T&&>) {
        void* o = ddak_object(sizeof(U), [](void* p) { ((U*)p)->~U(); });
        new (o) U(std::forward<T>(v));
        s.p = o;
    }
    else s.p = (void*)&v;  // e.g. std::ostream&: refers to an object the library owns
}
template <class T> void ddak_back(DSlot& s, T&& v) {
    using U = std::remove_cv_t<std::remove_reference_t<T>>;
    if constexpr (std::is_arithmetic_v<U> || std::is_pointer_v<U> || std::is_same_v<U, std::string> || DdakIsVec<U>::value) ddak_ret(s, v);
}
template <class T> std::string ddak_str(const T& v) {
    if constexpr (requires(std::ostream& o) { o << v; }) { std::ostringstream o; o << v; return o.str(); }
    else return "<C++ 객체>";
}
)CPP";
