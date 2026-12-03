#ifndef LLLAMA_MODULES_HPP
#define LLLAMA_MODULES_HPP

#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

extern "C" {
#include "lllama/bytecode.h"
}

struct ModuleUnit {
  bytecode *bc = nullptr;
  std::string name;
  size_t code_base = 0;
  size_t global_base = 0;
};

struct FunctionSymbol {
  size_t unit = 0;   // index into Program::units
  size_t offset = 0; // bytecode offset inside the unit
};

struct Program {
  std::vector<ModuleUnit> units;
  size_t total_globals = 0;

  std::unordered_map<std::string, FunctionSymbol> functions;
  std::unordered_map<std::string, size_t> globals;

  size_t unit_index_for_code(size_t id, size_t *local_offset) const;
};

Program *load_program(const char *entry,
                      const std::vector<std::string> &search_paths);
void free_program(Program *p);

#endif // LLLAMA_MODULES_HPP
