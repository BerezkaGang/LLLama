#define _DEFAULT_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "stack.h"

extern size_t __gc_stack_top;
extern size_t __gc_stack_bottom;
extern void __init(void);
extern void __shutdown(void);

#define LAMA_STACK_SIZE (8 * 1024 * 1024)

static void *lama_mmap(size_t size) {
  void *mem = mmap(NULL, size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  return mem == MAP_FAILED ? NULL : mem;
}

int lama_stack_init(lama_stack *s, size_t globals_count) {
  size_t words = LAMA_STACK_SIZE / sizeof(ptrt);

  if (globals_count > words) {
    fprintf(stderr, "lama_stack_init: too many globals (%zu)\n", globals_count);
    return -1;
  }

  void *mem = lama_mmap(LAMA_STACK_SIZE);

  if (!mem) {
    perror("lama_stack_init: mmap");
    return -1;
  }

  s->base = mem;
  s->size = LAMA_STACK_SIZE;
  s->end = s->base + words;
  s->globals = s->end - globals_count;

  for (size_t i = 0; i < globals_count; ++i) {
    s->globals[i] = BOX(0);
  }

  s->sp = s->globals;

  __init();
  lama_stack_sync_gc(s);

  return 0;
}

ptrt *lama_stack_push_frame(lama_stack *s, size_t slots) {
  size_t available = (size_t)(s->sp - s->base);

  s->sp -= slots;

  for (size_t i = 0; i < slots; ++i) {
    s->sp[i] = BOX(0);
  }

  lama_stack_sync_gc(s);
  return s->sp;
}

void lama_stack_pop_frame(lama_stack *s, size_t slots) {
  s->sp += slots;
  lama_stack_sync_gc(s);
}

void lama_stack_sync_gc(lama_stack *s) {
  __gc_stack_top = (size_t)s->sp - sizeof(ptrt);
  __gc_stack_bottom = (size_t)s->end;
}

void lama_stack_free(lama_stack *s) {
  if (s->base) {
    __shutdown();
    munmap(s->base, s->size);
  }
  memset(s, 0, sizeof(*s));
}

lama_stack *lama_active_stack = NULL;

void lama_stack_activate(lama_stack *s) { lama_active_stack = s; }

ptrt *lama_stack_alloc_frame(size_t slots) {
  return lama_stack_push_frame(lama_active_stack, slots);
}

void lama_stack_free_frame(size_t slots) {
  lama_stack_pop_frame(lama_active_stack, slots);
}

void lama_stack_sync_gc_active(void) {
  lama_stack_sync_gc(lama_active_stack);
}
