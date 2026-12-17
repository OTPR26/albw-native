/* Experimental native AArch64 compiler bridge. Preserve the ARM32 frontend's
 * game-memory layouts while using 64-bit Android instructions and runtime.
 * See README.md for the mandatory low-address invariant and validation limits.
 */
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Verifier.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Transforms/Utils/Cloning.h"
using namespace llvm;
struct GameTypes : ValueMapTypeRemapper {
  DenseMap<Type *, Type *> cache;
  Type *remapType(Type *t) override {
    if (auto *v = cache.lookup(t))
      return v;
    Type *n = t;
    if (t->isPointerTy())
      n = PointerType::get(t->getContext(), 271);
    else if (auto *s = dyn_cast<StructType>(t)) {
      if (s->isLiteral()) {
        SmallVector<Type *> elements;
        for (auto *e : s->elements())
          elements.push_back(remapType(e));
        n = StructType::get(t->getContext(), elements, s->isPacked());
        cache[t] = n;
        return n;
      }
      auto *r = StructType::create(t->getContext());
      cache[t] = r;
      if (!s->isOpaque()) {
        SmallVector<Type *> es;
        for (auto *e : s->elements())
          es.push_back(remapType(e));
        r->setBody(es, s->isPacked());
      }
      return r;
    } else if (auto *a = dyn_cast<ArrayType>(t))
      n = ArrayType::get(remapType(a->getElementType()), a->getNumElements());
    else if (auto *f = dyn_cast<FunctionType>(t)) {
      SmallVector<Type *> ps;
      for (auto *p : f->params())
        ps.push_back(remapType(p));
      n = FunctionType::get(remapType(f->getReturnType()), ps, f->isVarArg());
    } else if (auto *v = dyn_cast<VectorType>(t))
      n = VectorType::get(remapType(v->getElementType()), v->getElementCount());
    cache[t] = n;
    return n;
  }
};
int main(int argc, char **argv) {
  bool native = argc == 4 && StringRef(argv[3]) == "--native";
  if (argc != 3 && !native)
    return 2;
  LLVMContext c;
  SMDiagnostic err;
  auto in = parseIRFile(argv[1], err, c);
  if (!in) {
    err.print(argv[0], errs());
    return 1;
  }
  // A variadic definition in game-layout code reads an ARM32 va_list (a four-byte pointer into
  // the ARM32 save area); AArch64's va_list is a 32-byte struct and its variadic arguments
  // arrive in other places. Nothing below converts one into the other, so lowering such a
  // function would miscompile it silently. Refuse it: compile the file natively instead
  // (native_varargs in tools/arm64/link.py, with explicit u32 game layouts).
  if (!native) {
    unsigned refused = 0;
    for (auto &f : *in)
      for (auto &i : instructions(f)) {
        const char *what = nullptr;
        if (isa<VAArgInst>(&i))
          what = "va_arg";
        else if (auto *ii = dyn_cast<IntrinsicInst>(&i)) {
          if (ii->getIntrinsicID() == Intrinsic::vastart)
            what = "va_start";
          else if (ii->getIntrinsicID() == Intrinsic::vacopy)
            what = "va_copy";
        }
        if (what) {
          errs() << argv[1] << ": unsupported variadic " << what << " in " << f.getName()
                 << ": game-layout code has an ARM32 va_list; compile this source natively "
                    "(native_varargs in tools/arm64/link.py)\n";
          ++refused;
        }
      }
    if (refused)
      return 1;
  }
  GameTypes tm;
  std::unique_ptr<Module> out;
  if (native) {
    out = std::move(in);
  } else {
    out = std::make_unique<Module>(in->getModuleIdentifier(), c);
    out->setTargetTriple(Triple("aarch64-linux-android24"));
    out->setDataLayout(
        "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:"
        "128-v128:64:128-a:0:32-n32:64-S128-Fn32-A271");
    ValueToValueMapTy vm;
    auto *gp = PointerType::get(c, 271);
    for (auto &g : in->globals()) {
      if (g.getName().starts_with("llvm."))
        continue;
      auto *n = new GlobalVariable(
          *out, g.isDeclaration() && g.getName() == "stderr" ? PointerType::get(c, 0)
                                                              : tm.remapType(g.getValueType()),
          g.isConstant(), g.getLinkage(),
          nullptr, g.getName(), nullptr, g.getThreadLocalMode());
      n->copyAttributesFrom(&g);
      vm[&g] = ConstantExpr::getAddrSpaceCast(n, gp);
    }
    for (auto &f : *in) {
      auto *n = Function::Create(
          cast<FunctionType>(tm.remapType(f.getFunctionType())), f.getLinkage(),
          f.getName(), *out);
      vm[&f] = ConstantExpr::getAddrSpaceCast(n, gp);
    }
    for (auto &a : in->aliases()) {
      auto *n = GlobalAlias::create(tm.remapType(a.getValueType()), 0,
                                    a.getLinkage(), a.getName(), out.get());
      n->setVisibility(a.getVisibility());
      vm[&a] = ConstantExpr::getAddrSpaceCast(n, gp);
    }
    for (auto &a : in->aliases()) {
      auto *value = MapValue(a.getAliasee(), vm, RF_None, &tm);
      out->getNamedAlias(a.getName())
          ->setAliasee(
              ConstantExpr::getAddrSpaceCast(value, PointerType::get(c, 0)));
    }
    for (auto &g : in->globals())
      if (g.hasInitializer() && !g.getName().starts_with("llvm.")) {
        auto *n = out->getGlobalVariable(g.getName(), true);
        n->setInitializer(MapValue(g.getInitializer(), vm, RF_None, &tm));
      }
    for (auto &f : *in) {
      auto *n = out->getFunction(f.getName());
      auto ni = n->arg_begin();
      for (auto &a : f.args()) {
        vm[&a] = &*ni;
        ni->setName(a.getName());
        ++ni;
      }
      SmallVector<ReturnInst *> ret;
      if (!f.isDeclaration())
        CloneFunctionInto(n, &f, vm, CloneFunctionChangeType::DifferentModule,
                          ret, "", nullptr, &tm);
      n->removeFnAttr("target-cpu");
      n->removeFnAttr("target-features");
      n->removeFnAttr("target-abi");
      n->setCallingConv(CallingConv::C);
      for (auto &i : instructions(n)) {
        if (auto *call = dyn_cast<CallBase>(&i)) {
          call->setCallingConv(CallingConv::C);
          IRBuilder<> b(call);
          auto *callee = call->getCalledOperand();
          if (callee->getType()->getPointerAddressSpace() != 0)
            call->setCalledOperand(
                b.CreateAddrSpaceCast(callee, PointerType::get(c, 0)));
        }
      }
    }

    // Bionic owns stderr. Its FILE * can be above 4 GiB even when every
    // game object is low. Preserve the full pointer through the call, including
    // fprintf calls that Clang has folded to fwrite or fputs.
    if (auto *stream = out->getNamedGlobal("stderr"); stream && stream->isDeclaration()) {
      SmallVector<LoadInst *> loads;
      for (auto &f : *out) for (auto &i : instructions(f))
        if (auto *ld = dyn_cast<LoadInst>(&i);
            ld && ld->getPointerOperand()->stripPointerCasts() == stream)
          loads.push_back(ld);
      for (auto *ld : loads) {
        IRBuilder<> b(ld);
        auto *wide = b.CreateLoad(stream->getValueType(), stream);
        while (!ld->use_empty()) {
          Use &use = *ld->use_begin();
          auto *call = dyn_cast<CallBase>(use.getUser());
          if (!call || !call->isArgOperand(&use)) {
            errs() << "unsupported use of native stderr in " << ld->getFunction()->getName() << "\n";
            return 1;
          }
          auto *ft = call->getFunctionType();
          unsigned arg = call->getArgOperandNo(&use);
          if (arg < ft->getNumParams()) {
            SmallVector<Type *> params(ft->params());
            params[arg] = wide->getType();
            call->mutateFunctionType(FunctionType::get(ft->getReturnType(), params, ft->isVarArg()));
          }
          use.set(wide);
        }
        ld->eraseFromParent();
      }
    }
  } // ARM32-layout module conversion

  // inttoptr on the original machine discards the upper word of a packed
  // doubleword. AArch64's AS271 call lowering otherwise forwards all 64 bits
  // to native callees, even though the IR pointer has a four-byte layout.
  for (auto &f : *out) for (auto &i : instructions(f))
    if (auto *ip = dyn_cast<IntToPtrInst>(&i); ip &&
        ip->getAddressSpace() == 271 &&
        ip->getOperand(0)->getType()->getIntegerBitWidth() > 32) {
      IRBuilder<> ib(ip);
      ip->setOperand(0, ib.CreateTrunc(ip->getOperand(0), Type::getInt32Ty(c)));
    }

  // Stack allocation itself uses the machine's physical pointer size. Giving
  // AArch64 FrameIndex an AS271 result mis-selects its stack register. Keep the
  // allocation in AS0 and narrow only the pointer passed into game code.
  SmallVector<Instruction *> gameLifetimes;
  for (auto &f : *out) for (auto &i : instructions(f))
    if (auto *ii = dyn_cast<IntrinsicInst>(&i); ii &&
        (ii->getIntrinsicID() == Intrinsic::lifetime_start || ii->getIntrinsicID() == Intrinsic::lifetime_end) &&
        ii->getArgOperand(0)->getType()->getPointerAddressSpace() == 271)
      gameLifetimes.push_back(ii);
  for (auto *i : gameLifetimes) i->eraseFromParent();
  SmallVector<AllocaInst *> gameAllocas;
  for (auto &f : *out) for (auto &i : instructions(f))
    if (auto *ai = dyn_cast<AllocaInst>(&i); ai && ai->getAddressSpace() == 271)
      gameAllocas.push_back(ai);
  for (auto *ai : gameAllocas) {
    IRBuilder<> ab(ai);
    auto *physical = ab.CreateAlloca(ai->getAllocatedType(), 0, ai->getArraySize());
    physical->setAlignment(ai->getAlign());
    ai->replaceAllUsesWith(ab.CreateAddrSpaceCast(physical, ai->getType()));
    ai->eraseFromParent();
  }

  // Non-null 4-byte pointer initializers cannot be dynamic ELF relocations on
  // Android. Emit ordinary ARM64 stores, called before the game constructors
  // instead.
  auto *init =
      Function::Create(FunctionType::get(Type::getVoidTy(c), false),
                       GlobalValue::InternalLinkage, "albw_layout_init", *out);
  IRBuilder<> b(BasicBlock::Create(c, "entry", init));
  std::function<Constant *(Constant *, Constant *)> rewrite =
      [&](Constant *v, Constant *at) -> Constant * {
    if (((v->getType()->isPointerTy() &&
          v->getType()->getPointerAddressSpace() == 271) ||
         isa<ConstantExpr>(v)) &&
        !v->isNullValue() && !isa<UndefValue>(v) && !isa<PoisonValue>(v)) {
      b.CreateStore(v, at)->setAlignment(Align(1));
      return Constant::getNullValue(v->getType());
    }
    if (auto *st = dyn_cast<StructType>(v->getType())) {
      if (isa<ConstantAggregateZero>(v))
        return v;
      SmallVector<Constant *> es;
      for (unsigned i = 0; i < st->getNumElements(); ++i) {
        Constant *ix[] = {b.getInt32(0), b.getInt32(i)};
        es.push_back(rewrite(v->getAggregateElement(i),
                             ConstantExpr::getGetElementPtr(st, at, ix)));
      }
      return ConstantStruct::get(st, es);
    }
    if (auto *ar = dyn_cast<ArrayType>(v->getType())) {
      if (isa<ConstantAggregateZero>(v) || isa<ConstantDataSequential>(v))
        return v;
      SmallVector<Constant *> es;
      for (unsigned i = 0; i < ar->getNumElements(); ++i) {
        Constant *ix[] = {b.getInt32(0), b.getInt32(i)};
        es.push_back(rewrite(v->getAggregateElement(i),
                             ConstantExpr::getGetElementPtr(ar, at, ix)));
      }
      return ConstantArray::get(ar, es);
    }
    return v;
  };
  for (auto &g : out->globals())
    if (g.hasInitializer() && !g.getName().starts_with("llvm.")) {
      auto *old = g.getInitializer();
      auto *v = rewrite(old, &g);
      if (v != old) {
        g.setConstant(false);
        g.setInitializer(v);
      }
    }
  b.CreateRetVoid();
  auto *table = new GlobalVariable(*out, PointerType::get(c, 0), true,
                                   GlobalValue::InternalLinkage, init,
                                   "albw_layout_init_entry");
  table->setSection("albw_layout_fixups");
  table->setAlignment(Align(8));
  // Address-producing intrinsics describe the physical 64-bit machine. Narrow
  // their results explicitly instead of changing the intrinsic's fixed
  // signature.
  SmallVector<Function *> addressIntrinsics;
  for (auto &f : *out)
    if (f.isIntrinsic() && (f.getIntrinsicID() == Intrinsic::returnaddress ||
                            f.getIntrinsicID() == Intrinsic::frameaddress ||
                            f.getIntrinsicID() == Intrinsic::stacksave))
      addressIntrinsics.push_back(&f);
  for (auto *f : addressIntrinsics) {
    if (f->getReturnType()->getPointerAddressSpace() == 0)
      continue;
    auto id = f->getIntrinsicID();
    auto name = f->getName().str();
    f->setName("albw_old_intrinsic");
    // LLVM 23 overloads llvm.returnaddress on its pointer type too (@llvm.returnaddress.p0);
    // asking for an overloaded intrinsic without its type crashes in Intrinsic::getType.
    auto *replacement = Intrinsic::isOverloaded(id)
                            ? Intrinsic::getOrInsertDeclaration(
                                  out.get(), id, {PointerType::get(c, 0)})
                            : Intrinsic::getOrInsertDeclaration(out.get(), id);
    SmallVector<CallBase *> calls;
    for (auto &fn : *out)
      for (auto &i : instructions(fn))
        if (auto *call = dyn_cast<CallBase>(&i))
          if (call->getCalledOperand()->stripPointerCasts() == f)
            calls.push_back(call);
    for (auto *call : calls) {
      IRBuilder<> cb(call);
      SmallVector<Value *> args(call->args());
      auto *fresh = cb.CreateCall(replacement, args);
      call->replaceAllUsesWith(cb.CreateAddrSpaceCast(fresh, call->getType()));
      call->eraseFromParent();
    }
    f->removeDeadConstantUsers();
    if (!f->use_empty()) {
      errs() << "unhandled intrinsic use " << name << "\n";
      return 1;
    }
    f->eraseFromParent();
  }
  // AArch64's atomic and libc-intrinsic lowering needs physical pointer
  // operands.
  for (auto &f : *out)
    for (auto &i : instructions(f)) {
      IRBuilder<> ib(&i);
      auto wide = [&](Value *p) -> Value * {
        return p->getType()->getPointerAddressSpace() == 0
                   ? p
                   : ib.CreateAddrSpaceCast(p, PointerType::get(c, 0));
      };
      if (auto *li = dyn_cast<LoadInst>(&i))
        li->setOperand(0, wide(li->getPointerOperand()));
      if (auto *si = dyn_cast<StoreInst>(&i))
        si->setOperand(1, wide(si->getPointerOperand()));
      if (auto *ai = dyn_cast<AtomicRMWInst>(&i))
        ai->setOperand(0, wide(ai->getPointerOperand()));
      if (auto *ai = dyn_cast<AtomicCmpXchgInst>(&i))
        ai->setOperand(0, wide(ai->getPointerOperand()));
    }
  SmallVector<MemIntrinsic *> memoryOps;
  for (auto &f : *out)
    for (auto &i : instructions(f))
      if (auto *mi = dyn_cast<MemIntrinsic>(&i))
        memoryOps.push_back(mi);
  for (auto *mi : memoryOps) {
    IRBuilder<> mb(mi);
    auto nativePtr = [&](Value *p) -> Value * {
      return p->getType()->getPointerAddressSpace() == 0
                 ? p
                 : mb.CreateAddrSpaceCast(p, PointerType::get(c, 0));
    };
    if (auto *mt = dyn_cast<MemTransferInst>(mi)) {
      if (isa<MemMoveInst>(mi))
        mb.CreateMemMove(nativePtr(mt->getRawDest()), mt->getDestAlign(),
                         nativePtr(mt->getRawSource()), mt->getSourceAlign(),
                         mt->getLength(), mt->isVolatile());
      else
        mb.CreateMemCpy(nativePtr(mt->getRawDest()), mt->getDestAlign(),
                        nativePtr(mt->getRawSource()), mt->getSourceAlign(),
                        mt->getLength(), mt->isVolatile());
    } else if (auto *ms = dyn_cast<MemSetInst>(mi))
      mb.CreateMemSet(nativePtr(ms->getRawDest()), ms->getValue(),
                      ms->getLength(), ms->getDestAlign(), ms->isVolatile());
    else {
      errs() << "unsupported memory intrinsic\n";
      return 1;
    }
    mi->eraseFromParent();
  }
  SmallVector<Function *> intrinsicOld;
  for (auto &f : *out)
    if (f.isIntrinsic()) {
      if (auto n = Intrinsic::remangleIntrinsicFunction(&f); n && *n != &f) {
        f.replaceAllUsesWith(*n);
        intrinsicOld.push_back(&f);
      }
    }
  for (auto *f : intrinsicOld)
    f->eraseFromParent();
  // Pointer arguments cross the real LP64 ABI, including variadic arguments.
  // AS271 is a storage layout, not an AArch64 calling-convention address space:
  // passing it directly can drop the zero-extension of a truncated i64 value.
  for (auto &f : *out) for (auto &i : instructions(f))
    if (auto *call = dyn_cast<CallBase>(&i); call &&
        (!call->getCalledFunction() || !call->getCalledFunction()->isIntrinsic())) {
      IRBuilder<> ib(call);
      SmallVector<Type *> params;
      auto *old = call->getFunctionType();
      for (unsigned j = 0; j < call->arg_size(); ++j) {
        auto *arg = call->getArgOperand(j);
        if (arg->getType()->isPointerTy() && arg->getType()->getPointerAddressSpace() == 271) {
          arg = ib.CreateAddrSpaceCast(arg, PointerType::get(c, 0));
          call->setArgOperand(j, arg);
        }
        if (j < old->getNumParams()) params.push_back(arg->getType());
      }
      call->mutateFunctionType(FunctionType::get(old->getReturnType(), params, old->isVarArg()));
    }
  if (auto *md = out->getNamedMetadata("llvm.dbg.cu"))
    out->eraseNamedMetadata(md);
  if (!native)
    for (auto &[oldType, newType] : tm.cache) {
      if (!oldType->isSized() || !newType->isSized())
        continue;
      const auto &before = in->getDataLayout();
      const auto &after = out->getDataLayout();
      if (before.getTypeAllocSize(oldType) != after.getTypeAllocSize(newType) ||
          before.getABITypeAlign(oldType) != after.getABITypeAlign(newType)) {
        errs() << "layout mismatch: " << *oldType << " -> " << *newType << "\n";
        return 1;
      }
    }
  if (verifyModule(*out, &errs()))
    return 1;
  std::error_code ec;
  raw_fd_ostream os(argv[2], ec, sys::fs::OF_None);
  if (ec)
    return 1;
  out->print(os, nullptr);
  return 0;
}
