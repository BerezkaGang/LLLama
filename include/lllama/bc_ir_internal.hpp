#ifndef LLLAMA_BC_IR_INTERNAL_HPP
#define LLLAMA_BC_IR_INTERNAL_HPP

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <utility>

#include "lllama/modules.hpp"

namespace llvm {
class IRBuilderBase;
class Module;
class Value;
} // namespace llvm

llvm::Value *emit_frame_alloc(llvm::Module &mod, llvm::IRBuilderBase &builder,
                              size_t slots);

template <typename... Args> void fatal(const char *fmt, Args &&...args) {
  if constexpr (sizeof...(Args) == 0)
    std::fputs(fmt, stderr);
  else
    std::fprintf(stderr, fmt, std::forward<Args>(args)...);
  std::fflush(stderr);
  std::abort();
}

template <typename... Args>
void fatal(const ModuleUnit &unit, const char *fmt, Args &&...args) {
  std::fprintf(stderr, "%s: ", unit.name.c_str());
  std::fprintf(stderr, fmt, std::forward<Args>(args)...);
  std::fflush(stderr);
  std::abort();
}

enum class BuiltinKind { Regular, ArgsArray };

struct BuiltinFunction {
  const char *name;
  const char *symbol; 
  uint8_t arity;
  BuiltinKind kind;
  bool safepoint = false;
};

inline constexpr BuiltinFunction builtin_functions[] = {
    {"read", "Lread", 0, BuiltinKind::Regular},
    {"write", "Lwrite", 1, BuiltinKind::Regular},
    {"length", "Llength", 1, BuiltinKind::Regular},
    {"string", "Lstring", 1, BuiltinKind::ArgsArray, true},
    {"clone", "Lclone", 1, BuiltinKind::ArgsArray, true},
    {"i__Infix_4343", "Li__Infix_4343", 2, BuiltinKind::ArgsArray, true},
    {"makeArray", "LmakeArray", 1, BuiltinKind::Regular, true},
    {"makeString", "LmakeString", 1, BuiltinKind::Regular, true},
    {"substring", "Lsubstring", 3, BuiltinKind::ArgsArray, true},
    {"compare", "Lcompare", 2, BuiltinKind::Regular},
    {"flatCompare", "LflatCompare", 2, BuiltinKind::Regular},
    {"compareTags", "LcompareTags", 2, BuiltinKind::Regular},
    {"kindOf", "LkindOf", 1, BuiltinKind::Regular},
    {"hash", "Lhash", 1, BuiltinKind::Regular},
    {"fst", "Lfst", 1, BuiltinKind::Regular},
    {"snd", "Lsnd", 1, BuiltinKind::Regular},
    {"matchSubString", "LmatchSubString", 3, BuiltinKind::Regular},
    {"random", "Lrandom", 1, BuiltinKind::Regular},
    {"time", "Ltime", 0, BuiltinKind::Regular},
    {"regexp", "Lregexp", 1, BuiltinKind::Regular},
    {"regexpMatch", "LregexpMatch", 3, BuiltinKind::Regular},
};

inline constexpr size_t BUILTIN_ID_BASE = (size_t)1 << 62;

inline bool find_builtin(std::string_view name, size_t *index) {
  size_t count = sizeof(builtin_functions) / sizeof(builtin_functions[0]);
  for (size_t i = 0; i < count; ++i) {
    if (name == builtin_functions[i].name) {
      *index = i;
      return true;
    }
  }
  return false;
}

#endif // LLLAMA_BC_IR_INTERNAL_HPP
