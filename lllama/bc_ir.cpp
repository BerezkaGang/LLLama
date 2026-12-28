#include <cstddef>
#include <cstdio>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>

extern "C" {
#include "bytecode.h"
#include "opcodes.h"
#include "runtime_common.h"
#include "runtime_functions.h"
#include "stack.h"
}

ptrt *lama_globals = nullptr;
ptrt *lama_frame = nullptr;

#include "bc_ir.hpp"
#include "bc_ir_internal.hpp"
#include "decode.hpp"
#include "function_emitter.hpp"
#include "fixnum_pass.hpp"
#include "lllama/log.hpp"
#include "modules.hpp"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <llvm/ADT/StringRef.h>
#include <llvm/ExecutionEngine/Orc/AbsoluteSymbols.h>
#include <llvm/ExecutionEngine/Orc/ExecutionUtils.h>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/ExecutionEngine/Orc/ThreadSafeModule.h>
#include <llvm/IR/CFG.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Transforms/InstCombine/InstCombine.h>
#include <llvm/Transforms/Scalar/GVN.h>
#include <llvm/Transforms/Scalar/Reassociate.h>
#include <llvm/Transforms/Scalar/SimplifyCFG.h>

using namespace llvm;
using namespace llvm::orc;

static void optimize_module(Module &module) {
  PassBuilder pass_builder;
  LoopAnalysisManager loop_am;
  FunctionAnalysisManager function_am;
  CGSCCAnalysisManager cgscc_am;
  ModuleAnalysisManager module_am;

  pass_builder.registerModuleAnalyses(module_am);
  pass_builder.registerCGSCCAnalyses(cgscc_am);
  pass_builder.registerFunctionAnalyses(function_am);
  pass_builder.registerLoopAnalyses(loop_am);
  pass_builder.crossRegisterProxies(loop_am, function_am, cgscc_am, module_am);

  FunctionPassManager function_pm;
  function_pm.addPass(InstCombinePass());
  function_pm.addPass(ReassociatePass());
  function_pm.addPass(GVNPass());
  function_pm.addPass(lllama::FixnumPass());
  function_pm.addPass(SimplifyCFGPass());

  for (Function &function : module) {
    if (!function.isDeclaration())
      function_pm.run(function, function_am);
  }
}

static Value *stack_sp_address(Module &mod, IRBuilderBase &builder) {
  auto *i8_ty = builder.getInt8Ty();
  auto *ptr_ty = builder.getPtrTy();
  auto *active = mod.getOrInsertGlobal("lama_active_stack", ptr_ty);
  Value *stack = builder.CreateLoad(ptr_ty, active);
  return builder.CreateConstGEP1_32(i8_ty, stack, offsetof(lama_stack, sp));
}

Value *emit_frame_alloc(Module &mod, IRBuilderBase &builder, size_t slots) {
  auto *ptr_ty = builder.getPtrTy();
  Value *sp_addr = stack_sp_address(mod, builder);
  Value *sp = builder.CreateLoad(ptr_ty, sp_addr);
  if (slots == 0) {
    return sp;
  }
  Value *frame = builder.CreateGEP(
      builder.getInt8Ty(), sp,
      ConstantInt::getSigned(builder.getIntPtrTy(mod.getDataLayout()),
                             -(int64_t)(slots * sizeof(ptrt))));
  builder.CreateStore(frame, sp_addr);
  return frame;
}

BCtoIR::BCtoIR(const Program &prog, size_t unit_index, LLVMContext &context,
               FunctionTable &function_table)
    : prog{prog}, unit{prog.units[unit_index]}, bc{unit.bc}, context{context},
      function_table{function_table} {
  mod = std::make_unique<Module>("jit", context);

  auto ptr_type = PointerType::get(context, 0);
  globals_gv =
      new GlobalVariable(*mod, ptr_type, false, GlobalValue::ExternalLinkage,
                         nullptr, "lama_globals");
  frame_gv =
      new GlobalVariable(*mod, ptr_type, false, GlobalValue::ExternalLinkage,
                         nullptr, "lama_frame");
}

BCtoIR::~BCtoIR() = default;

GlobalVariable *BCtoIR::get_globals_gv() const { return globals_gv; }
GlobalVariable *BCtoIR::get_frame_gv() const { return frame_gv; }

std::unique_ptr<Module> BCtoIR::get_module() && { return std::move(mod); }

void BCtoIR::configure_target(const Triple &triple, const DataLayout &dl) {
#if LLVM_VERSION_MAJOR >= 21
  mod->setTargetTriple(triple);
#else
  mod->setTargetTriple(triple.str());
#endif
  mod->setDataLayout(dl);
}

BCtoIR::FunctionHeader
BCtoIR::read_function_header(const ModuleUnit &u, size_t function_addr) const {
  byte_reader reader;
  reader_init(&reader, u.bc->code, u.bc->code_size);
  reader_seek(&reader, function_addr);
  Instr begin = read_instr(&reader);

  if (!opcode_is_func_begin(begin.opcode)) {
    fatal(u, "0x%.8zx: expected BEGIN at function entry\n", function_addr);
  }

  return {begin.opcode, begin.operands[0], begin.operands[1]};
}

BCtoIR::FunctionHeader
BCtoIR::read_function_header(size_t function_addr) const {
  return read_function_header(unit, function_addr);
}

size_t BCtoIR::func_id(size_t local_offset) const {
  return unit.code_base + local_offset;
}

size_t BCtoIR::cell_for(size_t func_id) {
  return function_table.cell_for(func_id);
}

const char *BCtoIR::external_name(int32_t ref) const {
  const char *name = bytecode_get_string(bc, -ref - 1);
  if (!name) {
    fatal(unit, "bad external reference %d\n", ref);
  }
  return name;
}

size_t BCtoIR::resolve_global_slot(int32_t index) const {
  if (index >= 0)
    return unit.global_base + (size_t)index;
  const char *name = external_name(index);
  auto it = prog.globals.find(name);
  if (it == prog.globals.end()) {
    fatal(unit, "undefined external global '%s'\n", name);
  }
  return it->second;
}

void BCtoIR::collect_basic_blocks(Function *func, byte_reader &reader,
                                  std::unordered_map<size_t, BBInfo> &bb_info,
                                  std::vector<size_t> &queue) {
  lllama::log_debug("Checking BB\n");
  bool end = false;
  while (!end) {
    size_t offset = reader_pos(&reader);

    lllama::log_debug("0x%.8x:\t", (unsigned int)offset);
    Instr instr = read_instr(&reader);
    if (lllama::debug_enabled()) {
      print_instr(::lllama::log_stream(), &reader, bc, instr);
    }
    switch (instr.opcode) {
    case OP_END:
      end = true;
      break;
    case OP_JMP:
    case OP_CJMP_Z:
    case OP_CJMP_NZ: {
      size_t pos = reader_pos(&reader);
      bb_info[pos].bb = BasicBlock::Create(
          context, std::string("bb") + std::to_string(bb_info.size()), func);
      break;
    }
    case OP_BEGIN:
    case OP_BEGIN_CLOSURE: {
      func_nargs = instr.operands[0];
      func_nlocals = instr.operands[1];
      size_t pos = reader_pos(&reader);
      entry_offset = pos;
      bb_info[pos].bb = BasicBlock::Create(
          context, std::string("bb") + std::to_string(bb_info.size()), func);
      queue.push_back(pos);
      break;
    }
    }
    lllama::log_debug("\n");
  }
}

Function *BCtoIR::build_function(size_t function_addr) {
  func_nargs = 0;
  func_nlocals = 0;
  entry_offset = SIZE_MAX;
  IRBuilder<> builder(context);
  const auto &DL = mod->getDataLayout();
  const auto ptr_ty = builder.getIntPtrTy(DL);
  const auto stack_ptr_ty = builder.getPtrTy();
  FunctionEmitter emit(*this, builder);

  auto prototype = FunctionType::get(ptr_ty, false);
  auto func = Function::Create(prototype, Function::ExternalLinkage,
                               "fun" + std::to_string(func_id(function_addr)),
                               mod.get());
  BasicBlock *entry_bb = BasicBlock::Create(context, "entry", func);
  Value *globals_ptr = nullptr;
  Value *frame_ptr = nullptr;
  std::unordered_map<size_t, BBInfo> bb_info;

  byte_reader reader;
  reader_init(&reader, bc->code, bc->code_size);
  reader_seek(&reader, function_addr);
  std::vector<size_t> queue;

  collect_basic_blocks(func, reader, bb_info, queue);

  lllama::log_debug("Building IR\n");
  builder.SetInsertPoint(entry_bb);
  if (entry_offset != SIZE_MAX) {
    emit.start_frame();
    frame_ptr = emit.alloc_frame(func_nlocals);
    for (uint32_t i = 0; i < func_nlocals; ++i) {
      builder.CreateStore(ConstantInt::get(ptr_ty, BOX(0)),
                          builder.CreateConstGEP1_64(ptr_ty, frame_ptr, i));
    }
    builder.CreateStore(frame_ptr, frame_gv);
    globals_ptr = builder.CreateLoad(stack_ptr_ty, globals_gv);
    builder.CreateBr(emit.get_bb(bb_info, func, entry_offset));
  } else {
    fatal(unit, "no OP_BEGIN at 0x%.8zx\n", function_addr);
  }
  emit.set_entry_bb(entry_bb);
  emit.set_frame(frame_ptr, globals_ptr);

  while (!queue.empty()) {
    size_t cur_offset = queue.back();
    queue.pop_back();
    BBInfo &cur_bb_info = bb_info[cur_offset];
    if (cur_bb_info.visited)
      continue;
    cur_bb_info.visited = true;
    builder.SetInsertPoint(cur_bb_info.bb);
    emit.set_block(cur_bb_info);

    lllama::log_debug("BB %s at 0x%.8x\n", cur_bb_info.bb->getName().data(),
                      (unsigned int)cur_offset);
    for (size_t i = 0; i < cur_bb_info.entry_stack.size(); ++i) {
      cur_bb_info.entry_stack[i] = builder.CreatePHI(ptr_ty, 0);
      cur_bb_info.stack.push_back(cur_bb_info.entry_stack[i]);
    }

    reader_seek(&reader, cur_offset);
    bool end = false;
    while (!end)
      end = emit.build_instr(reader, bb_info, queue, func, cur_offset);
  }

  // fill unvisited basic blocks to pass verify
  for (auto &[offset, info] : bb_info) {
    if (info.bb && !info.visited) {
      builder.SetInsertPoint(info.bb);
      builder.CreateUnreachable();
    }
  }

  lllama::log_debug("Resolving PHI\n");

  for (auto &[cur_offset, cur_bb_info] : bb_info) {
    lllama::log_debug("BB 0x%.8x with entry stack size %zu\n",
                      (unsigned int)cur_offset, cur_bb_info.entry_stack.size());
    for (auto pred_bb_offset : cur_bb_info.pred) {
      auto pred_info = bb_info[pred_bb_offset];
      for (size_t i = 0; i < cur_bb_info.entry_stack.size(); ++i) {
        auto phi = static_cast<PHINode *>(cur_bb_info.entry_stack[i]);
        Value *incoming = pred_info.stack[i];
        phi->addIncoming(incoming, pred_info.bb);
      }
    }
  }
  optimize_module(*mod);
  if (verifyModule(*mod, &errs()))
    errs() << "Module verification failed!\n";
  if (lllama::debug_enabled()) {
    mod->print(errs(), nullptr);
    errs().flush();
  }
  return func;
}

static size_t max_function_cells(const Program &prog) {
  size_t count = sizeof(builtin_functions) / sizeof(builtin_functions[0]);
  for (const ModuleUnit &unit : prog.units) {
    byte_reader reader;
    reader_init(&reader, unit.bc->code, unit.bc->code_size);
    while (reader_pos(&reader) < unit.bc->code_size) {
      Instr instr = read_instr(&reader);
      if (opcode_is_func_begin(instr.opcode))
        ++count;
    }
  }
  return count;
}

class FunctionRegistry : public FunctionTable {
public:
  FunctionRegistry(const Program &prog, LLJIT *jit)
      : prog{prog}, jit{jit}, table(max_function_cells(prog)) {}

  ptrt call(size_t func_id) {
    auto fn = reinterpret_cast<CalleeFn>(get_address(func_id));
    return fn();
  }

  uint64_t table_address() const {
    // published to JIT as @lama_function_table
    return reinterpret_cast<uint64_t>(table.data());
  }

  size_t cell_for(size_t func_id) override {
    auto it = cell_index.find(func_id);
    if (it != cell_index.end()) {
      return it->second;
    }

    size_t cell = cell_func_id.size();
    cell_index.emplace(func_id, cell);
    cell_func_id.push_back(func_id);
    table[cell] = initial_cell(func_id, cell);
    return cell;
  }

  uint64_t resolve_cell(size_t cell) { return get_address(cell_func_id[cell]); }

private:
  using CalleeFn = ptrt (*)();

  CalleeFn initial_cell(size_t func_id, size_t cell) {
    auto it = addresses.find(func_id);
    if (it != addresses.end()) {
      return reinterpret_cast<CalleeFn>(it->second);
    }
    return reinterpret_cast<CalleeFn>(build_resolve_thunk(cell));
  }

  void patch_cell(size_t func_id, uint64_t address) {
    auto it = cell_index.find(func_id);
    if (it != cell_index.end())
      table[it->second] = reinterpret_cast<CalleeFn>(address);
  }

  uint64_t get_address(size_t func_id) {
    auto it = addresses.find(func_id);
    if (it != addresses.end()) {
      return it->second;
    }

    if (func_id >= BUILTIN_ID_BASE) {
      uint64_t address = build_builtin_trampoline(func_id - BUILTIN_ID_BASE);
      patch_cell(func_id, address);
      return address;
    }

    size_t local_offset = 0;
    size_t unit_index = prog.unit_index_for_code(func_id, &local_offset);
    if (unit_index == SIZE_MAX) {
      fatal("function id 0x%zx is not inside any loaded unit\n", func_id);
    }

    lllama::log_debug("\nCompiling function 0x%zx (%s + 0x%zx) on first call\n",
                      func_id, prog.units[unit_index].name.c_str(),
                      local_offset);

    auto context = std::make_unique<LLVMContext>();
    BCtoIR builder(prog, unit_index, *context, *this);
    builder.configure_target(jit->getTargetTriple(), jit->getDataLayout());
    Function *fn = builder.build_function(local_offset);
    std::string name = fn->getName().str();

    auto module = std::move(builder).get_module();
    if (auto err = jit->addIRModule(
            ThreadSafeModule(std::move(module), std::move(context)))) {
      fatal("addIRModule: %s\n", toString(std::move(err)).c_str());
    }

    auto address_or_err = jit->lookup(name);
    if (!address_or_err) {
      fatal("lookup '%s': %s\n", name.c_str(),
            toString(address_or_err.takeError()).c_str());
    }

    uint64_t address = address_or_err->getValue();
    addresses.emplace(func_id, address);
    patch_cell(func_id, address);
    return address;
  }

  uint64_t build_resolve_thunk(size_t cell) {
    auto context = std::make_unique<LLVMContext>();
    auto mod =
        std::make_unique<Module>("fnthunk." + std::to_string(cell), *context);
    auto& triple = jit->getTargetTriple();
#if LLVM_VERSION_MAJOR >= 21
    mod->setTargetTriple(triple);
#else
    mod->setTargetTriple(triple.str());
#endif
    mod->setDataLayout(jit->getDataLayout());

    IRBuilder<> builder(*context);
    const auto &DL = mod->getDataLayout();
    auto val_ty = builder.getIntPtrTy(DL);
    auto ptr_ty = builder.getPtrTy();

    std::string name = "lama_fn_thunk_" + std::to_string(cell);
    Function *thunk =
        Function::Create(FunctionType::get(val_ty, false),
                         Function::ExternalLinkage, name, mod.get());
    BasicBlock *bb = BasicBlock::Create(*context, "entry", thunk);
    builder.SetInsertPoint(bb);

    auto resolve =
        mod->getOrInsertFunction("lama_resolve_function", val_ty, val_ty);
    Value *addr = builder.CreateCall(resolve, ConstantInt::get(val_ty, cell));
    Value *fn = builder.CreateIntToPtr(addr, ptr_ty);
    builder.CreateRet(builder.CreateCall(FunctionType::get(val_ty, false), fn));

    if (verifyModule(*mod, &errs()))
      fatal("resolve thunk verification failed for cell %zu\n", cell);

    if (auto err = jit->addIRModule(
            ThreadSafeModule(std::move(mod), std::move(context)))) {
      fatal("addIRModule (resolve thunk %zu): %s\n", cell,
            toString(std::move(err)).c_str());
    }

    auto address_or_err = jit->lookup(name);
    if (!address_or_err) {
      fatal("lookup '%s': %s\n", name.c_str(),
            toString(address_or_err.takeError()).c_str());
    }

    return address_or_err->getValue();
  }

  uint64_t build_builtin_trampoline(size_t index) {
    const BuiltinFunction &bi = builtin_functions[index];

    auto context = std::make_unique<LLVMContext>();
    auto module =
        std::make_unique<Module>("builtin." + std::to_string(index), *context);
    auto& triple = jit->getTargetTriple();
#if LLVM_VERSION_MAJOR >= 21
    module->setTargetTriple(triple);
#else
    module->setTargetTriple(triple.str());
#endif
    module->setDataLayout(jit->getDataLayout());

    IRBuilder<> builder(*context);
    const auto &DL = module->getDataLayout();
    auto val_ty = builder.getIntPtrTy(DL);
    auto ptr_ty = builder.getPtrTy();

    std::string name = "builtin_" + std::to_string(index);
    Function *fn =
        Function::Create(FunctionType::get(val_ty, false),
                         Function::ExternalLinkage, name, module.get());
    BasicBlock *bb = BasicBlock::Create(*context, "entry", fn);
    builder.SetInsertPoint(bb);

    Value *frame = emit_frame_alloc(*module, builder, 0);

    if (bi.safepoint) {
      auto sync = module->getOrInsertFunction("lama_stack_sync_gc_active",
                                              builder.getVoidTy());
      builder.CreateCall(sync);
    }

    Value *result = nullptr;
    if (bi.kind == BuiltinKind::ArgsArray) {
      auto callee = module->getOrInsertFunction(bi.symbol, val_ty, ptr_ty);
      result = builder.CreateCall(callee, frame);
    } else {
      std::vector<Type *> types(bi.arity, val_ty);
      auto callee = module->getOrInsertFunction(
          bi.symbol, FunctionType::get(val_ty, types, false));
      std::vector<Value *> args;
      for (uint8_t i = 0; i < bi.arity; ++i) {
        args.push_back(builder.CreateLoad(
            val_ty, builder.CreateConstGEP1_64(val_ty, frame, i)));
      }
      result = builder.CreateCall(callee, args);
    }
    builder.CreateRet(result);

    optimize_module(*module);
    if (verifyModule(*module, &errs())) {
      fatal("builtin trampoline verification failed for %s\n", bi.name);
    }

    if (auto err = jit->addIRModule(
            ThreadSafeModule(std::move(module), std::move(context)))) {
      fatal("addIRModule (builtin %s): %s\n", bi.name,
            toString(std::move(err)).c_str());
    }

    auto address_or_err = jit->lookup(name);
    if (!address_or_err) {
      fatal("lookup '%s': %s\n", name.c_str(),
            toString(address_or_err.takeError()).c_str());
    }

    uint64_t address = address_or_err->getValue();
    addresses.emplace(BUILTIN_ID_BASE + index, address);
    return address;
  }

  const Program &prog;
  LLJIT *jit;
  std::unordered_map<size_t, uint64_t> addresses; // compile cache
  std::unordered_map<size_t, size_t> cell_index;  // func_id -> cell
  std::vector<size_t> cell_func_id;               // cell -> func_id
  std::vector<CalleeFn> table;
};

static FunctionRegistry *g_registry = nullptr;

ptrt lama_resolve_function(size_t cell) {
  return g_registry->resolve_cell(cell);
}

static SymbolMap make_absolute_symbols(LLJIT &jit, uint64_t function_table) {
  SymbolMap symbols;

  auto add_function = [&](const char *name, auto *fn) {
    symbols[jit.mangleAndIntern(name)] = ExecutorSymbolDef(
        ExecutorAddr(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(fn))),
        JITSymbolFlags(JITSymbolFlags::Exported | JITSymbolFlags::Callable));
  };
  auto add_data = [&](const char *name, const void *addr) {
    symbols[jit.mangleAndIntern(name)] = ExecutorSymbolDef(
        ExecutorAddr(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(addr))),
        JITSymbolFlags(JITSymbolFlags::Exported));
  };

  add_function("Lread", &Lread);
  add_function("Lwrite", &Lwrite);
  add_function("Llength", &Llength);
  add_function("Belem", &Belem);
  add_function("Bsta", &Bsta);
  add_function("Barray", &Barray);
  add_function("LtagHash", &LtagHash);
  add_function("Bsexp", &Bsexp);
  add_function("Bclosure", &Bclosure);
  add_function("Bstring", &Bstring);
  add_function("Lstring", &Lstring);
  add_function("Btag", &Btag);
  add_function("Barray_patt", &Barray_patt);
  add_function("Bstring_patt", &Bstring_patt);
  add_function("Bboxed_patt", &Bboxed_patt);
  add_function("Bunboxed_patt", &Bunboxed_patt);
  add_function("Barray_tag_patt", &Barray_tag_patt);
  add_function("Bstring_tag_patt", &Bstring_tag_patt);
  add_function("Bsexp_tag_patt", &Bsexp_tag_patt);
  add_function("Bclosure_tag_patt", &Bclosure_tag_patt);
  add_function("Bmatch_failure", &Bmatch_failure);
  add_function("Bprintf", &Bprintf);
  add_function("LmakeArray", &LmakeArray);
  add_function("LmakeString", &LmakeString);
  add_function("Lclone", &Lclone);
  add_function("Li__Infix_4343", &Li__Infix_4343);
  add_function("Lsubstring", &Lsubstring);
  add_function("Lcompare", &Lcompare);
  add_function("LflatCompare", &LflatCompare);
  add_function("LcompareTags", &LcompareTags);
  add_function("LkindOf", &LkindOf);
  add_function("Lhash", &Lhash);
  add_function("Lfst", &Lfst);
  add_function("Lsnd", &Lsnd);
  add_function("LmatchSubString", &LmatchSubString);
  add_function("Lrandom", &Lrandom);
  add_function("Ltime", &Ltime);
  add_function("Lregexp", &Lregexp);
  add_function("LregexpMatch", &LregexpMatch);
  add_function("failure", &failure);
  add_function("Bsprintf", &Bsprintf);
  add_function("lama_resolve_function", &lama_resolve_function);
  add_function("lama_stack_alloc_frame", &lama_stack_alloc_frame);
  add_function("lama_stack_free_frame", &lama_stack_free_frame);
  add_function("lama_stack_sync_gc_active", &lama_stack_sync_gc_active);

  add_data("lama_globals", &lama_globals);
  add_data("lama_frame", &lama_frame);
  add_data("lama_active_stack", &lama_active_stack);

  symbols[jit.mangleAndIntern("lama_function_table")] = ExecutorSymbolDef(
      ExecutorAddr(function_table), JITSymbolFlags(JITSymbolFlags::Exported));

  return symbols;
}

static bool read_entry_header(const ModuleUnit &unit, uint32_t *nargs) {
  byte_reader reader;
  reader_init(&reader, unit.bc->code, unit.bc->code_size);
  reader_seek(&reader, 0);
  Instr instr = read_instr(&reader);
  if (instr.opcode != OP_BEGIN) {
    fprintf(stderr, "%s: unit entry is not a BEGIN function\n",
            unit.name.c_str());
    return false;
  }
  *nargs = instr.operands[0];
  return true;
}

static void run(const Program &prog) {
  InitializeNativeTarget();
  InitializeNativeTargetAsmPrinter();

  auto jit_builder = LLJITBuilder();
  auto jit_or_err = jit_builder.create();
  if (!jit_or_err) {
    fprintf(stderr, "failed to create LLJIT: %s\n",
            toString(jit_or_err.takeError()).c_str());
    return;
  }
  std::unique_ptr<LLJIT> jit = std::move(*jit_or_err);

  FunctionRegistry registry(prog, jit.get());

  if (auto err = jit->getMainJITDylib().define(absoluteSymbols(
          make_absolute_symbols(*jit, registry.table_address())))) {
    fprintf(stderr, "failed to define runtime symbols: %s\n",
            toString(std::move(err)).c_str());
    return;
  }

  auto dylib_generator = DynamicLibrarySearchGenerator::GetForCurrentProcess(
      jit->getDataLayout().getGlobalPrefix());
  if (!dylib_generator) {
    fprintf(stderr, "failed to create dynamic symbol generator: %s\n",
            toString(dylib_generator.takeError()).c_str());
    return;
  }
  jit->getMainJITDylib().addGenerator(std::move(*dylib_generator));

  lama_stack stack;
  if (lama_stack_init(&stack, prog.total_globals) != 0) {
    return;
  }
  lama_stack_activate(&stack);

  lama_globals = stack.globals;
  lama_frame = nullptr;
  g_registry = &registry;

  lllama::log_debug("Stack: %zu globals across %zu units\n", prog.total_globals,
                    prog.units.size());
  lllama::log_debug("Run main\n");

  for (const ModuleUnit &unit : prog.units) {
    uint32_t nargs = 0;
    if (!read_entry_header(unit, &nargs)) {
      break;
    }

    ptrt *args = lama_stack_push_frame(&stack, nargs);
    if (!args) {
      fprintf(stderr, "stack overflow: entry of '%s' needs %u slots\n",
              unit.name.c_str(), nargs);
      break;
    }

    lllama::log_debug("Running unit '%s' (0x%zx)\n", unit.name.c_str(),
                      unit.code_base);
    registry.call(unit.code_base);
    lama_stack_pop_frame(&stack, nargs);
  }

  g_registry = nullptr;
  lama_stack_free(&stack);
}

void run_program(const Program &prog) {
  lllama::log_debug("Modules:                               %zu\n",
                    prog.units.size());
  lllama::log_debug("Number of global variables:            %zu\n",
                    prog.total_globals);
  for (const ModuleUnit &unit : prog.units) {
    lllama::log_debug("   %-32s code 0x%.8zx, globals %zu\n", unit.name.c_str(),
                      unit.code_base, unit.bc->globals_count);
  }
  lllama::log_debug("Code:\n");
  run(prog);
}
