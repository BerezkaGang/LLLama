#include "fixnum_pass.hpp"
#include "runtime_common.h"

#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/PatternMatch.h>
#include <llvm/Support/KnownBits.h>
#include <llvm/Transforms/Utils/BasicBlockUtils.h>

using namespace llvm;
using namespace llvm::PatternMatch;

namespace {

// Query the original graph before removing any tags. In particular, the
// backedge of phi(odd seed, (counter | 1) + even step) is visibly odd then.
bool isTagged(Value *value, const DataLayout &layout) {
  if (auto *call = dyn_cast<CallInst>(value)) {
    if (auto *callee = call->getCalledFunction())
      return callee->getName() == "Lread" || callee->getName() == "Llength";
  }
  // KnownBits can lose the low bit when it treats a PHI as a recurrence.
  // Inspect each incoming value independently, without assuming the PHI odd.
  if (auto *phi = dyn_cast<PHINode>(value))
    return llvm::all_of(phi->incoming_values(), [&](Value *incoming) {
      return computeKnownBits(incoming, layout).One[0];
    });
  return computeKnownBits(value, layout).One[0];
}

// Signed comparison of decoded values orders pairs {2n, 2n+1}. With
// x < y, an odd x alone is enough to prevent a false tie-break. With
// x <= y the corresponding operand is y. Reverse these for > and >=.
bool compareTagged(ICmpInst &cmp, const DataLayout &layout,
                   DenseMap<Value *, Value *> &normalized) {
  Value *x, *y;
  if (!cmp.getOperand(0)->getType()->isIntegerTy(64) ||
      !match(cmp.getOperand(0), m_AShr(m_Value(x), m_One())) ||
      !match(cmp.getOperand(1), m_AShr(m_Value(y), m_One())))
    return false;

  bool left = isTagged(x, layout), right = isTagged(y, layout);
  if (!left && !right)
    return false;

  auto pred = cmp.getPredicate();
  bool direct =
      (left && right) ||
      (left && (pred == ICmpInst::ICMP_SLT || pred == ICmpInst::ICMP_SGE)) ||
      (right && (pred == ICmpInst::ICMP_SGT || pred == ICmpInst::ICMP_SLE));
  if (!direct) {
    // Normalize at the original shift, so an invariant bound stays outside
    // the loop. Avoid trading an in-loop shift for another in-loop operation.
    Value *&bound = left ? y : x;
    auto *shift = cast<Instruction>(cmp.getOperand(left ? 1 : 0));
    if (shift->getParent() == cmp.getParent())
      return false;
    auto &tagged = normalized[shift];
    if (!tagged)
      tagged = IRBuilder<>(shift).CreateOr(bound, 1, "tagged.bound");
    bound = tagged;
  }
  cmp.setOperand(0, x);
  cmp.setOperand(1, y);
  return true;
}

Value *simplifyArithmetic(BinaryOperator &op, const DataLayout &layout) {
  Value *x;
  IRBuilder<> builder(&op);
  // Includes increments, decrements and the final tag of an accumulator
  // with an odd seed and even contributions.
  if (match(&op, m_Or(m_Value(x), m_One()))) {
    if (isTagged(x, layout))
      return x;
    Value *b;
    if (match(x, m_c_Add(m_And(m_Value(), m_SpecificInt(-2)), m_Value(b))) &&
        isTagged(b, layout))
      return x;
  }

  // Clearing an odd operand's tag is subtraction by one. This exposes
  // a + b - 1 to instruction selection without assuming signed no-wrap.
  if (match(&op, m_And(m_Value(x), m_SpecificInt(-2))) && isTagged(x, layout))
    return builder.CreateSub(x, ConstantInt::get(x->getType(), 1));

  // Keep the first multiplicand scaled, even for an unknown element type.
  if (match(&op, m_Mul(m_LShr(m_Value(x), m_One()), m_SpecificInt(2))) ||
      match(&op, m_Shl(m_LShr(m_Value(x), m_One()), m_One())))
    return builder.CreateAnd(x, ~uint64_t(1));

  ConstantInt *divisor;
  if (match(&op, m_SRem(m_Value(x), m_ConstantInt(divisor))) &&
      divisor->getValue().isPowerOf2() && !divisor->isNegative() &&
      computeKnownBits(x, layout).isNonNegative())
    return builder.CreateAnd(x, divisor->getValue() - 1);
  return nullptr;
}

// A single-block loop with invariant store addresses and no other memory
// accesses or calls can publish just the last iteration's stores, in order.
// A dedicated exit edge preserves the zero-trip path and exit PHIs.
bool sinkStores(BasicBlock &block) {
  Instruction *term = block.getTerminator();
  if (term->getNumSuccessors() != 2)
    return false;
  BasicBlock *exit = term->getSuccessor(0);
  BasicBlock *other = term->getSuccessor(1);
  if ((exit == &block) == (other == &block))
    return false;
  if (exit == &block)
    exit = other;

  SmallVector<StoreInst *> stores;
  for (Instruction &inst : block) {
    if (auto *store = dyn_cast<StoreInst>(&inst)) {
      auto *ptr = dyn_cast<Instruction>(store->getPointerOperand());
      if (!store->isSimple() || !ptr || ptr->getParent() == &block)
        return false;
      stores.push_back(store);
    } else if (inst.mayReadOrWriteMemory() || isa<CallBase>(inst)) {
      return false;
    }
  }
  if (stores.empty())
    return false;
  BasicBlock *edge = SplitEdge(&block, exit);
  for (StoreInst *store : stores)
    store->moveBefore(*edge, edge->getTerminator()->getIterator());
  return true;
}

// Belem accepts strings and S-expressions too. Only inspect the header
// after checking both argument tags, and retain Belem for diagnostics,
// other object layouts and out-of-range indices.
void specializeArrayRead(CallInst &call) {
  Value *object = call.getArgOperand(0), *index = call.getArgOperand(1);
  BasicBlock *entry = call.getParent();
  Function *fn = entry->getParent();
  LLVMContext &ctx = fn->getContext();
  BasicBlock *slow = entry->splitBasicBlock(call.getIterator(), "elem.generic");
  BasicBlock *join =
      slow->splitBasicBlock(std::next(call.getIterator()), "elem.join");
  BasicBlock *check = BasicBlock::Create(ctx, "elem.check", fn, slow);
  BasicBlock *fast = BasicBlock::Create(ctx, "elem.array", fn, slow);
  BasicBlock *string = BasicBlock::Create(ctx, "elem.string", fn, slow);

  entry->getTerminator()->eraseFromParent();
  IRBuilder<> b(entry);
  Value *ptrTag = b.CreateICmpEQ(b.CreateAnd(object, 1), b.getInt64(0));
  Value *idxTag = b.CreateTrunc(index, b.getInt1Ty());
  Value *valid = b.CreateAnd(ptrTag, b.CreateIsNotNull(object));
  b.CreateCondBr(b.CreateAnd(valid, idxTag), check, slow);

  b.SetInsertPoint(check);
  Value *base = b.CreateIntToPtr(object, b.getPtrTy());
  Value *headerPtr =
      b.CreateGEP(b.getInt8Ty(), base, b.getInt64(-int64_t(DATA_HEADER_SZ)));
  Value *header = b.CreateLoad(b.getInt64Ty(), headerPtr);
  Value *tag = b.CreateAnd(header, TAG(~0));
  Value *offset = b.CreateLShr(index, 1);
  Value *inRange = b.CreateICmpULT(offset, b.CreateLShr(header, 3));
  auto *dispatch = b.CreateSwitch(b.CreateSelect(inRange, tag, b.getInt64(0)),
                                  slow, 2);
  dispatch->addCase(b.getInt64(ARRAY_TAG), fast);
  dispatch->addCase(b.getInt64(STRING_TAG), string);

  b.SetInsertPoint(fast);
  Value *slot = b.CreateGEP(b.getInt64Ty(), base, offset);
  Value *element = b.CreateLoad(b.getInt64Ty(), slot);
  b.CreateBr(join);

  // Match Belem's BOX((char)contents[i]), including host char signedness.
  b.SetInsertPoint(string);
  Value *byte = b.CreateLoad(b.getInt8Ty(), b.CreateGEP(b.getInt8Ty(), base, offset));
  Value *ch = b.CreateIntCast(byte, b.getInt64Ty(), CHAR_MIN < 0);
  Value *boxed = b.CreateOr(b.CreateShl(ch, 1), 1);
  b.CreateBr(join);

  b.SetInsertPoint(join, join->begin());
  PHINode *result = b.CreatePHI(call.getType(), 3);
  call.replaceAllUsesWith(result);
  result->addIncoming(&call, slow);
  result->addIncoming(element, fast);
  result->addIncoming(boxed, string);
}

} // namespace

PreservedAnalyses lllama::FixnumPass::run(Function &function,
                                          FunctionAnalysisManager &) {
  const DataLayout &layout = function.getDataLayout();
  SmallVector<std::pair<Instruction *, Value *>> rewrites;
  SmallVector<CallInst *> reads;
  DenseMap<Value *, Value *> normalized;
  bool changed = false;
  for (Instruction &inst : instructions(function)) {
    if (auto *cmp = dyn_cast<ICmpInst>(&inst)) {
      changed |= compareTagged(*cmp, layout, normalized);
    } else if (auto *op = dyn_cast<BinaryOperator>(&inst)) {
      if (op->getType()->isIntegerTy(64))
        if (Value *replacement = simplifyArithmetic(*op, layout))
          rewrites.emplace_back(op, replacement);
    } else if (auto *call = dyn_cast<CallInst>(&inst)) {
      auto *callee = call->getCalledFunction();
      // Constant indices are common in pattern matching on S-expressions.
      // Avoid expanding those calls into multiple basic blocks.
      if (callee && callee->getName() == "Belem" && call->arg_size() == 2 &&
          call->getType()->isIntegerTy(64) &&
          call->getArgOperand(0)->getType()->isIntegerTy(64) &&
          call->getArgOperand(1)->getType()->isIntegerTy(64) &&
          !isa<ConstantInt>(call->getArgOperand(1)))
        reads.push_back(call);
    }
  }

  for (auto [old, replacement] : reverse(rewrites))
    old->replaceAllUsesWith(replacement);
  changed |= !rewrites.empty() || !reads.empty();
  for (BasicBlock &block : function)
    changed |= sinkStores(block);
  for (CallInst *call : reads)
    specializeArrayRead(*call);
  return changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
}
