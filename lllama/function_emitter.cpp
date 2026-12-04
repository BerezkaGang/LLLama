#include "lllama/function_emitter.hpp"

#include "lllama/bc_ir_internal.hpp"
#include "lllama/log.hpp"

#include <cassert>
#include <cstddef>
#include <string_view>

extern "C" {
#include "opcodes.h"
#include "runtime_common.h"
#include "runtime_functions.h"
#include "stack.h"
}

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Module.h>

using namespace llvm;
using BBInfo = BCtoIR::BBInfo;
using FunctionHeader = BCtoIR::FunctionHeader;

namespace {

CmpInst::Predicate map_cmp_op(uint8_t opcode) {
  switch (opcode) {
  case OP_BINOP_LT:
    return CmpInst::ICMP_SLT;
  case OP_BINOP_LE:
    return CmpInst::ICMP_SLE;
  case OP_BINOP_GT:
    return CmpInst::ICMP_SGT;
  case OP_BINOP_GE:
    return CmpInst::ICMP_SGE;
  case OP_BINOP_EQ:
    return CmpInst::ICMP_EQ;
  case OP_BINOP_NE:
    return CmpInst::ICMP_NE;
  default:
    assert(false && "invalid cmp op");
  }
}

template <typename... Ts>
Value *create_binop(uint8_t opcode, Type *ptr_ty, IRBuilder<Ts...> &builder,
                    Value *left, Value *right) {
  switch (opcode) {
  case OP_BINOP_ADD:
    return builder.CreateAdd(left, right);
  case OP_BINOP_SUB:
    return builder.CreateSub(left, right);
  case OP_BINOP_MUL:
    return builder.CreateMul(left, right);
  case OP_BINOP_DIV:
    return builder.CreateSDiv(left, right);
  case OP_BINOP_MOD:
    return builder.CreateSRem(left, right);
  case OP_BINOP_AND:
  case OP_BINOP_OR: {
    auto zero = ConstantInt::get(ptr_ty, 0);
    Value *l = builder.CreateZExt(builder.CreateICmpNE(left, zero), ptr_ty);
    Value *r = builder.CreateZExt(builder.CreateICmpNE(right, zero), ptr_ty);
    return opcode == OP_BINOP_AND ? builder.CreateAnd(l, r)
                                  : builder.CreateOr(l, r);
  }
  }
  CmpInst::Predicate predicate = map_cmp_op(opcode);
  Value *cmp = builder.CreateICmp(predicate, left, right);
  return builder.CreateZExt(cmp, ptr_ty);
}

const char *get_patt_runtime_function(uint8_t opcode) {
  switch (opcode) {
  case OP_PATT_STRING:
    return "Bstring_tag_patt";
  case OP_PATT_ARRAY:
    return "Barray_tag_patt";
  case OP_PATT_SEXP:
    return "Bsexp_tag_patt";
  case OP_PATT_BOXED:
    return "Bboxed_patt";
  case OP_PATT_UNBOXED:
    return "Bunboxed_patt";
  case OP_PATT_CLOSURE:
    return "Bclosure_tag_patt";
  default:
    assert(false && "unreachable");
  }
  return nullptr;
}

} // namespace

FunctionEmitter::FunctionEmitter(BCtoIR &owner, IRBuilder<> &builder)
    : owner(owner), builder(builder) {}

void FunctionEmitter::set_block(BBInfo &info) {
  cur_bb_info = &info;
  stack_sp = frame_ptr;
}
void FunctionEmitter::set_instr_offset(size_t value) { instr_offset = value; }
void FunctionEmitter::set_entry_bb(BasicBlock *bb) { entry_bb = bb; }
void FunctionEmitter::set_frame(Value *frame, Value *globals) {
  frame_ptr = frame;
  globals_ptr = globals;
}

void FunctionEmitter::start_frame() {
  auto *ptr_ty = builder.getPtrTy();
  auto *active = owner.mod->getOrInsertGlobal("lama_active_stack", ptr_ty);
  Value *stack = builder.CreateLoad(ptr_ty, active);
  sp_addr = builder.CreateConstGEP1_32(builder.getInt8Ty(), stack,
                                       offsetof(lama_stack, sp));
  stack_sp = builder.CreateLoad(ptr_ty, sp_addr);
}

Value *FunctionEmitter::alloc_frame(size_t slots) {
  if (slots == 0) {
    return stack_sp;
  }
  Value *frame = builder.CreateGEP(
      builder.getInt8Ty(), stack_sp,
      ConstantInt::getSigned(builder.getIntPtrTy(owner.mod->getDataLayout()),
                             -(int64_t)(slots * sizeof(ptrt))));
  builder.CreateStore(frame, sp_addr);
  stack_sp = frame;
  return frame;
}

void FunctionEmitter::free_frame(size_t slots) {
  if (slots == 0) {
    return;
  }
  Value *new_sp = builder.CreateGEP(
      builder.getInt8Ty(), stack_sp,
      ConstantInt::getSigned(builder.getIntPtrTy(owner.mod->getDataLayout()),
                             (int64_t)(slots * sizeof(ptrt))));
  builder.CreateStore(new_sp, sp_addr);
  stack_sp = new_sp;
}

Value *FunctionEmitter::slot_ptr(Value *base, uint64_t index) {
  return builder.CreateConstGEP1_64(ptr_ty(), base, index);
}

BasicBlock *FunctionEmitter::get_bb(std::unordered_map<size_t, BBInfo> &bb_info,
                                    Function *func, size_t offset) {
  BBInfo &info = bb_info[offset];
  if (!info.bb)
    info.bb = BasicBlock::Create(
        owner.context, std::string("bb") + std::to_string(bb_info.size()),
        func);
  return info.bb;
}

void FunctionEmitter::push_value(Value *v) { cur_bb_info->stack.push_back(v); }

Value *FunctionEmitter::pop_value() {
  if (cur_bb_info->stack.empty()) {
    fatal(owner.unit, "0x%.8zx: operand stack underflow while popping\n",
          instr_offset);
  }
  Value *v = cur_bb_info->stack.back();
  cur_bb_info->stack.pop_back();
  return v;
}

Value *FunctionEmitter::peek_value() {
  if (cur_bb_info->stack.empty()) {
    fatal(owner.unit, "0x%.8zx: operand stack underflow while peeking\n",
          instr_offset);
  }
  return cur_bb_info->stack.back();
}

Value *FunctionEmitter::spill_operand_stack(size_t count) {
  Value *base = alloc_frame(count);
  for (size_t i = 0; i < count; ++i)
    builder.CreateStore(cur_bb_info->stack[i], slot_ptr(base, i));
  return base;
}

void FunctionEmitter::reload_operand_stack(Value *base, size_t count) {
  for (size_t i = 0; i < count; ++i)
    cur_bb_info->stack[i] = builder.CreateLoad(ptr_ty(), slot_ptr(base, i));
}

Value *FunctionEmitter::load_closure() {
  Value *closure_val = builder.CreateLoad(
      ptr_ty(),
      slot_ptr(frame_ptr, (uint64_t)owner.func_nlocals + owner.func_nargs));
  return builder.CreateIntToPtr(closure_val, stack_ptr_ty());
}

void FunctionEmitter::sync_gc() {
  auto sync =
      owner.mod->getOrInsertFunction("lama_stack_sync_gc_active", void_ty());
  builder.CreateCall(sync);
}

Value *FunctionEmitter::call_function_table(Value *cell) {
  auto function_table_gv = owner.mod->getOrInsertGlobal(
      "lama_function_table", ArrayType::get(stack_ptr_ty(), 0));
  Value *slot = builder.CreateGEP(stack_ptr_ty(), function_table_gv, cell);
  Value *fn = builder.CreateLoad(stack_ptr_ty(), slot);
  return builder.CreateCall(FunctionType::get(ptr_ty(), false), fn);
}

Value *FunctionEmitter::designation_address(const Designation &d) {
  switch (d.kind) {
  case 0x0: // GLO
    return slot_ptr(globals_ptr, owner.resolve_global_slot(d.index));
  case 0x1: // LOC
    return slot_ptr(frame_ptr, d.index);
  case 0x2: // ARG
    return slot_ptr(frame_ptr, owner.func_nlocals + d.index);
  case 0x3: // CLO
    return slot_ptr(load_closure(), d.index + 1);
  }
  fatal(owner.unit, "unknown closure designation kind %u\n", d.kind);
  return nullptr;
}

void FunctionEmitter::emit_closure(const Instr &instr) {
  size_t total = cur_bb_info->stack.size();
  Value *prefix_spill = total > 0 ? spill_operand_stack(total) : nullptr;

  size_t captures = instr.designations.size();
  IRBuilder<> alloca_builder(entry_bb->getTerminator());
  Value *args = alloca_builder.CreateAlloca(
      ptr_ty(), alloca_builder.getInt64(captures + 1));
  int32_t target = (int32_t)instr.operands[0];
  size_t target_id;
  if (target >= 0) {
    target_id = owner.func_id((size_t)target);
  } else {
    const char *name = owner.external_name(target);
    auto it = owner.prog.functions.find(name);
    if (it != owner.prog.functions.end()) {
      const ModuleUnit &tu = owner.prog.units[it->second.unit];
      FunctionHeader header = owner.read_function_header(tu, it->second.offset);
      if (header.opcode != OP_BEGIN && header.opcode != OP_BEGIN_CLOSURE) {
        fatal(owner.unit, "closure target '%s' is not a function\n", name);
      }
      target_id = tu.code_base + it->second.offset;
    } else {
      size_t builtin_index = 0;
      if (!find_builtin(name, &builtin_index))
        fatal(owner.unit,
              "cannot create a closure over runtime function '%s'\n", name);
      target_id = BUILTIN_ID_BASE + builtin_index;
    }
  }
  size_t cell = owner.cell_for(target_id);
  builder.CreateStore(ConstantInt::get(ptr_ty(), (uint64_t)cell),
                      slot_ptr(args, 0));

  for (size_t i = 0; i < captures; ++i) {
    const Designation &d = instr.designations[i];
    Value *address = designation_address(d);
    Value *captured = builder.CreateLoad(ptr_ty(), address);
    builder.CreateStore(captured, slot_ptr(args, i + 1));
  }

  sync_gc();
  auto bclosure = owner.mod->getOrInsertFunction("Bclosure", ptr_ty(),
                                                 stack_ptr_ty(), ptr_ty());
  Value *result = builder.CreateCall(
      bclosure, {args, ConstantInt::get(ptr_ty(), BOX(captures))});

  if (prefix_spill) {
    reload_operand_stack(prefix_spill, total);
    free_frame(total);
  }

  push_value(result);
}

void FunctionEmitter::emit_callc(const Instr &instr) {
  auto n = instr.operands[0];
  size_t total = cur_bb_info->stack.size();
  size_t prefix = total - n - 1;
  Value *prefix_spill = prefix > 0 ? spill_operand_stack(prefix) : nullptr;

  Value *args = alloc_frame((uint64_t)n + 1);

  for (uint32_t i = n; i > 0; --i) {
    Value *arg = pop_value();
    builder.CreateStore(arg, slot_ptr(args, i - 1));
  }

  Value *closure = pop_value();
  builder.CreateStore(closure, slot_ptr(args, n));

  Value *closure_ptr_value = builder.CreateIntToPtr(closure, stack_ptr_ty());

  Value *cell = builder.CreateLoad(ptr_ty(), slot_ptr(closure_ptr_value, 0));
  Value *result = call_function_table(cell);

  free_frame((uint64_t)n + 1);

  if (prefix_spill) {
    reload_operand_stack(prefix_spill, prefix);
    free_frame(prefix);
  }

  push_value(result);
}

bool FunctionEmitter::emit_call(const Instr &instr) {
  int32_t target = (int32_t)instr.operands[0];
  uint32_t nargs = instr.operands[1];

  if (target < 0) {
    const char *name = owner.external_name(target);
    std::string_view name_view{name};
    lllama::log_debug("External func: %s\n", name);

    auto sym = owner.prog.functions.find(name);
    if (sym != owner.prog.functions.end()) {
      const ModuleUnit &tu = owner.prog.units[sym->second.unit];
      FunctionHeader header =
          owner.read_function_header(tu, sym->second.offset);
      if (header.opcode != OP_BEGIN) {
        fatal(owner.unit, "CALL to '%s', which is a closure entry\n", name);
      }
      emit_internal_call(tu.code_base + sym->second.offset, header, nargs);
    } else if (name_view == "read") {
      auto ext_func = owner.mod->getOrInsertFunction("Lread", ptr_ty());
      push_value(builder.CreateCall(ext_func));
    } else if (name_view == "write") {
      auto ext_func =
          owner.mod->getOrInsertFunction("Lwrite", ptr_ty(), ptr_ty());
      Value *arg = pop_value();
      push_value(builder.CreateCall(ext_func, arg));
    } else if (name_view == "length") {
      auto ext_func =
          owner.mod->getOrInsertFunction("Llength", ptr_ty(), ptr_ty());
      Value *arg = pop_value();
      push_value(builder.CreateCall(ext_func, arg));
    } else if (name_view == "string") {
      size_t total = cur_bb_info->stack.size();
      Value *spill = spill_operand_stack(total);
      Value *args_ptr = builder.CreateConstGEP1_64(ptr_ty(), spill, total - 1);

      sync_gc();
      auto lstring =
          owner.mod->getOrInsertFunction("Lstring", ptr_ty(), stack_ptr_ty());
      Value *result = builder.CreateCall(lstring, args_ptr);

      size_t prefix = total - 1;
      reload_operand_stack(spill, prefix);
      cur_bb_info->stack.resize(prefix);

      free_frame(total);

      push_value(result);
    } else if (name_view == "makeArray") {
      emit_safepoint_unary("LmakeArray");
    } else if (name_view == "makeString") {
      emit_safepoint_unary("LmakeString");
    } else if (name_view == "clone") {
      emit_safepoint_args_array("Lclone", nargs);
    } else if (name_view == "i__Infix_4343") {
      emit_safepoint_args_array("Li__Infix_4343", nargs); // ++
    } else if (name_view == "substring") {
      emit_safepoint_args_array("Lsubstring", nargs);
    } else if (name_view == "compare") {
      emit_direct_call("Lcompare", 2);
    } else if (name_view == "flatCompare") {
      emit_direct_call("LflatCompare", 2);
    } else if (name_view == "compareTags") {
      emit_direct_call("LcompareTags", 2);
    } else if (name_view == "kindOf") {
      emit_direct_call("LkindOf", 1);
    } else if (name_view == "hash") {
      emit_direct_call("Lhash", 1);
    } else if (name_view == "fst") {
      emit_direct_call("Lfst", 1);
    } else if (name_view == "snd") {
      emit_direct_call("Lsnd", 1);
    } else if (name_view == "matchSubString") {
      emit_direct_call("LmatchSubString", 3);
    } else if (name_view == "random") {
      emit_direct_call("Lrandom", 1);
    } else if (name_view == "time") {
      emit_direct_call("Ltime", 0);
    } else if (name_view == "regexp") {
      emit_direct_call("Lregexp", 1);
    } else if (name_view == "regexpMatch") {
      emit_direct_call("LregexpMatch", 3);
    } else if (name_view == "sprintf") {
      uint32_t argc = nargs;
      if (argc == 0) {
        fatal(owner.unit, "0x%.8zx: sprintf called without a format string\n",
              instr_offset);
      }
      std::vector<Value *> call_args(argc);
      for (uint32_t i = argc; i > 0; --i) {
        call_args[i - 1] = pop_value();
      }

      size_t total = cur_bb_info->stack.size();
      Value *prefix_spill = nullptr;
      if (total > 0) {
        prefix_spill = spill_operand_stack(total);
      }

      std::vector<Value *> varargs;
      auto one = ConstantInt::get(ptr_ty(), 1);
      auto zero = ConstantInt::get(ptr_ty(), 0);
      if (argc > 0) {
        call_args[0] = builder.CreateIntToPtr(call_args[0], stack_ptr_ty());
        for (uint32_t i = 1; i < argc; ++i) {
          Value *arg = call_args[i];
          Value *is_boxed =
              builder.CreateICmpNE(builder.CreateAnd(arg, one), zero);
          varargs.push_back(builder.CreateSelect(
              is_boxed, builder.CreateAShr(arg, one), arg));
        }
      }

      sync_gc();
      auto fn = owner.mod->getOrInsertFunction(
          "Bsprintf", FunctionType::get(ptr_ty(), {stack_ptr_ty()}, true));
      std::vector<Value *> args{call_args[0]};
      args.insert(args.end(), varargs.begin(), varargs.end());
      Value *result = builder.CreateCall(fn, args);

      if (prefix_spill) {
        reload_operand_stack(prefix_spill, total);
        free_frame(total);
      }
      push_value(result);
    } else if (name_view == "printf" || name_view == "failure") {
      bool is_failure = name_view == "failure";
      uint32_t argc = nargs;
      if (argc == 0) {
        fatal(owner.unit, "0x%.8zx: %s called without a format string\n",
              instr_offset, name);
      }

      std::vector<Value *> call_args(argc);
      for (uint32_t i = argc; i > 0; --i) {
        call_args[i - 1] = pop_value();
      }

      std::vector<Value *> varargs;
      auto one = ConstantInt::get(ptr_ty(), 1);
      auto zero = ConstantInt::get(ptr_ty(), 0);
      call_args[0] = builder.CreateIntToPtr(call_args[0], stack_ptr_ty());
      for (uint32_t i = 1; i < argc; ++i) {
        Value *arg = call_args[i];
        Value *is_boxed =
            builder.CreateICmpNE(builder.CreateAnd(arg, one), zero);
        Value *unboxed =
            builder.CreateSelect(is_boxed, builder.CreateAShr(arg, one), arg);
        varargs.push_back(unboxed);
      }

      auto fn = owner.mod->getOrInsertFunction(
          is_failure ? "failure" : "Bprintf",
          FunctionType::get(void_ty(), {stack_ptr_ty()}, true));
      std::vector<Value *> args{call_args[0]};
      args.insert(args.end(), varargs.begin(), varargs.end());
      builder.CreateCall(fn, args);

      if (is_failure) {
        // failure never returns
        builder.CreateUnreachable();
        return true;
      }
      // printf result is always 0
      push_value(ConstantInt::get(ptr_ty(), BOX(0)));
    } else {
      fatal(owner.unit, "undefined external function '%s'\n", name);
    }
  } else {
    FunctionHeader header = owner.read_function_header((size_t)target);
    if (header.opcode != OP_BEGIN) {
      fatal(owner.unit, "CALL to a closure entry at 0x%zx\n", (size_t)target);
    }
    emit_internal_call(owner.func_id((size_t)target), header, nargs);
  }
  return false;
}

bool FunctionEmitter::build_instr(
    byte_reader &reader, std::unordered_map<size_t, BCtoIR::BBInfo> &bb_info,
    std::vector<size_t> &queue, Function *func, size_t cur_offset) {
  bool end = false;
  size_t offset = reader_pos(&reader);
  set_instr_offset(offset);
  lllama::log_debug("0x%.8x:\t", (unsigned int)offset);
  Instr instr = read_instr(&reader);
  if (lllama::debug_enabled()) {
    print_instr(::lllama::log_stream(), &reader, owner.bc, instr);
    std::fputc('\n', ::lllama::log_stream());
  }
  size_t next_offset = reader_pos(&reader);

  switch (instr.opcode) {
  case OP_BINOP_ADD:
  case OP_BINOP_SUB:
  case OP_BINOP_MUL:
  case OP_BINOP_DIV:
  case OP_BINOP_MOD:
  case OP_BINOP_LT:
  case OP_BINOP_LE:
  case OP_BINOP_GT:
  case OP_BINOP_GE:
  case OP_BINOP_EQ:
  case OP_BINOP_NE:
  case OP_BINOP_AND:
  case OP_BINOP_OR: {
    auto right = pop_value();
    auto left = pop_value();
    auto one = ConstantInt::get(ptr_ty(), 1);
    left = builder.CreateAShr(left, one);
    right = builder.CreateAShr(right, one);
    auto res = create_binop(instr.opcode, ptr_ty(), builder, left, right);
    // BOX
    res = builder.CreateShl(res, one);
    res = builder.CreateOr(res, one);
    push_value(res);
    break;
  }

  case OP_CONST: {
    auto value = instr.operands[0];
    auto val = ConstantInt::get(ptr_ty(), BOX(value));
    push_value(val);
    break;
  }

  case OP_STRING: { // safepoint
    const char *s = bytecode_get_string(owner.bc, instr.operands[0]);
    push_value(ConstantInt::get(ptr_ty(), (uint64_t)(uintptr_t)s));

    size_t total = cur_bb_info->stack.size();
    Value *spill = spill_operand_stack(total);
    Value *args_ptr = builder.CreateConstGEP1_64(ptr_ty(), spill, total - 1);

    sync_gc();
    auto bstring =
        owner.mod->getOrInsertFunction("Bstring", ptr_ty(), stack_ptr_ty());
    Value *result = builder.CreateCall(bstring, args_ptr);

    size_t prefix = total - 1;
    reload_operand_stack(spill, prefix);
    cur_bb_info->stack.resize(prefix);

    free_frame(total);

    push_value(result);
    break;
  }

  case OP_SEXP: { // safepoint
    auto n = instr.operands[1];

    const char *tag = bytecode_get_string(owner.bc, instr.operands[0]);
    Value *tag_val =
        ConstantInt::get(ptr_ty(), (uint64_t)LtagHash((char *)tag));
    push_value(tag_val);

    size_t total = cur_bb_info->stack.size();
    size_t argc = (size_t)n + 1;
    Value *spill = spill_operand_stack(total);
    Value *args_ptr = builder.CreateConstGEP1_64(ptr_ty(), spill, total - argc);

    sync_gc();
    auto bsexp = owner.mod->getOrInsertFunction("Bsexp", ptr_ty(),
                                                stack_ptr_ty(), ptr_ty());
    Value *result = builder.CreateCall(
        bsexp, {args_ptr, ConstantInt::get(ptr_ty(), BOX(n + 1))});

    size_t prefix = total - argc;
    reload_operand_stack(spill, prefix);
    cur_bb_info->stack.resize(prefix);

    free_frame(total);

    push_value(result);
    break;
  }

  case OP_END: {
    Value *result = pop_value();
    free_frame(owner.func_nlocals);
    builder.CreateRet(result);
    end = true;
    break;
  }

  case OP_STI:
  case OP_LDA_GLO:
  case OP_LDA_LOC:
  case OP_LDA_ARG:
  case OP_LDA_CLO:
    fatal(owner.unit, "0x%.8zx: unsupported opcode %s (indirect assignment)\n",
          offset, opcode_to_string(instr.opcode));

  case OP_STA: {
    Value *value = pop_value();
    Value *index = pop_value();
    Value *container = pop_value();
    auto sta = owner.mod->getOrInsertFunction("Bsta", ptr_ty(), ptr_ty(),
                                              ptr_ty(), ptr_ty());
    push_value(builder.CreateCall(sta, {container, index, value}));
    break;
  }

  case OP_DROP:
    pop_value();
    break;

  case OP_DUP: {
    auto value = peek_value();
    push_value(value);
    break;
  }

  case OP_SWAP:
    if (cur_bb_info->stack.size() < 2) {
      fatal(owner.unit, "0x%.8zx: SWAP needs two operands\n", offset);
    }
    std::swap(*(cur_bb_info->stack.end() - 1), *(cur_bb_info->stack.end() - 2));
    break;

  case OP_ELEM: {
    Value *index = pop_value();
    Value *container = pop_value();
    auto elem =
        owner.mod->getOrInsertFunction("Belem", ptr_ty(), ptr_ty(), ptr_ty());
    push_value(builder.CreateCall(elem, {container, index}));
    break;
  }

  case OP_JMP:
  case OP_CJMP_Z:
  case OP_CJMP_NZ: {
    auto target = (size_t)instr.operands[0];

    if (instr.opcode != OP_JMP) {
      auto operand = pop_value();
      queue.push_back(next_offset);
      bb_info[next_offset].pred.push_back(cur_offset);
      if (bb_info[next_offset].entry_stack.size() < cur_bb_info->stack.size()) {
        bb_info[next_offset].entry_stack.resize(cur_bb_info->stack.size());
      }

      auto cond = builder.CreateICmp(
          instr.opcode == OP_CJMP_Z ? CmpInst::ICMP_EQ : CmpInst::ICMP_NE,
          operand, ConstantInt::get(ptr_ty(), BOX(0)));

      builder.CreateCondBr(cond, get_bb(bb_info, func, target),
                           get_bb(bb_info, func, next_offset));
    } else {
      builder.CreateBr(get_bb(bb_info, func, target));
    }

    queue.push_back(target);
    bb_info[target].pred.push_back(cur_offset);
    if (bb_info[target].entry_stack.size() < cur_bb_info->stack.size()) {
      bb_info[target].entry_stack.resize(cur_bb_info->stack.size());
    }
    end = true;
    break;
  }

  case OP_LD_LOC:
  case OP_LD_ARG:
  case OP_LD_CLO:
  case OP_ST_LOC:
  case OP_ST_ARG:
  case OP_ST_CLO:
  case OP_ST_GLO:
  case OP_LD_GLO: {
    uint8_t loc_kind = instr.opcode & 0x0f;
    uint8_t mem_kind = instr.opcode & 0xf0;
    auto no = instr.operands[0];
    Value *address = designation_address({loc_kind, (int32_t)no});
    if (mem_kind == 0x20) { // LD
      auto val = builder.CreateLoad(ptr_ty(), address);
      push_value(val);
    } else { // ST
      builder.CreateStore(peek_value(), address);
    }
    break;
  }

  case OP_BEGIN:
    break;

  case OP_BEGIN_CLOSURE:
    break;

  case OP_CLOSURE:
    emit_closure(instr);
    break;

  case OP_CALLC:
    emit_callc(instr);
    break;

  case OP_ARRAY: {
    auto n = instr.operands[0];
    Value *value = pop_value();
    auto patt = owner.mod->getOrInsertFunction("Barray_patt", ptr_ty(),
                                               ptr_ty(), ptr_ty());
    push_value(
        builder.CreateCall(patt, {value, ConstantInt::get(ptr_ty(), BOX(n))}));
    break;
  }

  case OP_LINE:
    break;

  case OP_CALL:
    end = emit_call(instr);
    break;

  case OP_TAG: {
    auto n = instr.operands[1];
    const char *tag = bytecode_get_string(owner.bc, instr.operands[0]);
    Value *value = pop_value();
    Value *tag_val =
        ConstantInt::get(ptr_ty(), (uint64_t)LtagHash((char *)tag));
    auto btag = owner.mod->getOrInsertFunction("Btag", ptr_ty(), ptr_ty(),
                                               ptr_ty(), ptr_ty());
    push_value(builder.CreateCall(
        btag, {value, tag_val, ConstantInt::get(ptr_ty(), BOX(n))}));
    break;
  }

  case OP_FAIL:
  case OP_FAIL_KEEP: {
    Value *value = (instr.opcode == OP_FAIL) ? pop_value() : peek_value();
    auto fail = owner.mod->getOrInsertFunction(
        "Bmatch_failure", void_ty(), ptr_ty(), ptr_ty(), ptr_ty(), ptr_ty());
    builder.CreateCall(
        fail, {
                  value,
                  ConstantInt::get(
                      ptr_ty(), (uint64_t)(uintptr_t)owner.unit.name.c_str()),
                  ConstantInt::get(ptr_ty(), BOX(instr.operands[0])),
                  ConstantInt::get(ptr_ty(), BOX(instr.operands[1])),
              });
    break;
  }

  case OP_PATT_STR_CMP: {
    Value *pattern_string = pop_value();
    Value *value = pop_value();
    auto patt = owner.mod->getOrInsertFunction("Bstring_patt", ptr_ty(),
                                               ptr_ty(), ptr_ty());
    push_value(builder.CreateCall(patt, {value, pattern_string}));
    break;
  }

  case OP_PATT_STRING:
  case OP_PATT_ARRAY:
  case OP_PATT_SEXP:
  case OP_PATT_BOXED:
  case OP_PATT_UNBOXED:
  case OP_PATT_CLOSURE: {
    Value *value = pop_value();
    const char *function_name = get_patt_runtime_function(instr.opcode);
    auto patt =
        owner.mod->getOrInsertFunction(function_name, ptr_ty(), ptr_ty());
    push_value(builder.CreateCall(patt, value));
    break;
  }

  case OP_BARRAY: {
    auto n = instr.operands[0];
    size_t total = cur_bb_info->stack.size();
    Value *spill = spill_operand_stack(total);
    Value *args_ptr = builder.CreateConstGEP1_64(ptr_ty(), spill, total - n);

    sync_gc();
    auto barray = owner.mod->getOrInsertFunction("Barray", ptr_ty(),
                                                 stack_ptr_ty(), ptr_ty());
    Value *result = builder.CreateCall(
        barray, {args_ptr, ConstantInt::get(ptr_ty(), BOX(n))});

    size_t prefix = total - n;
    reload_operand_stack(spill, prefix);
    cur_bb_info->stack.resize(prefix);

    free_frame(total);

    push_value(result);
    break;
  }

  case OP_EOF:
  default:
    fatal(owner.unit, "0x%.8zx: unexpected %s (missing END?)\n", offset,
          opcode_to_string(instr.opcode));
  }
  lllama::log_debug("stack size: %zu\n", cur_bb_info->stack.size());
  return end;
}

void FunctionEmitter::emit_internal_call(size_t target_id,
                                         const FunctionHeader &header,
                                         uint32_t nargs) {
  if (nargs != header.nargs) {
    fatal(owner.unit,
          "0x%.8zx: call passes %u args, function 0x%zx expects %u\n",
          instr_offset, nargs, target_id, header.nargs);
  }

  size_t total = cur_bb_info->stack.size();
  size_t prefix = total - nargs;
  Value *prefix_spill = nullptr;
  if (prefix > 0) {
    prefix_spill = spill_operand_stack(prefix);
  }

  Value *arg_area = alloc_frame(nargs);

  for (uint32_t i = nargs; i > 0; --i) {
    Value *arg = pop_value();
    builder.CreateStore(arg, slot_ptr(arg_area, i - 1));
  }

  size_t cell = owner.cell_for(target_id);
  Value *result =
      call_function_table(ConstantInt::get(ptr_ty(), (uint64_t)cell));
  builder.CreateStore(frame_ptr, owner.frame_gv);

  free_frame(nargs);

  if (prefix_spill) {
    reload_operand_stack(prefix_spill, prefix);
    free_frame(prefix);
  }

  push_value(result);
}

void FunctionEmitter::emit_safepoint_unary(const char *fn_name) {
  size_t total = cur_bb_info->stack.size();
  Value *spill = spill_operand_stack(total);
  size_t prefix = total - 1;
  Value *arg = builder.CreateLoad(
      ptr_ty(), builder.CreateConstGEP1_64(ptr_ty(), spill, prefix));

  sync_gc();
  auto fn = owner.mod->getOrInsertFunction(fn_name, ptr_ty(), ptr_ty());
  Value *result = builder.CreateCall(fn, arg);

  reload_operand_stack(spill, prefix);
  cur_bb_info->stack.resize(prefix);
  free_frame(total);
  push_value(result);
}

void FunctionEmitter::emit_safepoint_args_array(const char *fn_name,
                                                uint32_t argc) {
  size_t total = cur_bb_info->stack.size();
  size_t prefix = total - argc;
  Value *spill = spill_operand_stack(total);
  Value *args_ptr = builder.CreateConstGEP1_64(ptr_ty(), spill, prefix);

  sync_gc();
  auto fn = owner.mod->getOrInsertFunction(fn_name, ptr_ty(), stack_ptr_ty());
  Value *result = builder.CreateCall(fn, args_ptr);

  reload_operand_stack(spill, prefix);
  cur_bb_info->stack.resize(prefix);
  free_frame(total);
  push_value(result);
}

void FunctionEmitter::emit_direct_call(const char *fn_name, uint32_t argc) {
  std::vector<Value *> args(argc);
  for (uint32_t i = argc; i > 0; --i) {
    args[i - 1] = pop_value();
  }
  std::vector<Type *> types(argc, ptr_ty());
  auto fn = owner.mod->getOrInsertFunction(
      fn_name, FunctionType::get(ptr_ty(), types, false));
  push_value(builder.CreateCall(fn, args));
}

Type *FunctionEmitter::ptr_ty() {
  return builder.getIntPtrTy(owner.mod->getDataLayout());
}
Type *FunctionEmitter::stack_ptr_ty() { return builder.getPtrTy(); }
Type *FunctionEmitter::void_ty() { return builder.getVoidTy(); }
