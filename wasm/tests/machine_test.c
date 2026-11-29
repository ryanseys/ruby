#include <stdio.h>
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include "wasm/machine.h"
#include "wasm/asyncify.h"

void *rb_wasm_get_stack_pointer(void);

static void *base_stack_pointer = NULL;

int __attribute__((constructor)) record_base_sp(void) {
  base_stack_pointer = rb_wasm_get_stack_pointer();
  return 0;
}

void dump_memory(uint8_t *base, uint8_t *end) {
  size_t chunk_size = 16;

  for (uint8_t *ptr = base; ptr <= end; ptr += chunk_size) {
    printf("%p", ptr);
    for (size_t offset = 0; offset < chunk_size; offset++) {
      printf(" %02x", *(ptr + offset));
    }
    printf("\n");
  }
}

bool find_in_stack(uint32_t target, void *base, void *end) {
  for (uint32_t *ptr = base; ptr <= (uint32_t *)end; ptr++) {
    if (*ptr == target) {
      return true;
    }
  }
  return false;
}

void *_rb_wasm_stack_mem[2];
void rb_wasm_mark_mem_range(void *start, void *end) {
  _rb_wasm_stack_mem[0] = start;
  _rb_wasm_stack_mem[1] = end;
}

static size_t stack_size(void) {
  return (uint8_t *)base_stack_pointer - (uint8_t *)rb_wasm_get_stack_pointer();
}

#define check_live(target, ctx) do {                                       \
    rb_wasm_mark_mem_range(rb_wasm_get_stack_pointer(), base_stack_pointer); \
    _check_live(target, ctx);                                              \
  } while (0);

void _check_live(uint32_t target, const char *ctx) {
  printf("checking %#x ... ", target);
  bool found_in_locals = false, found_in_stack = false;
  if (find_in_stack(target, _rb_wasm_stack_mem[0], _rb_wasm_stack_mem[1])) {
    found_in_stack = true;
  }
  rb_wasm_scan_locals(rb_wasm_mark_mem_range, stack_size());
  if (find_in_stack(target, _rb_wasm_stack_mem[0], _rb_wasm_stack_mem[1])) {
    found_in_locals = true;
  }
  if (found_in_locals && found_in_stack) {
    printf("ok (found in C stack and Wasm locals)\n");
  } else if (found_in_stack) {
    printf("ok (found in C stack)\n");
  } else if (found_in_locals) {
    printf("ok (found in Wasm locals)\n");
  } else {
    printf("not found: %s\n", ctx);
    assert(false);
  }
}

void new_frame(uint32_t val, uint32_t depth) {
  if (depth == 0) {
    dump_memory(rb_wasm_get_stack_pointer(), base_stack_pointer);
    for (uint32_t i = 0; i < 5; i++) {
      check_live(0x00bab10c + i, "argument value");
    }
  } else {
    new_frame(val, depth - 1);
  }
}

uint32_t return_value(void) {
  return 0xabadbabe;
}

uint32_t check_return_value(void) {
  check_live(0xabadbabe, "returned value");
  return 0;
}

void take_two_args(uint32_t a, uint32_t b) {
}

// Many frames spill more locals than WASM_SCAN_STACK_BUFFER_SIZE holds.
// Each frame keeps a marker in a Wasm local and some data on the C stack,
// as Ruby frames do. All markers must be in the spilled locals.
#define DEEP_FRAMES 2500
#define DEEP_MARKER 0x5ca10000u

static bool deep_marker_found[DEEP_FRAMES];

void check_deep_markers(void) {
  rb_wasm_scan_locals(rb_wasm_mark_mem_range, stack_size());
  for (uint32_t *ptr = _rb_wasm_stack_mem[0]; ptr < (uint32_t *)_rb_wasm_stack_mem[1]; ptr++) {
    if (*ptr >= DEEP_MARKER && *ptr < DEEP_MARKER + DEEP_FRAMES) {
      deep_marker_found[*ptr - DEEP_MARKER] = true;
    }
  }
  size_t missing = 0;
  for (uint32_t i = 0; i < DEEP_FRAMES; i++) {
    if (!deep_marker_found[i]) missing++;
  }
  printf("checking %d deep frames ... ", DEEP_FRAMES);
  if (missing) {
    printf("%zu markers not found (spilled %zu bytes)\n", missing,
           (size_t)((uint8_t *)_rb_wasm_stack_mem[1] - (uint8_t *)_rb_wasm_stack_mem[0]));
    fflush(stdout);
    assert(false);
  }
  printf("ok (spilled %zu bytes)\n",
         (size_t)((uint8_t *)_rb_wasm_stack_mem[1] - (uint8_t *)_rb_wasm_stack_mem[0]));
}

// The volatile accesses make the compiler keep each marker in a local
// across the recursive call.
static volatile uint32_t deep_marker_base = DEEP_MARKER;
static volatile uint32_t deep_marker_sink;

__attribute__((noinline))
uint32_t make_deep_marker(uint32_t depth) {
  return deep_marker_base + depth;
}

__attribute__((noinline))
uint32_t deep_frame(uint32_t depth) {
  volatile uint32_t on_stack[2] = {depth};
  uint32_t marker = make_deep_marker(depth);
  uint32_t result;
  if (depth == 0) {
    check_deep_markers();
    result = 0;
  } else {
    result = deep_frame(depth - 1);
  }
  deep_marker_sink = marker;
  return result + 1 + on_stack[0] - depth;
}

__attribute__((noinline))
int start(int argc, char **argv) {

  uint32_t deadbeef;
  register uint32_t facefeed;
  deadbeef = 0xdeadbeef;
  facefeed = 0xfacefeed;

  check_live(0xdeadbeef, "local variable");
  check_live(0xfacefeed, "local reg variable");

  new_frame(0x00bab10c, 5);

  take_two_args(return_value(), check_return_value());

  assert(deep_frame(DEEP_FRAMES - 1) == DEEP_FRAMES);

  return 0;
}

int main(int argc, char **argv) {
  extern int rb_wasm_rt_start(int (main)(int argc, char **argv), int argc, char **argv);
  return rb_wasm_rt_start(start, argc, argv);
}
