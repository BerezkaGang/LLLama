#ifndef LLLAMA_BC_IR_HPP
#define LLLAMA_BC_IR_HPP

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

extern "C" {
#include "lllama/bytecode.h"
}

namespace llvm {
class BasicBlock;
class DataLayout;
class Function;
class GlobalVariable;
class LLVMContext;
class Module;
class Triple;
class Type;
class Value;
} // namespace llvm

struct Program;
struct ModuleUnit;

class FunctionEmitter;

class FunctionTable {
public:
  virtual ~FunctionTable() = default;
  virtual size_t cell_for(size_t func_id) = 0;
};

class BCtoIR {
  friend class FunctionEmitter;

public:
  struct BBInfo {
    llvm::BasicBlock *bb;
    std::vector<llvm::Value *> stack;
    std::vector<llvm::Value *> entry_stack; // Phi nodes
    bool visited = false;
    std::vector<size_t> pred;
    size_t spilled_values = 0;
  };

  struct FunctionHeader {
    uint8_t opcode = 0;
    uint32_t nargs = 0;
    uint32_t nlocals = 0;
  };

  BCtoIR(const Program &prog, size_t unit_index, llvm::LLVMContext &context,
         FunctionTable &function_table);
  ~BCtoIR();

  BCtoIR(const BCtoIR &) = delete;
  BCtoIR &operator=(const BCtoIR &) = delete;

  llvm::GlobalVariable *get_globals_gv() const;
  llvm::GlobalVariable *get_frame_gv() const;

  std::unique_ptr<llvm::Module> get_module() &&;

  void configure_target(const llvm::Triple &triple,
                        const llvm::DataLayout &dl);

  FunctionHeader read_function_header(const ModuleUnit &u,
                                      size_t function_addr) const;
  FunctionHeader read_function_header(size_t function_addr) const;

  size_t func_id(size_t local_offset) const;

  size_t cell_for(size_t func_id);

  const char *external_name(int32_t ref) const;

  size_t resolve_global_slot(int32_t index) const;

  llvm::Function *build_function(size_t function_addr);

private:
  void collect_basic_blocks(llvm::Function *func, byte_reader &reader,
                            std::unordered_map<size_t, BBInfo> &bb_info,
                            std::vector<size_t> &queue);

  const Program &prog;
  const ModuleUnit &unit;
  const bytecode *bc;
  llvm::LLVMContext &context;
  FunctionTable &function_table;
  std::unique_ptr<llvm::Module> mod;
  llvm::GlobalVariable *globals_gv = nullptr;
  llvm::GlobalVariable *frame_gv = nullptr;
  size_t entry_offset = SIZE_MAX;

  uint32_t func_nargs = 0;
  uint32_t func_nlocals = 0;
};

void run_program(const Program &prog);

#endif // LLLAMA_BC_IR_HPP
