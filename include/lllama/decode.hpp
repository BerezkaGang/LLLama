#ifndef LLLAMA_DECODE_HPP
#define LLLAMA_DECODE_HPP

#include <cstddef>
extern "C" {
#include "bytecode.h"
}

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

struct Designation {
  uint8_t kind;  // 0 = global, 1 = local, 2 = arg, 3 = closure access
  int32_t index;
};

struct Instr {
  static constexpr size_t MAX_OPERANDS = 3;

  uint8_t opcode;
  uint32_t operands[MAX_OPERANDS];
  std::vector<Designation> designations;  // OP_CLOSURE only
};

size_t get_operands_count(uint8_t opcode);
Instr read_instr(byte_reader* reader);
void print_instr(FILE* f, byte_reader* reader, const bytecode *bc, Instr instr);

#endif // LLLAMA_DECODE_HPP
