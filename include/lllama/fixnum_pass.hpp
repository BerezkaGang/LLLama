#pragma once

#include <llvm/IR/PassManager.h>

namespace lllama {

// Runs on Lama JIT functions after GVN has exposed loop-carried values.
struct FixnumPass : llvm::PassInfoMixin<FixnumPass> {
  llvm::PreservedAnalyses run(llvm::Function &function,
                              llvm::FunctionAnalysisManager &analyses);
};

} // namespace lllama
