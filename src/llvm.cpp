// Bytecode -> LLVM IR. The same translation serves the JIT (ORC) and `ddak build`.
// Simple operations are inlined; everything else calls the VM's helper table, so all modes behave the same.
#include "backend.h"
#include "port.h"
#include <cstdlib>
#include <algorithm>
#include <memory>
#include <utility>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/MDBuilder.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/Config/llvm-config.h>
#include <climits>
#include <filesystem>
#include <fstream>
#include <iostream>

void ddakJitSymbols(void (*def)(void*, const char*, void*), void* u);

using namespace llvm;
namespace fs = std::filesystem;

namespace {

struct Gen {
    LLVMContext& X;
    Module& M;
    Program* P;
    IRBuilder<> B;
    IntegerType *i64, *i8;
    llvm::Type *f64, *ptr, *vd;
    FunctionCallee callIdx, errFn;
    GlobalVariable* table;
    std::vector<llvm::Function*> fns;

    Gen(Module& m, Program* p) : X(m.getContext()), M(m), P(p), B(X) {
        i64 = B.getInt64Ty(); i8 = B.getInt8Ty(); f64 = B.getDoubleTy(); ptr = B.getPtrTy(); vd = B.getVoidTy();
        callIdx = M.getOrInsertFunction("ddak_call_idx", vd, ptr, i64, ptr);
        AttrBuilder ab(X);
        ab.addAttribute(Attribute::NoReturn).addAttribute(Attribute::Cold);
        errFn = M.getOrInsertFunction("ddak_err", AttributeList().addFnAttributes(X, ab), vd, ptr, i64, i64, i64);
        table = new GlobalVariable(M, ArrayType::get(ptr, OP_COUNT), false, GlobalValue::ExternalLinkage, nullptr, "helperTable");
        for (size_t i = 0; i < P->funcs.size(); i++)
            fns.push_back(llvm::Function::Create(FunctionType::get(vd, {ptr, ptr}, false), GlobalValue::ExternalLinkage, "ddak_f" + std::to_string(i), M));
        for (size_t i = 0; i < P->funcs.size(); i++) gen(i);
    }

    ::Function* F;
    llvm::Function* L;
    Value *C, *R;
    std::vector<bool> mem;
    std::vector<AllocaInst*> loc;

    // Registers that helpers or callees reach through memory; the rest become SSA values.
    void classify() {
        mem.assign(F->nregs + 4, false);
        auto m = [&](int64_t r) { if (r >= 0 && r < (int64_t)mem.size()) mem[r] = true; };
        auto range = [&](int64_t r, int64_t n) { for (int64_t i = 0; i < n; i++) m(r + i); };
        for (auto& i : F->code) switch (i.op) {
            case OP_ADDR: m(i.b); break;
            case OP_CALL: range(i.a, std::max(1, P->funcs[i.imm]->nparams)); break;
            case OP_CALLNAT: range(i.a, std::max(1, i.b)); break;
            case OP_TRYNAT: range(i.a, std::max(1, i.b)); m(i.c); break;
            case OP_CALLV: range(i.a, std::max(1, i.c)); m(i.b); break;
            case OP_SPAWN: range(i.a, i.c); m(i.b); break;
            case OP_CLOSURE: case OP_NEWSTRUCT: case OP_NEWVEC: range(i.b, i.c); m(i.a); break;
            case OP_SELECT: range(i.a, std::max(2, 2 * i.c)); break;
            case OP_VECGET: case OP_VECADDR: case OP_SGETC: case OP_SSETC: case OP_FIELD: case OP_FIELDADDR:
            case OP_GLOBAL: case OP_DIVI: case OP_MODI: case OP_DIVU: case OP_MODU: case OP_NULLCHK: break;
            case OP_PRINT: m(i.a); m(i.b < 0 ? -i.b - 1 : -1); break;
            case OP_ENDL: m(i.b < 0 ? -i.b - 1 : -1); break;
            default: if (i.op >= OP_FIRST_HELPER) { m(i.a); m(i.b); m(i.c); }
        }
    }
    Value* slot(int64_t r) { return B.CreateConstInBoundsGEP1_64(i64, R, r); }
    Value* get(int r) { return mem[r] ? B.CreateLoad(i64, slot(r)) : B.CreateLoad(i64, loc[r]); }
    void set(int r, Value* v) {
        if (v->getType()->isIntegerTy(1)) v = B.CreateZExt(v, i64);
        else if (v->getType()->isDoubleTy()) v = B.CreateBitCast(v, i64);
        else if (v->getType()->isPointerTy()) v = B.CreatePtrToInt(v, i64);
        B.CreateStore(v, mem[r] ? slot(r) : loc[r]);
    }
    Value* wrap(Value* v, int64_t code) {
        if (!code) return v;
        auto* t = B.getIntNTy((unsigned)std::abs(code));
        v = B.CreateTrunc(v, t);
        return code < 0 ? B.CreateSExt(v, i64) : B.CreateZExt(v, i64);
    }
    Value* getF(int r) { return B.CreateBitCast(get(r), f64); }
    Value* getP(int r) { return B.CreateIntToPtr(get(r), ptr); }
    Value* field(Value* p, int64_t off, llvm::Type* t) { return B.CreateLoad(t, B.CreateConstInBoundsGEP1_64(i8, p, off)); }
    void where(const Instr& i) {
        B.CreateStore(B.getInt64(i.line), B.CreateConstInBoundsGEP1_64(i8, C, offsetof(Ctx, line)));
        B.CreateStore(B.getInt64(i.file), B.CreateConstInBoundsGEP1_64(i8, C, offsetof(Ctx, file)));
    }
    // if (ok) continue; else report runtime error `kind` with two values
    void guard(Value* ok, const Instr& i, int kind, Value* x, Value* y) {
        auto* good = BasicBlock::Create(X, "", L);
        auto* bad = BasicBlock::Create(X, "", L);
        B.CreateCondBr(ok, good, bad);
        B.SetInsertPoint(bad);
        where(i);
        B.CreateCall(errFn, {C, B.getInt64(kind), x, y});
        B.CreateUnreachable();
        B.SetInsertPoint(good);
    }
    void gen(size_t fi) {
        F = P->funcs[fi];
        L = fns[fi];
        L->addFnAttr(Attribute::NoUnwind);
        C = L->getArg(0);
        R = L->getArg(1);
        L->addParamAttr(0, Attribute::NoAlias);
        classify();
        auto* entry = BasicBlock::Create(X, "", L);
        B.SetInsertPoint(entry);
        loc.assign(mem.size(), nullptr);
        for (size_t r = 0; r < mem.size(); r++) if (!mem[r]) {
            loc[r] = B.CreateAlloca(i64);
            B.CreateStore((int)r < F->nparams ? (Value*)B.CreateLoad(i64, slot(r)) : B.getInt64(0), loc[r]);
        }
        size_t n = F->code.size();
        std::vector<BasicBlock*> bb(n + 1);
        for (auto& i : F->code) if (i.op == OP_JMP || i.op == OP_JZ || i.op == OP_JNZ) if (!bb[i.imm]) bb[i.imm] = BasicBlock::Create(X, "", L);
        bool open = true;
        for (size_t k = 0; k < n; k++) {
            if (bb[k]) { if (open) B.CreateBr(bb[k]); B.SetInsertPoint(bb[k]); open = true; }
            else if (!open) continue;
            open = instr(F->code[k], bb, k);
        }
        if (bb[n]) { if (open) B.CreateBr(bb[n]); B.SetInsertPoint(bb[n]); open = true; }
        if (open) B.CreateRetVoid();
    }
    bool instr(const Instr& i, std::vector<BasicBlock*>& bb, size_t k) {
        auto next = [&](Value* cond, bool jumpIfTrue) {
            auto* go = BasicBlock::Create(X, "", L);
            B.CreateCondBr(cond, jumpIfTrue ? bb[i.imm] : go, jumpIfTrue ? go : bb[i.imm]);
            B.SetInsertPoint(go);
        };
        switch (i.op) {
            case OP_NOP: break;
            case OP_CONSTI: set(i.a, B.getInt64(i.imm)); break;
            case OP_MOV: set(i.a, get(i.b)); break;
            case OP_ADDI: set(i.a, B.CreateAdd(get(i.b), get(i.c))); break;
            case OP_SUBI: set(i.a, B.CreateSub(get(i.b), get(i.c))); break;
            case OP_MULI: set(i.a, B.CreateMul(get(i.b), get(i.c))); break;
            case OP_ADDF: set(i.a, B.CreateFAdd(getF(i.b), getF(i.c))); break;
            case OP_SUBF: set(i.a, B.CreateFSub(getF(i.b), getF(i.c))); break;
            case OP_MULF: set(i.a, B.CreateFMul(getF(i.b), getF(i.c))); break;
            case OP_DIVF: set(i.a, B.CreateFDiv(getF(i.b), getF(i.c))); break;
            case OP_EQI: set(i.a, B.CreateICmpEQ(get(i.b), get(i.c))); break;
            case OP_NEI: set(i.a, B.CreateICmpNE(get(i.b), get(i.c))); break;
            case OP_LTI: set(i.a, B.CreateICmpSLT(get(i.b), get(i.c))); break;
            case OP_LEI: set(i.a, B.CreateICmpSLE(get(i.b), get(i.c))); break;
            case OP_EQF: set(i.a, B.CreateFCmpOEQ(getF(i.b), getF(i.c))); break;
            case OP_NEF: set(i.a, B.CreateFCmpUNE(getF(i.b), getF(i.c))); break;
            case OP_LTF: set(i.a, B.CreateFCmpOLT(getF(i.b), getF(i.c))); break;
            case OP_LEF: set(i.a, B.CreateFCmpOLE(getF(i.b), getF(i.c))); break;
            case OP_NOT: set(i.a, B.CreateICmpEQ(get(i.b), B.getInt64(0))); break;
            case OP_NEGI: set(i.a, B.CreateNeg(get(i.b))); break;
            case OP_NEGF: set(i.a, B.CreateFNeg(getF(i.b))); break;
            case OP_ANDI: set(i.a, B.CreateAnd(get(i.b), get(i.c))); break;
            case OP_ORI: set(i.a, B.CreateOr(get(i.b), get(i.c))); break;
            case OP_XORI: set(i.a, B.CreateXor(get(i.b), get(i.c))); break;
            case OP_SHLI: set(i.a, B.CreateShl(get(i.b), B.CreateAnd(get(i.c), 63))); break;
            case OP_SHRI: set(i.a, B.CreateAShr(get(i.b), B.CreateAnd(get(i.c), 63))); break;
            case OP_INVI: set(i.a, B.CreateNot(get(i.b))); break;
            case OP_I2F: set(i.a, B.CreateSIToFP(get(i.b), f64)); break;
            case OP_F2I: {
                auto* t = i.imm == 1 ? B.getInt32Ty() : i64;
                Value* v = B.CreateIntrinsic(Intrinsic::fptosi_sat, {t, f64}, {getF(i.b)});
                if (i.imm == 2)  // unsigned 64-bit: only values from 2^63 up need the unsigned conversion
                    v = B.CreateSelect(B.CreateFCmpOGE(getF(i.b), ConstantFP::get(f64, 9223372036854775808.0)), B.CreateIntrinsic(Intrinsic::fptoui_sat, {i64, f64}, {getF(i.b)}), v);
                set(i.a, B.CreateSExt(v, i64));
                break;
            }
            case OP_ADDW: set(i.a, wrap(B.CreateAdd(get(i.b), get(i.c)), -32)); break;
            case OP_SUBW: set(i.a, wrap(B.CreateSub(get(i.b), get(i.c)), -32)); break;
            case OP_MULW: set(i.a, wrap(B.CreateMul(get(i.b), get(i.c)), -32)); break;
            case OP_INCW: set(i.a, wrap(B.CreateAdd(get(i.a), B.getInt64(i.imm)), -32)); break;
            case OP_WRAP: set(i.a, wrap(get(i.b), i.imm)); break;
            case OP_LTU: set(i.a, B.CreateICmpULT(get(i.b), get(i.c))); break;
            case OP_LEU: set(i.a, B.CreateICmpULE(get(i.b), get(i.c))); break;
            case OP_SHRU: set(i.a, B.CreateLShr(get(i.b), B.CreateAnd(get(i.c), 63))); break;
            case OP_U2F: set(i.a, B.CreateUIToFP(get(i.b), f64)); break;
            case OP_F32: set(i.a, B.CreateFPExt(B.CreateFPTrunc(getF(i.b), B.getFloatTy()), f64)); break;
            case OP_JMP: B.CreateBr(bb[i.imm]); return false;
            case OP_JZ: next(B.CreateICmpEQ(get(i.a), B.getInt64(0)), true); break;
            case OP_JNZ: next(B.CreateICmpNE(get(i.a), B.getInt64(0)), true); break;
            case OP_LOAD: set(i.a, B.CreateLoad(i64, getP(i.b))); break;
            case OP_STORE: B.CreateStore(get(i.b), getP(i.a)); break;
            case OP_ADDR: set(i.a, slot(i.b)); break;
            case OP_INC: set(i.a, B.CreateAdd(get(i.a), B.getInt64(i.imm))); break;
            case OP_LEN: set(i.a, field(getP(i.b), i.imm, i64)); break;
            case OP_RET:
                if (!mem[0]) B.CreateStore(B.CreateLoad(i64, loc[0]), slot(0));
                B.CreateRetVoid();
                return false;
            case OP_CALL: call(i); break;
            case OP_GLOBAL: set(i.a, B.CreateConstInBoundsGEP1_64(i64, field(C, offsetof(Ctx, globals), ptr), i.imm)); break;
            case OP_DIVI: case OP_MODI: {
                Value *x = get(i.b), *y = get(i.c), *z = B.getInt64(0);
                bool div = i.op == OP_DIVI;
                guard(B.CreateICmpNE(y, z), i, div ? 0 : 1, z, z);
                Value* neg = B.CreateICmpEQ(y, B.getInt64(-1));
                Value* safe = B.CreateSelect(neg, B.getInt64(1), y);
                set(i.a, B.CreateSelect(neg, div ? B.CreateNeg(x) : z, div ? B.CreateSDiv(x, safe) : B.CreateSRem(x, safe)));
                break;
            }
            case OP_DIVU: case OP_MODU: {
                Value *x = get(i.b), *y = get(i.c), *z = B.getInt64(0);
                bool div = i.op == OP_DIVU;
                guard(B.CreateICmpNE(y, z), i, div ? 0 : 1, z, z);
                set(i.a, div ? B.CreateUDiv(x, y) : B.CreateURem(x, y));
                break;
            }
            case OP_NULLCHK: guard(B.CreateICmpNE(get(i.a), B.getInt64(0)), i, 2, B.getInt64(0), B.getInt64(0)); break;
            case OP_FIELD: case OP_FIELDADDR: {
                Value* o = get(i.b);
                guard(B.CreateICmpNE(o, B.getInt64(0)), i, 2, B.getInt64(0), B.getInt64(0));
                Value* p = B.CreateConstInBoundsGEP1_64(i8, B.CreateIntToPtr(o, ptr), offsetof(StructObj, f) + 8 * i.imm);
                set(i.a, i.op == OP_FIELD ? (Value*)B.CreateLoad(i64, p) : p);
                break;
            }
            case OP_VECGET: case OP_VECADDR: {
                Value *v = getP(i.b), *x = get(i.c), *n = field(v, offsetof(Vec, len), i64);
                guard(B.CreateICmpULT(x, n), i, 3, x, n);
                Value* p = B.CreateInBoundsGEP(i64, field(v, offsetof(Vec, data), ptr), x);
                set(i.a, i.op == OP_VECGET ? (Value*)B.CreateLoad(i64, p) : p);
                break;
            }
            case OP_SGETC: case OP_SSETC: {
                bool g = i.op == OP_SGETC;
                Value *s = getP(g ? i.b : i.a), *x = get(g ? i.c : i.b), *n = field(s, offsetof(Str, len), i64);
                guard(B.CreateICmpULT(x, n), i, 3, x, n);
                Value* p = B.CreateInBoundsGEP(i8, field(s, offsetof(Str, data), ptr), x);
                if (g) set(i.a, B.CreateSExt(B.CreateLoad(i8, p), i64));
                else B.CreateStore(B.CreateTrunc(get(i.c), i8), p);
                break;
            }
            default: {
                where(i);
                Value* h = B.CreateLoad(ptr, B.CreateConstInBoundsGEP2_64(table->getValueType(), table, 0, i.op));
                B.CreateCall(FunctionType::get(vd, {ptr, ptr, i64, i64, i64, i64}, false), h,
                             {C, R, B.getInt64(i.a), B.getInt64(i.b), B.getInt64(i.c), B.getInt64(i.imm)});
            }
        }
        (void)k;
        return true;
    }
    void call(const Instr& i) {
        ::Function* t = P->funcs[i.imm];
        where(i);
        Value* args = slot(i.a);
        if (t->memo) { B.CreateCall(callIdx, {C, B.getInt64(i.imm), args}); return; }
        auto* fast = BasicBlock::Create(X, "", L);
        auto* slow = BasicBlock::Create(X, "", L);
        auto* done = BasicBlock::Create(X, "", L);
        Value* end = B.CreateConstInBoundsGEP1_64(i64, args, t->nregs + 80);
        Value* sp = B.CreateIntrinsic(Intrinsic::frameaddress, {ptr}, {B.getInt32(0)});
        Value* ok = B.CreateAnd(B.CreateICmpULE(end, field(C, offsetof(Ctx, regsEnd), ptr)),
                                B.CreateICmpUGE(sp, field(C, offsetof(Ctx, stackLimit), ptr)));
        MDBuilder md(X);
        B.CreateCondBr(ok, fast, slow, md.createBranchWeights(1000, 1));
        B.SetInsertPoint(fast);
        B.CreateCall(fns[i.imm], {C, args});
        B.CreateBr(done);
        B.SetInsertPoint(slow);
        B.CreateCall(callIdx, {C, B.getInt64(i.imm), args});
        B.CreateBr(done);
        B.SetInsertPoint(done);
    }
};

void optimize(Module& M, TargetMachine* TM) {
    LoopAnalysisManager LAM;
    FunctionAnalysisManager FAM;
    CGSCCAnalysisManager CAM;
    ModuleAnalysisManager MAM;
    PassBuilder PB(TM);
    PB.registerModuleAnalyses(MAM);
    PB.registerCGSCCAnalyses(CAM);
    PB.registerFunctionAnalyses(FAM);
    PB.registerLoopAnalyses(LAM);
    PB.crossRegisterProxies(LAM, FAM, CAM, MAM);
    PB.buildPerModuleDefaultPipeline(OptimizationLevel::O2).run(M, MAM);
}

std::unique_ptr<orc::LLJIT> jit;
bool jitTried = false;

// The whole program is compiled at the first hot function, so calls between functions are direct.
void compileAll(::Function* f) {
    if (!jitTried) {
        jitTried = true;
        auto ctx = std::make_unique<LLVMContext>();
        auto mod = std::make_unique<Module>("ddak", *ctx);
        auto die = [](Error e) { std::cerr << "JIT를 쓸 수 없어 VM으로 계속합니다: " << toString(std::move(e)) << "\n"; };
        auto jtmb = orc::JITTargetMachineBuilder::detectHost();
        if (!jtmb) { die(jtmb.takeError()); goto out; }
#ifdef _WIN32
        jtmb->setCodeModel(CodeModel::Large);  // the runtime may be further than 2 GB away
#endif
        auto tm = jtmb->createTargetMachine();
        if (!tm) { die(tm.takeError()); goto out; }
        mod->setDataLayout((*tm)->createDataLayout());
#if LLVM_VERSION_MAJOR >= 21
        mod->setTargetTriple((*tm)->getTargetTriple());
#else
        mod->setTargetTriple((*tm)->getTargetTriple().str());
#endif
        Gen g(*mod, gProg);
        if (verifyModule(*mod, &errs())) { std::cerr << "내부 오류: 잘못된 LLVM IR\n"; goto out; }
        optimize(*mod, tm->get());
        auto j = orc::LLJITBuilder().setJITTargetMachineBuilder(*jtmb).create();
        if (!j) { die(j.takeError()); goto out; }
        orc::SymbolMap syms;
        auto& es = (*j)->getExecutionSession();
        auto def = [&](const char* n, void* p) { syms[(*j)->mangleAndIntern(n)] = {orc::ExecutorAddr::fromPtr(p), JITSymbolFlags::Exported}; };
        auto cb = [](void* c, const char* n, void* p) { (*(decltype(def)*)c)(n, p); };
        ddakJitSymbols(cb, &def);
        (void)es;
        if (auto e = (*j)->getMainJITDylib().define(orc::absoluteSymbols(syms))) { die(std::move(e)); goto out; }
        if (auto e = (*j)->addIRModule(orc::ThreadSafeModule(std::move(mod), std::move(ctx)))) { die(std::move(e)); goto out; }
        for (size_t i = 0; i < gProg->funcs.size(); i++) {
            auto a = (*j)->lookup("ddak_f" + std::to_string(i));
            if (!a) { die(a.takeError()); goto out; }
            gProg->funcs[i]->native = a->toPtr<Code>();
        }
        jit = std::move(*j);
    }
out:
    if (!f->native) f->jitFailed = true;
}

}  // namespace

void enableJit() {
    InitializeNativeTarget();
    InitializeNativeTargetAsmPrinter();
    gJitHook = compileAll;
}

int buildNative(Compiled& c, const std::string& outArg) {
    InitializeNativeTarget();
    InitializeNativeTargetAsmPrinter();
    std::string out = outArg.empty() ? fs::path(gArgs[0]).stem().string() : outArg;
    std::error_code ec;
    if (fs::exists(out, ec) && fs::equivalent(out, gArgs[0], ec)) { std::cerr << "출력 파일이 소스와 같습니다\n"; return 1; }
    LLVMContext ctx;
    Module mod("ddak", ctx);
    std::string triple = sys::getDefaultTargetTriple(), err;
#if LLVM_VERSION_MAJOR >= 22
    Triple tt(triple);
#else
    std::string tt = triple;
#endif
    auto* target = TargetRegistry::lookupTarget(tt, err);
    if (!target) { std::cerr << err << "\n"; return 1; }
    TargetOptions opts;
    std::string features;
#if defined(__riscv) && defined(__riscv_float_abi_double)
    features = "+m,+a,+f,+d,+c";  // what Linux distributions are built for; the default has no floating point
    opts.MCOptions.ABIName = "lp64d";
#endif
    std::unique_ptr<TargetMachine> tm(target->createTargetMachine(tt, "", features, opts, Reloc::PIC_));
    mod.setDataLayout(tm->createDataLayout());
#if LLVM_VERSION_MAJOR >= 21
    mod.setTargetTriple(Triple(triple));
#else
    mod.setTargetTriple(triple);
#endif
    Gen g(mod, c.prog);
    // main(argc, argv) { return ddak_aot_main(argc, argv, blob, size, functions); }
    auto& B = g.B;
    auto* blob = B.CreateGlobalString(serialize(*c.prog), "", 0, &mod, false);
    std::vector<Constant*> fp(g.fns.begin(), g.fns.end());
    auto* at = ArrayType::get(g.ptr, fp.size());
    auto* tab = new GlobalVariable(mod, at, true, GlobalValue::PrivateLinkage, ConstantArray::get(at, fp));
    auto* i32 = B.getInt32Ty();
    auto start = mod.getOrInsertFunction("ddak_aot_main", i32, i32, g.ptr, g.ptr, g.i64, g.ptr);
    auto* mainF = llvm::Function::Create(FunctionType::get(i32, {i32, g.ptr}, false), GlobalValue::ExternalLinkage, "main", mod);
    B.SetInsertPoint(BasicBlock::Create(ctx, "", mainF));
    B.CreateRet(B.CreateCall(start, {mainF->getArg(0), mainF->getArg(1), blob, B.getInt64(serialize(*c.prog).size()), tab}));
    if (verifyModule(mod, &errs())) { std::cerr << "내부 오류: 잘못된 LLVM IR\n"; return 1; }
    optimize(mod, tm.get());
    fs::path dir = makeTempDir();
    if (dir.empty()) { std::cerr << "임시 폴더를 만들 수 없습니다\n"; return 1; }
    struct Clean { fs::path d; ~Clean() { std::error_code e; fs::remove_all(d, e); } } clean{dir};
    std::string obj = (dir / "main.o").string();
    {
        raw_fd_ostream os(obj, ec, sys::fs::OF_None);
        legacy::PassManager pm;
        if (ec || tm->addPassesToEmitFile(pm, os, nullptr, CodeGenFileType::ObjectFile)) { std::cerr << "오브젝트 파일을 만들 수 없습니다\n"; return 1; }
        pm.run(mod);
    }
    fs::path exe = exePath().parent_path();
    fs::path lib = fs::exists(exe / "libddakrt.a") ? exe : exe / "../lib/ddak";
#ifdef __APPLE__
    std::vector<std::string> cmd = {"c++", "-o", out, obj};
#elif defined(_WIN32) && defined(__aarch64__)
    std::vector<std::string> cmd = {"clang++", "-o", out, obj};  // there is no gcc there
#else
    std::vector<std::string> cmd = {"g++", "-o", out, obj};
#endif
    if (c.ffiCount) {
        std::string src = (dir / "ffi.cpp").string(), o = (dir / "ffi.o").string();
        std::ofstream f(src);
        f << c.prog->ffiSource << "extern \"C\" void ddak_reg_native(const char*, void (*)(void*, DSlot*));\nstatic struct DdakReg { DdakReg() {\n";
        for (int i = 0; i < c.ffiCount; i++) f << "  ddak_reg_native(\"ffi:" << i << "\", ddak_ffi_" << i << ");\n";
        f << "} } ddakReg;\n";
        f.close();
        if (runCommand({"clang++", "-std=c++20", "-fsigned-char", "-O2", "-w", "-fPIC", "-I", fs::absolute(gArgs[0]).parent_path().string(), "-c", src, "-o", o})) return 1;
        cmd.push_back(o);
    }
#ifdef __APPLE__
    cmd.push_back("-Wl,-force_load," + (lib / "libddakrt.a").string());
#else
    cmd.insert(cmd.end(), {"-Wl,--whole-archive", (lib / "libddakrt.a").string(), "-Wl,--no-whole-archive"});
#endif
#ifdef _WIN32
    if (auto& m = c.prog->modules; std::find(m.begin(), m.end(), "qt") != m.end() || std::find(m.begin(), m.end(), "gui") != m.end()) {
        cmd.insert(cmd.end(), {"-mwindows", "-Wl,--whole-archive", (lib / "libddakqt.a").string(), "-Wl,--no-whole-archive"});
        for (std::string n : {"Qt6Widgets", "Qt6Gui", "Qt6Core"}) cmd.push_back(fs::exists(exe / (n + ".dll")) ? (exe / (n + ".dll")).string() : "-l" + n);
    }
#endif
    std::string here = fs::absolute(gArgs[0]).parent_path().string();
    for (auto& l : c.prog->links) {
        if (l.find('/') != std::string::npos) { cmd.push_back(fs::absolute(fs::path(here) / l).string()); continue; }
        cmd.push_back("-L" + here);
        cmd.push_back("-l" + l);
    }
    // A downloaded ddak carries its libraries; otherwise use the ones of the system.
#ifdef _WIN32
    fs::path shipped = exe;
#else
    fs::path shipped = lib;
#endif
    for (std::string n : {"gc", "gmp", "curl", "crypto", "sqlite3"}) {
        std::string found;
        for (auto& x : fs::directory_iterator(shipped, ec)) {
            std::string f = x.path().filename().string();
            if (f.rfind("lib" + n, 0) == 0 && f.size() > n.size() + 3 && (f[n.size() + 3] == '.' || f[n.size() + 3] == '-') && x.path().extension() != ".a") found = x.path().string();
        }
        cmd.push_back(found.empty() ? "-l" + n : found);
    }
    std::string home = fs::weakly_canonical(lib).string();
#if defined(_WIN32)
    cmd.push_back("-lws2_32");
#elif defined(__APPLE__)
    if (fs::exists("/opt/homebrew/lib")) cmd.push_back("-L/opt/homebrew/lib");
    cmd.push_back("-Wl,-rpath," + home);
#else
    for (std::string s : {"-rdynamic", "-ldl"}) cmd.push_back(s);
    cmd.push_back("-Wl,--disable-new-dtags,-rpath," + home + ",-rpath-link," + home);
#endif
    int rc = runCommand(cmd);
    if (!rc) std::cerr << "만들었습니다: " << out << "\n";
    return rc;
}
