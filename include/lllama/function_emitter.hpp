#ifndef LLLAMA_FUNCTION_EMITTER_HPP
#define LLLAMA_FUNCTION_EMITTER_HPP

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "lllama/bc_ir.hpp"
#include "lllama/decode.hpp"

#include <llvm/IR/IRBuilder.h>

class FunctionEmitter {
public:
  FunctionEmitter(BCtoIR &owner, llvm::IRBuilder<> &builder);

  void set_block(BCtoIR::BBInfo &info);
  void set_instr_offset(size_t value);
  void set_entry_bb(llvm::BasicBlock *bb);
  void set_frame(llvm::Value *frame, llvm::Value *globals);

  void start_frame();
  llvm::Value *alloc_frame(size_t slots);
  void free_frame(size_t slots);

  llvm::Value *slot_ptr(llvm::Value *base, uint64_t index);

  llvm::BasicBlock *get_bb(std::unordered_map<size_t, BCtoIR::BBInfo> &bb_info,
                           llvm::Function *func, size_t offset);

  void push_value(llvm::Value *v);
  llvm::Value *pop_value();
  llvm::Value *peek_value();
  llvm::Value *spill_operand_stack(size_t count);
  void reload_operand_stack(llvm::Value *base, size_t count);
  llvm::Value *load_closure();
  llvm::Value *designation_address(const Designation &d);

  bool build_instr(byte_reader &reader,
                   std::unordered_map<size_t, BCtoIR::BBInfo> &bb_info,
                   std::vector<size_t> &queue, llvm::Function *func,
                   size_t cur_offset);

  void emit_closure(const Instr &instr);
  void emit_callc(const Instr &instr);
  bool emit_call(const Instr &instr);
  void emit_internal_call(size_t target_id,
                          const BCtoIR::FunctionHeader &header,
                          uint32_t nargs);
  void emit_safepoint_unary(const char *fn_name);
  void emit_safepoint_args_array(const char *fn_name, uint32_t argc);
  void emit_direct_call(const char *fn_name, uint32_t argc);

private:
  llvm::Type *ptr_ty();
  llvm::Type *stack_ptr_ty();
  llvm::Type *void_ty();

  llvm::Value *call_function_table(llvm::Value *cell);

  void sync_gc();

  BCtoIR &owner;
  llvm::IRBuilder<> &builder;
  BCtoIR::BBInfo *cur_bb_info = nullptr;
  llvm::BasicBlock *entry_bb = nullptr;
  llvm::Value *frame_ptr = nullptr;
  llvm::Value *globals_ptr = nullptr;
  llvm::Value *sp_addr = nullptr;  
  llvm::Value *stack_sp = nullptr;
  size_t instr_offset = 0;
};

#endif // LLLAMA_FUNCTION_EMITTER_HPP
