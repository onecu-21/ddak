// C/C++ interop plugin: clang::Interpreter parses the headers, tells us expression types and compiles the wrappers.
#include "ffi.h"
#include "port.h"
#include <cstdlib>
#include <algorithm>
#include <memory>
#include <utility>
#include <cstring>
#include <clang/AST/ASTContext.h>
#include <clang/AST/Decl.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/Basic/DiagnosticOptions.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Interpreter/Interpreter.h>
#include <clang/Sema/Sema.h>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/Support/raw_ostream.h>
#include <iostream>

using namespace clang;

namespace {
// Remembers the first error of the current query.
struct FirstError : DiagnosticConsumer {
    std::string msg;
    void HandleDiagnostic(DiagnosticsEngine::Level l, const Diagnostic& d) override {
        DiagnosticConsumer::HandleDiagnostic(l, d);
        if (l < DiagnosticsEngine::Error || !msg.empty()) return;
        llvm::SmallString<256> b;
        d.FormatDiagnostic(b);
        msg = std::string(b);
    }
};
#ifdef __APPLE__
#define DDAK_DWARF_UNWIND
#endif
#ifdef DDAK_DWARF_UNWIND
// On macOS the compiler writes Apple's compact unwind tables, which this JIT does not register: a C++ exception would find
// no handler. Ask for DWARF tables as well.
struct DwarfInterpreter : Interpreter {
    static std::unique_ptr<llvm::orc::LLJITBuilder> builder() {
        llvm::orc::JITTargetMachineBuilder m{llvm::Triple(llvm::sys::getProcessTriple())};
        m.getOptions().MCOptions.EmitDwarfUnwind = llvm::EmitDwarfUnwindType::Always;
        auto b = std::make_unique<llvm::orc::LLJITBuilder>();
        b->setJITTargetMachineBuilder(std::move(m));
        return b;
    }
    DwarfInterpreter(std::unique_ptr<CompilerInstance> ci, llvm::Error& e) : Interpreter(std::move(ci), e, builder()) {}
};
#endif
struct Impl : FFI {
    std::unique_ptr<Interpreter> in;
    FirstError diag;
    int n = 0;

    explicit Impl(const std::string& dir) {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        IncrementalCompilerBuilder b;
        static std::vector<std::string> keep = {"-std=c++20", "-fsigned-char", "-w", "-O1", "-fno-strict-aliasing" /* clang 19.1.1 crashes while making TBAA data */, "-I" + (dir.empty() ? "." : dir), "-resource-dir", DDAK_CLANG_RESOURCE};
        if (auto own = exePath().parent_path() / "../lib/ddak/clang"; std::filesystem::exists(own)) keep.back() = own.string();  // a downloaded ddak
#if defined(__aarch64__) && defined(__linux__)
        keep.push_back("-mno-outline-atomics");  // the helpers are in a static library, out of reach of the JIT
#endif
#ifdef __APPLE__
        if (FILE* f = popen("xcrun --show-sdk-path 2>/dev/null", "r")) {
            char b[1024] = "";
            if (fgets(b, sizeof b, f)) { b[strcspn(b, "\n")] = 0; keep.push_back("-isysroot"); keep.push_back(b); }
            pclose(f);
        }
#endif
        std::vector<const char*> args;
        for (auto& s : keep) args.push_back(s.c_str());
        b.SetCompilerArgs(args);
        auto ci = b.CreateCpp();
        if (!ci) die(ci.takeError());
#ifdef DDAK_DWARF_UNWIND
        llvm::Error e = llvm::Error::success();
        in = std::make_unique<DwarfInterpreter>(std::move(*ci), e);
        if (e) die(std::move(e));
#else
        auto i = Interpreter::create(std::move(*ci));
        if (!i) die(i.takeError());
        in = std::move(*i);
#endif
        auto& d = diags();
        d.setClient(&diag, false);
        std::string err;
        if (!run(ffiPreamble, err)) { std::cerr << "C++ 연동 준비 실패: " << err << "\n"; exit(1); }
    }
    [[noreturn]] void die(llvm::Error e) { std::cerr << "clang 시작 실패: " << llvm::toString(std::move(e)) << "\n"; exit(1); }
    DiagnosticsEngine& diags() { return const_cast<CompilerInstance*>(in->getCompilerInstance())->getDiagnostics(); }
    std::string takeErr() { return std::exchange(diag.msg, ""); }
    bool run(const std::string& code, std::string& err) {
        diag.msg.clear();
        if (auto e = in->ParseAndExecute(code)) {
            std::string m = llvm::toString(std::move(e));
            err = takeErr();
            if (err.empty()) err = m;
            diags().Reset(true);
            return false;
        }
        return true;
    }
    bool include(const std::string& line, std::string& err) override { return run(line, err); }

    void classify(QualType q, FType& out, bool top = true) {
        ASTContext& C = in->getCompilerInstance()->getASTContext();
        q = q.getNonReferenceType().getCanonicalType().getUnqualifiedType();
        out = {};
        if (q->isVoidType()) { out.k = K::Void; return; }
        if (q->isBooleanType()) { out.k = K::Bool; return; }
        if (q->isSpecificBuiltinType(BuiltinType::Char_S)) { out.k = K::Char; return; }
        if (q->isIntegralOrEnumerationType()) {
            out.bits = (int)std::min<uint64_t>(64, C.getTypeSize(q));
            out.uns = q->isUnsignedIntegerOrEnumerationType() && !(q->isEnumeralType() && out.bits == 32);  // plain enums act as int
            out.k = out.bits == 8 ? K::Char : out.uns && out.bits == 64 ? K::ULong : K::Int;
            return;
        }
        if (q->isFloatingType()) { out.k = K::Double; out.bits = q->isSpecificBuiltinType(BuiltinType::Float) ? 32 : 64; return; }
        if (q->isNullPtrType()) { out.k = K::Null; return; }
        if (q->isArrayType()) q = C.getArrayDecayedType(q);
        if (auto* p = q->getAs<PointerType>())
            if (p->getPointeeType()->isSpecificBuiltinType(BuiltinType::Char_S)) { out.k = K::String; return; }
        PrintingPolicy pp(C.getLangOpts());
        pp.SuppressTagKeyword = true;
        pp.FullyQualifiedName = true;
        std::string name = q.getAsString(pp);
        if (auto* s = dyn_cast_or_null<ClassTemplateSpecializationDecl>(q->getAsCXXRecordDecl())) {
            std::string t = s->getQualifiedNameAsString();
            if (t == "std::basic_string" || t == "std::__cxx11::basic_string") {
                if (s->getTemplateArgs()[0].getAsType()->isSpecificBuiltinType(BuiltinType::Char_S)) { out.k = K::String; return; }
            }
            if (top && t == "std::vector") {
                FType e;
                classify(s->getTemplateArgs()[0].getAsType(), e, false);
                if (e.k == K::Bool || e.k == K::Char || e.k == K::Int || e.k == K::ULong || e.k == K::Double || e.k == K::String) { out.k = K::Vector; out.elem = e.k; out.bits = e.bits; out.uns = e.uns; return; }
            }
        }
        out.k = K::Foreign;
        out.name = name;
    }
    bool query(const std::string& type, FType& out, std::string& err) {
        diag.msg.clear();
        std::string id = "__ddak_t" + std::to_string(n++);
        auto r = in->Parse("using " + id + " = " + type + ";");
        if (!r) {
            llvm::consumeError(r.takeError());
            err = takeErr();
            diags().Reset(true);
            return false;
        }
        for (Decl* d : r->TUPart->decls())
            if (auto* t = dyn_cast<TypeAliasDecl>(d); t && t->getName() == id) { classify(t->getUnderlyingType(), out); return true; }
        err = "타입을 알 수 없습니다";
        return false;
    }
    bool probe(const std::string& e, FType& out, std::string& err) override { return query("decltype(" + e + ")", out, err); }
    bool probeType(const std::string& t, FType& out, std::string& err) override { return query(t, out, err); }
    bool compile(const std::string& src, int count, std::string& err) override {
        if (!run(src, err)) return false;
        for (int i = 0; i < count; i++) {
#ifdef __APPLE__
            auto a = in->getSymbolAddressFromLinkerName("_ddak_ffi_" + std::to_string(i));
#else
            auto a = in->getSymbolAddressFromLinkerName("ddak_ffi_" + std::to_string(i));
#endif
            if (!a) { err = llvm::toString(a.takeError()); return false; }
            static std::vector<std::string*> names;
            names.push_back(new std::string("ffi:" + std::to_string(i)));
            regNative(names.back()->c_str(), a->toPtr<Native>());
        }
        return true;
    }
};
}  // namespace

extern "C" FFI* ddak_ffi_create(const char* dir) { return new Impl(dir); }
