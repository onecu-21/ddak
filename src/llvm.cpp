// Bytecode -> LLVM IR. The same translation serves the JIT (ORC) and `ddak build`.
// `ddak build` translates the whole program at once. The JIT takes the functions that turned out to be hot, together
// with what they call, and works on a thread of its own while the VM goes on.
// Simple operations are inlined; everything else calls the VM's helper table, so all modes behave the same.
#include "backend.h"
#include "port.h"
#include <cstdlib>
#include <algorithm>
#include <map>
#include <memory>
#include <unordered_map>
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
#include <llvm/ADT/SetVector.h>
#include <llvm/Transforms/InstCombine/InstCombine.h>
#include <llvm/Transforms/Scalar/EarlyCSE.h>
#include <llvm/Transforms/Scalar/GVN.h>
#include <llvm/Transforms/Scalar/LICM.h>
#include <llvm/Transforms/Scalar/SROA.h>
#include <llvm/Transforms/Scalar/SimplifyCFG.h>
#include <llvm/Transforms/Utils/BasicBlockUtils.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/Config/llvm-config.h>
#include <climits>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <llvm/Support/thread.h>
#include <mutex>
#include <optional>
#include <filesystem>
#include <fstream>
#include <iostream>

void ddakJitSymbols(void (*def)(void*, const char*, void*), void* u);

using namespace llvm;
namespace fs = std::filesystem;

namespace {

// What a CALLV called so far; see Instr
int64_t seenAt(const Instr& i) { return std::atomic_ref<int64_t>(const_cast<Instr&>(i).imm).load(std::memory_order_relaxed); }

struct Gen {
    LLVMContext& X;
    Module& M;
    Program* P;
    IRBuilder<> B;
    IntegerType *i64, *i8;
    llvm::Type *f64, *ptr, *vd;
    FunctionCallee callIdx, errFn, newFn;
    GlobalVariable* table;
    std::vector<llvm::Function*> fns;     // i64 (Ctx*, registers, arguments...); null when not in this module
    MDNode *tHead, *tSlot, *tChar, *tCtx;  // kinds of memory that never overlap

    Gen(Module& m, Program* p) : X(m.getContext()), M(m), P(p), B(X), fns(p->funcs.size()) {
        i64 = B.getInt64Ty(); i8 = B.getInt8Ty(); f64 = B.getDoubleTy(); ptr = B.getPtrTy(); vd = B.getVoidTy();
        callIdx = M.getOrInsertFunction("ddak_call_idx", vd, ptr, i64, ptr);
        AttrBuilder ab(X);
        ab.addAttribute(Attribute::NoReturn).addAttribute(Attribute::Cold);
        errFn = M.getOrInsertFunction("ddak_err", AttributeList().addFnAttributes(X, ab), vd, ptr, i64, i64, i64);
        table = new GlobalVariable(M, ArrayType::get(ptr, OP_COUNT), false, GlobalValue::ExternalLinkage, nullptr, "helperTable");
        AttrBuilder nb(X), nr(X);
        nb.addAttribute(Attribute::NoUnwind).addMemoryAttr(MemoryEffects::inaccessibleMemOnly());
        nr.addAttribute(Attribute::NoAlias).addAttribute(Attribute::NonNull);
        newFn = M.getOrInsertFunction("ddak_new", AttributeList().addFnAttributes(X, nb).addRetAttributes(X, nr), ptr, i64, i64);
        MDBuilder md(X);
        auto* root = md.createTBAARoot("ddak");
        auto kind = [&](const char* n) { auto* t = md.createTBAAScalarTypeNode(n, root); return md.createTBAAStructTagNode(t, t, 0); };
        tHead = kind("header");  // length and data of a Vec or Str
        tSlot = kind("slot");    // registers, elements, fields, globals
        tChar = kind("char");
        tCtx = kind("ctx");
    }
    void add(const std::vector<int>& which) {
        for (int i : which) {
            std::vector<llvm::Type*> ps(2 + P->funcs[i]->nparams, i64);
            ps[0] = ps[1] = ptr;
            fns[i] = llvm::Function::Create(FunctionType::get(i64, ps, false), GlobalValue::InternalLinkage, "f" + std::to_string(i), M);
        }
        for (int i : which) gen(i, fns[i], -1);
    }
    // void (Ctx*, registers), as the runtime calls it
    llvm::Function* outer(const std::string& name) {
        auto* f = llvm::Function::Create(FunctionType::get(vd, {ptr, ptr}, false), GlobalValue::ExternalLinkage, name, M);
        f->addFnAttr(Attribute::NoUnwind);
        return f;
    }
    llvm::Function* entry(int i, const std::string& name) {
        L = outer(name);
        C = L->getArg(0);
        R = L->getArg(1);
        B.SetInsertPoint(BasicBlock::Create(X, "", L));
        std::vector<Value*> args{C, R};
        for (int k = 0; k < P->funcs[i]->nparams; k++) args.push_back(load(slot(k), tSlot));
        store(B.CreateCall(fns[i], args), slot(0), tSlot);
        B.CreateRetVoid();
        return L;
    }
    // Takes over a call that the VM is in the middle of
    void loopEntry(int i, int64_t pc, const std::string& name) { gen(i, outer(name), pc); }
    Value* load(Value* p, MDNode* kind, llvm::Type* t = nullptr) {
        auto* l = B.CreateLoad(t ? t : i64, p);
        l->setMetadata(LLVMContext::MD_tbaa, kind);
        return l;
    }
    void store(Value* v, Value* p, MDNode* kind) { B.CreateStore(v, p)->setMetadata(LLVMContext::MD_tbaa, kind); }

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
            case OP_CALL: break;
            case OP_CALLNAT: if (!inlined(P->natives[i.imm])) range(i.a, std::max(1, i.b)); break;
            case OP_TRYNAT: range(i.a, std::max(1, i.b)); m(i.c); break;
            case OP_CALLV: break;
            case OP_SPAWN: range(i.a, i.c); m(i.b); break;
            case OP_NEWSTRUCT: if (!plainNew(i)) { range(i.b, i.c); m(i.a); } break;
            case OP_CLOSURE: case OP_NEWVEC: range(i.b, i.c); m(i.a); break;
            case OP_SELECT: range(i.a, std::max(2, 2 * i.c)); break;
            case OP_VECGET: case OP_VECADDR: case OP_SGETC: case OP_SSETC: case OP_FIELD: case OP_FIELDADDR:
            case OP_GLOBAL: case OP_DIVI: case OP_MODI: case OP_DIVU: case OP_MODU: case OP_NULLCHK: break;
            case OP_APPEND: if (!i.imm) { m(i.a); m(i.b); } break;
            case OP_PRINT: m(i.a); m(i.b < 0 ? -i.b - 1 : -1); break;
            case OP_ENDL: m(i.b < 0 ? -i.b - 1 : -1); break;
            // Operands that a helper does not use are 0, which must not drag register 0 into memory
            case OP_NORETURN: break;
            case OP_CONSTS: case OP_DEFAULT: case OP_EOFCHK: case OP_NEWWG: case OP_NEWMUTEX: case OP_WATCH: case OP_TRACE: m(i.a); break;
            case OP_COPY: if (!plainCopy(i)) { m(i.a); m(i.b); } break;
            case OP_TOSTR: case OP_BOX: case OP_ITERMAP: case OP_JSON2T: case OP_T2JSON: case OP_NEWCHAN: case OP_SEND: case OP_READ:
            case OP_EXAMPLE: m(i.a); m(i.b); break;
            default: if (i.op >= OP_FIRST_HELPER) { m(i.a); m(i.b); m(i.c); }
        }
    }
    Value* slot(int64_t r) { return B.CreateConstInBoundsGEP1_64(i64, R, r); }
    Value* get(int r) { return mem[r] ? load(slot(r), tSlot) : B.CreateLoad(i64, loc[r]); }
    void set(int r, Value* v) {
        if (v->getType()->isIntegerTy(1)) v = B.CreateZExt(v, i64);
        else if (v->getType()->isDoubleTy()) v = B.CreateBitCast(v, i64);
        else if (v->getType()->isPointerTy()) v = B.CreatePtrToInt(v, i64);
        if (mem[r]) store(v, slot(r), tSlot);
        else B.CreateStore(v, loc[r]);
    }
    Value* wrap(Value* v, int64_t code) {
        if (!code) return v;
        auto* t = B.getIntNTy((unsigned)std::abs(code));
        v = B.CreateTrunc(v, t);
        return code < 0 ? B.CreateSExt(v, i64) : B.CreateZExt(v, i64);
    }
    Value* getF(int r) { return B.CreateBitCast(get(r), f64); }
    Value* getP(int r) { return B.CreateIntToPtr(get(r), ptr); }
    Value* field(Value* p, int64_t off, llvm::Type* t, MDNode* kind) { return load(B.CreateConstInBoundsGEP1_64(i8, p, off), kind, t); }
    void where(const Instr& i) {
        store(B.getInt64(i.line), B.CreateConstInBoundsGEP1_64(i8, C, offsetof(Ctx, line)), tCtx);
        store(B.getInt64(i.file), B.CreateConstInBoundsGEP1_64(i8, C, offsetof(Ctx, file)), tCtx);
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
    // from: where to start, or -1 for a function called with its arguments
    void gen(size_t fi, llvm::Function* into, int64_t from) {
        F = P->funcs[fi];
        L = into;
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
            // The registers of the VM; there is no more than nregs of them
            Value* v = from >= 0 ? (int)r < F->nregs ? load(slot(r), tSlot) : B.getInt64(0)
                                 : (int)r < F->nparams ? (Value*)L->getArg(2 + r) : B.getInt64(0);
            B.CreateStore(v, loc[r]);
        } else if (from < 0 && (int)r < F->nparams) store(L->getArg(2 + r), slot(r), tSlot);
        // Entering a function in the middle of an inner loop would give the loops around it two entries, and LLVM
        // optimizes only loops with one. So the code that runs until the inner loop is left, and then until the next
        // one around it is, are copies of their own.
        // The first turn of the loop is apart as well: its objects come from the VM, those of later turns from here.
        copies.clear();
        std::vector<int64_t> todo{std::max<int64_t>(from, 0)};
        firstTurn = from;
        if (from >= 0) {
            auto turn = copy(from);
            copies.clear();
            body(from, turn, true, todo);
        }
        for (size_t c = 0; c < todo.size(); c++) body(todo[c], copy(todo[c]), from < 0 && c == 0, todo);
        EliminateUnreachableBlocks(*L);
    }
    int64_t firstTurn = -1;
    std::map<int64_t, std::vector<BasicBlock*>> copies;  // by where they start: the block of each jump target
    std::vector<BasicBlock*>& copy(int64_t start) {
        auto& bb = copies[start];
        if (!bb.empty()) return bb;
        bb.resize(F->code.size() + 1);
        bb[start] = BasicBlock::Create(X, "", L);
        for (auto& i : F->code) if ((i.op == OP_JMP || i.op == OP_JZ || i.op == OP_JNZ) && i.imm >= start && !bb[i.imm]) bb[i.imm] = BasicBlock::Create(X, "", L);
        return bb;
    }
    // Jumps to before the start go to the copy that starts there
    void body(int64_t start, std::vector<BasicBlock*> bb, bool first, std::vector<int64_t>& todo) {
        size_t n = F->code.size();
        for (size_t k = start; k < n; k++) {
            auto& i = F->code[k];
            if ((i.op != OP_JMP && i.op != OP_JZ && i.op != OP_JNZ) || i.imm >= start || bb[i.imm]) continue;
            if (std::find(todo.begin(), todo.end(), i.imm) == todo.end()) todo.push_back(i.imm);
            bb[i.imm] = copy(i.imm)[i.imm];
        }
        BasicBlock* again = bb[start];
        if (first && start == firstTurn) again = copy(start)[start];
        if (first) B.CreateBr(bb[start]);
        bool open = false;
        for (size_t k = start; k < n; k++) {
            if (bb[k]) { if (open) B.CreateBr(bb[k]); B.SetInsertPoint(bb[k]); open = true; }
            else if (!open) continue;
            auto* here = bb[start];
            bb[start] = again;  // for the jump back
            open = instr(F->code[k], bb, k);
            bb[start] = here;
        }
        if (bb[n]) { if (open) B.CreateBr(bb[n]); B.SetInsertPoint(bb[n]); open = true; }
        if (open) ret();
    }
    void ret() {
        if (L->getReturnType()->isVoidTy()) { store(get(0), slot(0), tSlot); B.CreateRetVoid(); }
        else B.CreateRet(get(0));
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
            case OP_LOAD: set(i.a, load(getP(i.b), tSlot)); break;
            case OP_STORE: store(get(i.b), getP(i.a), tSlot); break;
            case OP_ADDR: set(i.a, slot(i.b)); break;
            case OP_INC: set(i.a, B.CreateAdd(get(i.a), B.getInt64(i.imm))); break;
            case OP_LEN: set(i.a, field(getP(i.b), i.imm, i64, tHead)); break;
            case OP_RET: ret(); return false;
            case OP_CALL: call(i); break;
            case OP_CALLV: callClosure(i); break;
            case OP_NEWSTRUCT:
                if (plainNew(i)) {
                    std::vector<Value*> v;
                    for (size_t n = 0; n < P->types[i.imm]->fields.size(); n++) v.push_back((int)n < i.c ? get(i.b + (int)n) : B.getInt64(0));
                    set(i.a, newObject(i.imm, v));
                } else helper(i);
                break;
            case OP_COPY:
                if (plainCopy(i)) {
                    Value* from = getP(i.b);
                    std::vector<Value*> v;
                    for (size_t n = 0; n < P->types[i.imm]->fields.size(); n++) v.push_back(load(at(from, offsetof(StructObj, f) + 8 * n), tSlot));
                    set(i.a, newObject(i.imm, v));
                } else helper(i);
                break;
            case OP_CALLNAT: if (inlined(P->natives[i.imm])) native(i); else helper(i); break;
            case OP_APPEND:
                if (i.imm) pushChar(i, i.a, i.b);
                else helper(i);
                break;
            case OP_GLOBAL: set(i.a, B.CreateConstInBoundsGEP1_64(i64, field(C, offsetof(Ctx, globals), ptr, tCtx), i.imm)); break;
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
                set(i.a, i.op == OP_FIELD ? load(p, tSlot) : p);
                break;
            }
            case OP_VECGET: case OP_VECADDR: {
                Value *v = getP(i.b), *x = get(i.c), *n = field(v, offsetof(Vec, len), i64, tHead);
                guard(B.CreateICmpULT(x, n), i, 3, x, n);
                Value* p = B.CreateInBoundsGEP(i64, field(v, offsetof(Vec, data), ptr, tHead), x);
                set(i.a, i.op == OP_VECGET ? load(p, tSlot) : p);
                break;
            }
            case OP_SGETC: case OP_SSETC: {
                bool g = i.op == OP_SGETC;
                Value *s = getP(g ? i.b : i.a), *x = get(g ? i.c : i.b), *n = field(s, offsetof(Str, len), i64, tHead);
                guard(B.CreateICmpULT(x, n), i, 3, x, n);
                Value* p = B.CreateInBoundsGEP(i8, field(s, offsetof(Str, data), ptr, tHead), x);
                if (g) set(i.a, B.CreateSExt(load(p, tChar, i8), i64));
                else store(B.CreateTrunc(get(i.c), i8), p, tChar);
                break;
            }
            default: helper(i);
        }
        (void)k;
        return true;
    }
    // Objects whose fields are plain values are made here, where removeObjects can see them
    static bool zeroDefault(::Type* t) {
        return !t->isObj() && t->k != K::Stream && t->k != K::Channel && t->k != K::WaitGroup && t->k != K::Mutex && t->k != K::Json;
    }
    bool plainNew(const Instr& i) {
        ::Type* t = P->types[i.imm];
        if (t->k != K::Struct || (i.b >= 0 && t->rawFn >= 0) || t->fields.size() > 16) return false;
        for (size_t n = std::max(i.c, 0); n < t->fields.size(); n++) if (!zeroDefault(t->fields[n])) return false;
        return true;
    }
    bool plainCopy(const Instr& i) {
        ::Type* t = P->types[i.imm];
        if (t->k != K::Struct || t->fields.size() > 16) return false;
        for (auto* f : t->fields) if (f->isObj()) return false;
        return true;
    }
    Value* newObject(int64_t type, const std::vector<Value*>& fields) {
        Value* o = B.CreateCall(newFn, {B.getInt64(type), B.getInt64(1 + std::max<size_t>(1, fields.size()))});
        for (size_t n = 0; n < fields.size(); n++) store(fields[n], at(o, offsetof(StructObj, f) + 8 * n), tSlot);
        return o;
    }
    void helper(const Instr& i) {
        where(i);
        Value* h = B.CreateLoad(ptr, B.CreateConstInBoundsGEP2_64(table->getValueType(), table, 0, i.op));
        B.CreateCall(FunctionType::get(vd, {ptr, ptr, i64, i64, i64, i64}, false), h,
                     {C, R, B.getInt64(i.a), B.getInt64(i.b), B.getInt64(i.c), B.getInt64(i.imm)});
    }
    void toSlot(int r) { if (!mem[r]) store(get(r), slot(r), tSlot); }
    void fromSlot(int r) { if (!mem[r]) set(r, load(slot(r), tSlot)); }

    // ---------- natives that are mostly a few instructions ----------
    static bool inlined(const std::string& n) {
        for (auto* s : {"math.sqrt", "math.fabs", "math.floor", "math.ceil", "vector.push_back", "vector.pop_back", "vector.back", "vector.front",
                        "string.push_back"}) if (n == s) return true;
        return false;
    }
    // if (ok) fast(); else slow();
    template <class A, class Z> void either(Value* ok, A fast, Z slow) {
        auto* f = BasicBlock::Create(X, "", L);
        auto* s = BasicBlock::Create(X, "", L);
        auto* done = BasicBlock::Create(X, "", L);
        B.CreateCondBr(ok, f, s, MDBuilder(X).createBranchWeights(1000, 1));
        B.SetInsertPoint(f);
        fast();
        B.CreateBr(done);
        B.SetInsertPoint(s);
        slow();
        B.CreateBr(done);
        B.SetInsertPoint(done);
    }
    Value* at(Value* p, int64_t off) { return B.CreateConstInBoundsGEP1_64(i8, p, off); }
    void native(const Instr& i) {
        const std::string& n = P->natives[i.imm];
        if (n.rfind("math.", 0) == 0) {
            auto id = n == "math.sqrt" ? Intrinsic::sqrt : n == "math.fabs" ? Intrinsic::fabs : n == "math.floor" ? Intrinsic::floor : Intrinsic::ceil;
            set(i.a, B.CreateUnaryIntrinsic(id, getF(i.a)));
            return;
        }
        if (n == "string.push_back") { pushChar(i, i.a, i.a + 1); return; }
        bool push = n == "vector.push_back";
        Value *v = getP(i.a), *len = field(v, offsetof(Vec, len), i64, tHead);
        either(push ? B.CreateICmpNE(len, field(v, offsetof(Vec, cap), i64, tHead)) : B.CreateICmpNE(len, B.getInt64(0)), [&] {
            auto data = [&] { return field(v, offsetof(Vec, data), ptr, tHead); };
            Value* last = push ? nullptr : B.CreateSub(len, B.getInt64(1));
            if (push) {
                store(get(i.a + 1), B.CreateInBoundsGEP(i64, data(), len), tSlot);
                store(B.CreateAdd(len, B.getInt64(1)), at(v, offsetof(Vec, len)), tHead);
            } else if (n == "vector.pop_back") store(last, at(v, offsetof(Vec, len)), tHead);
            else set(i.a, load(n == "vector.front" ? data() : B.CreateInBoundsGEP(i64, data(), last), tSlot));
        }, [&] {
            for (int k = 0; k < i.b; k++) toSlot(i.a + k);
            helper(i);
            fromSlot(i.a);
        });
    }
    void pushChar(const Instr& i, int s, int ch) {
        Value *p = getP(s), *len = field(p, offsetof(Str, len), i64, tHead);
        either(B.CreateICmpSLT(len, field(p, offsetof(Str, cap), i64, tHead)), [&] {
            Value *data = field(p, offsetof(Str, data), ptr, tHead), *n = B.CreateAdd(len, B.getInt64(1));
            store(B.CreateTrunc(get(ch), i8), B.CreateInBoundsGEP(i8, data, len), tChar);
            store(B.getInt8(0), B.CreateInBoundsGEP(i8, data, n), tChar);
            store(n, at(p, offsetof(Str, len)), tHead);
        }, [&] { toSlot(s); toSlot(ch); helper(i); });
    }

    // ---------- calls ----------
    // How many registers t and what it calls take, or a lot
    std::unordered_map<::Function*, int> extents;
    int extent(::Function* t, int depth) {
        constexpr int lots = 1000000;
        if (auto it = extents.find(t); it != extents.end()) return it->second;
        if (depth > 6) return lots;  // also ends recursion
        int e = t->nregs;
        for (auto& i : t->code) {
            if (i.op == OP_CALLV || i.op == OP_SPAWN || (i.op == OP_CALL && P->funcs[i.imm]->memo)) e = lots;
            else if (i.op == OP_CALL) e = std::max(e, std::min(lots, i.a + extent(P->funcs[i.imm], depth + 1)));
            if (e > 40) { e = lots; break; }
        }
        if (e < lots || !depth) extents[t] = e;
        return e;
    }
    // There is room for the registers and the stack of t
    // A small function that calls nothing big fits into what its caller has left over, so there is nothing to check.
    Value* room(::Function* t, Value* args) {
        if (extent(t, 0) <= 40) return B.getTrue();
        Value* end = B.CreateConstInBoundsGEP1_64(i64, args, t->nregs + 80);
        Value* sp = B.CreateIntrinsic(Intrinsic::frameaddress, {ptr}, {B.getInt32(0)});
        return B.CreateAnd(B.CreateICmpULE(end, field(C, offsetof(Ctx, regsEnd), ptr, tCtx)),
                           B.CreateICmpUGE(sp, field(C, offsetof(Ctx, stackLimit), ptr, tCtx)));
    }
    // A call that always reached the same function so far is taken to do so again, which lets LLVM inline it.
    void callClosure(const Instr& i) {
        auto slow = [&] {
            for (int k = 0; k < i.c; k++) toSlot(i.a + k);
            toSlot(i.b);
            helper(i);
            fromSlot(i.a);
        };
        int64_t seen = seenAt(i);
        if (seen <= 0 || !fns[seen - 1] || P->funcs[seen - 1]->memo) { slow(); return; }
        ::Function* t = P->funcs[seen - 1];
        auto* is = BasicBlock::Create(X, "", L);
        auto* no = BasicBlock::Create(X, "", L);
        auto* done = BasicBlock::Create(X, "", L);
        auto* some = BasicBlock::Create(X, "", L);
        MDNode* often = MDBuilder(X).createBranchWeights(1000, 1);
        Value *k = getP(i.b), *args = slot(i.a);
        B.CreateCondBr(B.CreateIsNotNull(k), some, no, often);
        B.SetInsertPoint(some);
        Value* same = B.CreateICmpEQ(field(k, offsetof(Closure, fn), i64, tHead), B.getInt64((uint64_t)(uintptr_t)t));
        B.CreateCondBr(B.CreateAnd(same, room(t, args)), is, no, often);
        B.SetInsertPoint(is);
        std::vector<Value*> v{C, args};
        for (int n = 0; n < t->nparams; n++)
            v.push_back(n < i.c ? get(i.a + n) : field(k, offsetof(Closure, caps) + 8 * (n - i.c), i64, tHead));
        set(i.a, B.CreateCall(fns[seen - 1], v));
        B.CreateBr(done);
        B.SetInsertPoint(no);
        slow();
        B.CreateBr(done);
        B.SetInsertPoint(done);
    }
    void call(const Instr& i) {
        ::Function* t = P->funcs[i.imm];
        Value* args = slot(i.a);
        // Through memory: the slots of the arguments are free, whether or not these registers live there
        auto spill = [&] { for (int k = 0; k < t->nparams; k++) toSlot(i.a + k); };
        auto viaRuntime = [&] {
            where(i);
            spill();
            B.CreateCall(callIdx, {C, B.getInt64(i.imm), args});
            return load(args, tSlot);
        };
        if (t->memo) { set(i.a, viaRuntime()); return; }
        auto* fast = BasicBlock::Create(X, "", L);
        auto* slow = BasicBlock::Create(X, "", L);
        auto* done = BasicBlock::Create(X, "", L);
        Value* code = nullptr;
        if (!fns[i.imm]) {  // compiled apart from this, or not yet
            auto* at = ConstantExpr::getIntToPtr(B.getInt64((uint64_t)(uintptr_t)&t->native), ptr);
            auto* l = B.CreateLoad(ptr, at);
            l->setAtomic(AtomicOrdering::Acquire);
            l->setAlignment(Align(8));
            code = l;
        }
        Value* ok = room(t, args);
        if (code) ok = B.CreateAnd(ok, B.CreateIsNotNull(code));
        MDBuilder md(X);
        B.CreateCondBr(ok, fast, slow, md.createBranchWeights(1000, 1));
        B.SetInsertPoint(fast);
        Value* r;
        if (code) {
            spill();
            B.CreateCall(FunctionType::get(vd, {ptr, ptr}, false), code, {C, args});
            r = load(args, tSlot);
        } else {
            std::vector<Value*> v{C, args};
            for (int k = 0; k < t->nparams; k++) v.push_back(get(i.a + k));
            r = B.CreateCall(fns[i.imm], v);
        }
        B.CreateBr(done);
        B.SetInsertPoint(slow);
        Value* r2 = viaRuntime();
        B.CreateBr(done);
        B.SetInsertPoint(done);
        auto* phi = B.CreatePHI(i64, 2);
        phi->addIncoming(r, fast);
        phi->addIncoming(r2, slow);
        set(i.a, phi);
    }
};

// ---------- escape analysis ----------
// Objects that nothing outside of a function gets to see need not be on the heap: their fields become plain values.
// A web is a set of values that point to one of some new objects: the calls of ddak_new, and the phis and casts that
// carry them. When all its uses are loads, stores and comparisons with null, and when making one of the objects means
// that the others are not needed any more, a single piece of the stack does for all of them.
struct RemoveObjects : PassInfoMixin<RemoveObjects> {
    static bool isNew(Value* v) {
        auto* c = dyn_cast<CallInst>(v);
        return c && c->getCalledFunction() && c->getCalledFunction()->getName() == "ddak_new";
    }
    struct Web {
        SetVector<Instruction*> all;  // whole pointers
        std::vector<CallInst*> news;
        std::vector<Instruction*> nullTests;
        DenseMap<Instruction*, std::vector<Instruction*>> uses;
        int64_t slots = 0;
    };
    // What a pointer into the object is used for; false when it gets away
    static bool insideUses(Instruction* p, std::vector<Instruction*>& uses) {
        for (auto& u : p->uses()) {
            auto* i = cast<Instruction>(u.getUser());
            if (isa<LoadInst>(i) || (isa<StoreInst>(i) && u.getOperandNo() == 1)) uses.push_back(i);
            else if (auto* g = dyn_cast<GetElementPtrInst>(i); g && u.getOperandNo() == 0 && g->hasAllConstantIndices()) {
                uses.push_back(i);
                if (!insideUses(i, uses)) return false;
            } else return false;
        }
        return true;
    }
    static bool grow(Web& w, Instruction* first) {
        w.all.insert(first);
        for (size_t k = 0; k < w.all.size(); k++) {
            auto* v = w.all[k];
            if (w.all.size() > 200) return false;
            if (isNew(v)) {
                w.news.push_back(cast<CallInst>(v));
                w.slots = std::max(w.slots, cast<ConstantInt>(v->getOperand(1))->getSExtValue());
            } else for (Value* o : v->operands()) {  // a phi or a cast: all it may be has to belong here
                auto* i = dyn_cast<Instruction>(o);
                if (!i || !(isNew(i) || isa<PHINode, IntToPtrInst, PtrToIntInst>(i))) return false;
                w.all.insert(i);
            }
            auto& uses = w.uses[v];
            for (auto& u : v->uses()) {
                auto* i = cast<Instruction>(u.getUser());
                if (isa<PHINode, IntToPtrInst, PtrToIntInst>(i)) { w.all.insert(i); uses.push_back(i); }
                else if (auto* c = dyn_cast<ICmpInst>(i); c && c->isEquality() && isa<Constant>(c->getOperand(1)) && cast<Constant>(c->getOperand(1))->isNullValue())
                    w.nullTests.push_back(i);
                else if (isa<LoadInst>(i) || (isa<StoreInst>(i) && u.getOperandNo() == 1)) uses.push_back(i);
                else if (auto* g = dyn_cast<GetElementPtrInst>(i); g && u.getOperandNo() == 0 && g->hasAllConstantIndices()) {
                    uses.push_back(i);
                    if (!insideUses(i, uses)) return false;
                } else return false;
            }
        }
        return true;
    }
    // Whether v, as it is when `made` runs, may be used after that
    static bool usedAfter(Instruction* v, CallInst* made, const std::vector<Instruction*>& uses) {
        DenseMap<BasicBlock*, std::vector<Instruction*>> in;
        for (auto* u : uses) {
            if (auto* phi = dyn_cast<PHINode>(u)) {  // used at the end of the block it comes from
                for (unsigned k = 0; k < phi->getNumIncomingValues(); k++) if (phi->getIncomingValue(k) == v) in[phi->getIncomingBlock(k)].push_back(nullptr);
            } else in[u->getParent()].push_back(u);
        }
        SmallPtrSet<BasicBlock*, 32> seen;
        SmallVector<BasicBlock*, 32> todo;
        auto* home = made->getParent();
        // The rest of the block of `made`
        bool defined = v->getParent() == home && made->comesBefore(v);
        for (auto* u : in.lookup(home)) if (!defined && (!u || made->comesBefore(u))) return true;
        if (!defined) for (auto* s : successors(home)) todo.push_back(s);
        while (!todo.empty()) {
            auto* b = todo.pop_back_val();
            if (!seen.insert(b).second) continue;
            bool here = b == v->getParent();
            for (auto* u : in.lookup(b)) if (!here || (u && !isa<PHINode>(v) && u->comesBefore(v))) return true;
            if (!here) for (auto* s : successors(b)) todo.push_back(s);
        }
        return false;
    }
    PreservedAnalyses run(llvm::Function& F, FunctionAnalysisManager&) {
        std::vector<Instruction*> news;
        for (auto& b : F) for (auto& i : b) if (isNew(&i)) news.push_back(&i);
        SmallPtrSet<Instruction*, 16> done;
        bool changed = false;
        for (auto* n : news) {
            if (done.count(n)) continue;
            Web w;
            bool ok = grow(w, n);
            for (auto* m : w.news) done.insert(m);
            for (auto* made : w.news) for (auto* v : w.all) if (ok && v != made && usedAfter(v, made, w.uses[v])) ok = false;
            if (!ok) continue;
            changed = true;
            IRBuilder<> B(&*F.getEntryBlock().getFirstInsertionPt());
            Value* mem = B.CreateAlloca(ArrayType::get(B.getInt64Ty(), w.slots));
            Value* asInt = B.CreatePtrToInt(mem, B.getInt64Ty());
            for (auto* t : w.nullTests) {
                t->replaceAllUsesWith(B.getInt1(cast<ICmpInst>(t)->getPredicate() == ICmpInst::ICMP_NE));
                t->eraseFromParent();
            }
            for (auto* v : w.all) v->replaceAllUsesWith(v->getType()->isPointerTy() ? mem : asInt);
            for (auto* v : w.all) v->eraseFromParent();
        }
        return changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
    }
};

void optimize(Module& M, TargetMachine* TM) {
    LoopAnalysisManager LAM;
    FunctionAnalysisManager FAM;
    CGSCCAnalysisManager CAM;
    ModuleAnalysisManager MAM;
    PassBuilder PB(TM);
    auto objects = [](ModulePassManager& MPM) {
        FunctionPassManager F;
        F.addPass(RemoveObjects());
        F.addPass(SROAPass(SROAOptions::ModifyCFG));
        F.addPass(EarlyCSEPass(true));
        F.addPass(InstCombinePass());
        F.addPass(SimplifyCFGPass());
        F.addPass(createFunctionToLoopPassAdaptor(LICMPass(LICMOptions()), true));
        F.addPass(GVNPass());
        MPM.addPass(createModuleToFunctionPassAdaptor(std::move(F)));
    };
    if (auto* f = M.getFunction("ddak_new"); f && !f->use_empty())
#if LLVM_VERSION_MAJOR >= 20
        PB.registerOptimizerEarlyEPCallback([=](ModulePassManager& MPM, OptimizationLevel, ThinOrFullLTOPhase) { objects(MPM); });
#else
        PB.registerOptimizerEarlyEPCallback([=](ModulePassManager& MPM, OptimizationLevel) { objects(MPM); });
#endif
    PB.registerModuleAnalyses(MAM);
    PB.registerCGSCCAnalyses(CAM);
    PB.registerFunctionAnalyses(FAM);
    PB.registerLoopAnalyses(LAM);
    PB.crossRegisterProxies(LAM, FAM, CAM, MAM);
    PB.buildPerModuleDefaultPipeline(OptimizationLevel::O2).run(M, MAM);
}

// ---------- JIT ----------
struct Request { ::Function* f; int64_t pc; };
struct Jit {
    std::unique_ptr<orc::LLJIT> j;
    std::optional<orc::JITTargetMachineBuilder> jtmb;
    std::unique_ptr<TargetMachine> tm;
    std::unordered_map<::Function*, int> index;
    int modules = 0;
    bool broken = false;

    bool fail(Error e) {
        std::cerr << "JIT를 쓸 수 없어 VM으로 계속합니다: " << toString(std::move(e)) << "\n";
        broken = true;
        return false;
    }
    bool start() {
        if (j) return true;
        auto b = orc::JITTargetMachineBuilder::detectHost();
        if (!b) return fail(b.takeError());
#ifdef _WIN32
        b->setCodeModel(CodeModel::Large);  // the runtime may be further than 2 GB away
#endif
        auto t = b->createTargetMachine();
        if (!t) return fail(t.takeError());
        tm = std::move(*t);
        jtmb = *b;
        auto made = orc::LLJITBuilder().setJITTargetMachineBuilder(*b).create();
        if (!made) return fail(made.takeError());
        orc::SymbolMap syms;
        auto def = [&](const char* n, void* p) { syms[(*made)->mangleAndIntern(n)] = {orc::ExecutorAddr::fromPtr(p), JITSymbolFlags::Exported}; };
        auto cb = [](void* c, const char* n, void* p) { (*(decltype(def)*)c)(n, p); };
        ddakJitSymbols(cb, &def);
        if (auto e = (*made)->getMainJITDylib().define(orc::absoluteSymbols(syms))) return fail(std::move(e));
        for (size_t i = 0; i < gProg->funcs.size(); i++) index[gProg->funcs[i]] = (int)i;
        j = std::move(*made);
        return true;
    }
    // What is compiled along with a function: what it calls, if that is hot too or small enough to be inlined.
    // The rest is called through Function::native.
    std::vector<int> group(int root) {
        std::vector<int> v{root};
        std::vector<bool> in(gProg->funcs.size());
        in[root] = true;
        size_t total = gProg->funcs[root]->code.size();
        for (size_t k = 0; k < v.size(); k++) for (auto& i : gProg->funcs[v[k]]->code) {
            int64_t to = i.op == OP_CALL ? i.imm : i.op == OP_CALLV ? seenAt(i) - 1 : -1;
            if (to < 0 || in[to]) continue;
            auto* t = gProg->funcs[to];
            size_t n = t->code.size();
            bool hot = t->heat.load(std::memory_order_relaxed) >= gJitHeat / 4 && !t->native.load(std::memory_order_relaxed);
            if (t->memo || (n > 60 && !hot) || total + n > 6000) continue;
            in[to] = true;
            total += n;
            v.push_back((int)to);
        }
        return v;
    }
    // Compiles these functions. Those in `out` are entered from outside.
    void compile(const std::vector<int>& which, const std::vector<int>& out, int loopFn, int64_t pc) {
        if (broken || !start()) return;
        auto ctx = std::make_unique<LLVMContext>();
        auto mod = std::make_unique<Module>("ddak", *ctx);
        mod->setDataLayout(tm->createDataLayout());
#if LLVM_VERSION_MAJOR >= 21
        mod->setTargetTriple(tm->getTargetTriple());
#else
        mod->setTargetTriple(tm->getTargetTriple().str());
#endif
        std::string id = "_" + std::to_string(modules++);
        {
            Gen g(*mod, gProg);
            g.add(which);
            for (int i : out) g.entry(i, "ddak_f" + std::to_string(i) + id);
            if (loopFn >= 0) g.loopEntry(loopFn, pc, "ddak_loop" + id);
        }
        if (verifyModule(*mod, &errs())) { std::cerr << "내부 오류: 잘못된 LLVM IR\n"; broken = true; return; }
        optimize(*mod, tm.get());
        if (auto e = j->addIRModule(orc::ThreadSafeModule(std::move(mod), std::move(ctx)))) { fail(std::move(e)); return; }
        for (int i : out) {
            auto a = j->lookup("ddak_f" + std::to_string(i) + id);
            if (!a) { fail(a.takeError()); return; }
            gProg->funcs[i]->native.store(a->toPtr<Code>(), std::memory_order_release);
        }
        if (loopFn >= 0) {
            auto a = j->lookup("ddak_loop" + id);
            if (!a) { fail(a.takeError()); return; }
            auto& l = gProg->funcs[loopFn]->loops;
            l.store(new LoopEntry{pc, a->toPtr<Code>(), l.load(std::memory_order_relaxed)}, std::memory_order_release);
        }
    }
    void handle(const Request& r) {
        if (broken || !start()) return;
        int i = index.at(r.f);
        if (r.pc < 0) {
            if (r.f->native.load(std::memory_order_relaxed)) return;
        } else {
            for (auto* e = r.f->loops.load(std::memory_order_relaxed); e; e = e->next) if (e->pc == r.pc) return;
        }
        auto which = group(i);
        std::vector<int> out;
        // A hot function that came along needs no module of its own
        for (int k : which) {
            auto* t = gProg->funcs[k];
            if ((k == i ? r.pc < 0 : t->heat.load(std::memory_order_relaxed) >= gJitHeat / 4) && !t->native.load(std::memory_order_relaxed)) out.push_back(k);
        }
        compile(which, out, r.pc < 0 ? -1 : i, r.pc);
    }
} jit;

std::mutex queueLock;
std::condition_variable queueReady;
std::deque<Request> queue;

void worker() {
    while (true) {
        Request r;
        {
            std::unique_lock l(queueLock);
            queueReady.wait(l, [] { return !queue.empty(); });
            r = queue.front();
            queue.pop_front();
        }
        jit.handle(r);
    }
}
void askWorker(::Function* f, int64_t pc) {
    static bool started = false;
    if (!started) {
        started = true;
        llvm::thread(std::optional<unsigned>(16u << 20), worker).detach();  // LLVM needs more stack than macOS gives a thread
    }
    {
        std::lock_guard l(queueLock);
        // What is running now matters most. A loop asked for earlier in the same function is probably over.
        std::erase_if(queue, [&](const Request& r) { return r.f == f && (r.pc >= 0) == (pc >= 0); });
        queue.push_front({f, pc});
    }
    queueReady.notify_one();
}

}  // namespace

// DDAK_JIT is for tests. all: compile everything before the start. now: compile early, and wait for it.
void enableJit() {
    InitializeNativeTarget();
    InitializeNativeTargetAsmPrinter();
    const char* mode = getenv("DDAK_JIT");
    if (mode && !strcmp(mode, "now")) {
        gJitHeat = 2;
        gJitHook = [](::Function* f, int64_t pc) { jit.handle({f, pc}); };
    } else gJitHook = askWorker;
}
void compileAll() {
    const char* mode = getenv("DDAK_JIT");
    if (!gJitHook || !mode || strcmp(mode, "all")) return;
    std::vector<int> v(gProg->funcs.size());
    for (size_t i = 0; i < v.size(); i++) v[i] = (int)i;
    jit.compile(v, v, -1, -1);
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
    std::unique_ptr<TargetMachine> tm(target->createTargetMachine(tt, "", "", TargetOptions(), Reloc::PIC_));
    mod.setDataLayout(tm->createDataLayout());
#if LLVM_VERSION_MAJOR >= 21
    mod.setTargetTriple(Triple(triple));
#else
    mod.setTargetTriple(triple);
#endif
    Gen g(mod, c.prog);
    std::vector<int> all(c.prog->funcs.size());
    for (size_t i = 0; i < all.size(); i++) all[i] = (int)i;
    g.add(all);
    // main(argc, argv) { return ddak_aot_main(argc, argv, blob, size, functions); }
    auto& B = g.B;
    auto* blob = B.CreateGlobalString(serialize(*c.prog), "", 0, &mod, false);
    std::vector<Constant*> fp;
    for (int i : all) fp.push_back(g.entry(i, "ddak_f" + std::to_string(i)));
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
