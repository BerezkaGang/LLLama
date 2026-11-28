#ifndef LLLAMA_STACK_H
#define LLLAMA_STACK_H

#include <stddef.h>

#include "runtime_common.h"

typedef struct {
  ptrt *base;    
  ptrt *end;     
  ptrt *globals; 
  ptrt *sp;      
  size_t size;   
} lama_stack;

int lama_stack_init(lama_stack *s, size_t globals_count);
ptrt *lama_stack_push_frame(lama_stack *s, size_t slots);
void lama_stack_pop_frame(lama_stack *s, size_t slots);
void lama_stack_sync_gc(lama_stack *s);
void lama_stack_free(lama_stack *s);
void lama_stack_activate(lama_stack *s);
ptrt *lama_stack_alloc_frame(size_t slots);
void lama_stack_free_frame(size_t slots);

extern lama_stack *lama_active_stack;

void lama_stack_sync_gc_active(void);

#endif // LLLAMA_STACK_H
