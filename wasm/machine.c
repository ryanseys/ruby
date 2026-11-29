#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "wasm/machine.h"
#include "wasm/asyncify.h"

#ifndef WASM_SCAN_STACK_BUFFER_SIZE
# define WASM_SCAN_STACK_BUFFER_SIZE 6144
#endif

// Asyncify spills the live Wasm locals of each frame, and each Ruby frame
// also keeps data on the C stack, so the spill size grows with the C stack
// depth. Spills measured for method, block and C recursion are 0.6 to 0.85
// times the C stack depth. The buffer is this many times larger than the
// largest spill-to-stack ratio seen so far (at least 1).
#define SCAN_BUFFER_HEADROOM 2

// Asyncify uses only the `top` and `end` fields. The spilled data can be at
// any address, so the data is in a separate block that can grow.
struct asyncify_buf {
    void *top;
    void *end;
};

// The common case uses this static buffer: it allocates nothing, and a GC
// that starts because malloc failed can still scan the locals.
static uint8_t default_scan_buffer[WASM_SCAN_STACK_BUFFER_SIZE];
static uint8_t *scan_buffer = default_scan_buffer;
static size_t scan_buffer_size = WASM_SCAN_STACK_BUFFER_SIZE;
// Number of bytes that the most recent unwind spilled.
static size_t scan_buffer_used = 0;
// The largest spill size per byte of C stack seen so far, in 1/16 units.
// It starts at 1.
static size_t scan_spill_ratio_x16 = 16;

static void *_rb_wasm_active_scan_buf = NULL;

static size_t
scan_buffer_size_for(size_t stack_size)
{
    return (stack_size / 16 + 1) * scan_spill_ratio_x16 * SCAN_BUFFER_HEADROOM;
}

static void
set_scan_buffer(uint8_t *buffer, size_t size)
{
    if (scan_buffer != default_scan_buffer) {
        free(scan_buffer);
    }
    scan_buffer = buffer;
    scan_buffer_size = size;
}

// Make sure that the buffer holds at least `size` bytes. Returns false if
// it cannot. A heap buffer that is more than 4 times too large is shrunk.
static bool
reserve_scan_buffer(size_t size)
{
    bool fits = size <= scan_buffer_size;
    if (fits && (scan_buffer == default_scan_buffer || size >= scan_buffer_size / 4)) {
        return true;
    }
    if (size <= WASM_SCAN_STACK_BUFFER_SIZE) {
        set_scan_buffer(default_scan_buffer, WASM_SCAN_STACK_BUFFER_SIZE);
        return true;
    }

    size_t new_size = WASM_SCAN_STACK_BUFFER_SIZE;
    while (new_size < size) {
        if (new_size > SIZE_MAX / 2) return fits;
        new_size *= 2;
    }
    uint8_t *new_buffer = malloc(new_size);
    if (new_buffer == NULL) {
        // A buffer that is too large is still usable.
        return fits;
    }
    set_scan_buffer(new_buffer, new_size);
    return true;
}

void
rb_wasm_scan_locals(rb_wasm_scan_func scan, size_t stack_size)
{
    static struct asyncify_buf buf;
    static int spilling = 0;
    if (!spilling) {
        // Asyncify does not check the end of the buffer while it unwinds,
        // so a spill larger than the buffer writes over the memory after it.
        // Make the buffer large enough before the unwind starts.
        if (!reserve_scan_buffer(scan_buffer_size_for(stack_size))) {
            fprintf(stderr, "[FATAL] failed to allocate the buffer to scan "
                    "Wasm locals for a C stack of %zu bytes\n", stack_size);
            abort();
        }
        spilling = 1;
        buf.top = scan_buffer;
        buf.end = scan_buffer + scan_buffer_size;
        _rb_wasm_active_scan_buf = &buf;
        asyncify_start_unwind(&buf);
    } else {
        asyncify_stop_rewind();
        spilling = 0;
        _rb_wasm_active_scan_buf = NULL;
        if (stack_size > 0) {
            size_t ratio_x16 = (scan_buffer_used * 16 + stack_size - 1) / stack_size;
            if (ratio_x16 > scan_spill_ratio_x16) {
                scan_spill_ratio_x16 = ratio_x16;
            }
        }
        scan(scan_buffer, scan_buffer + scan_buffer_used);
    }
}

static void *rb_wasm_stack_base = NULL;

__attribute__((constructor))
int
rb_wasm_record_stack_base(void)
{
    rb_wasm_stack_base = rb_wasm_get_stack_pointer();
    return 0;
}

void *
rb_wasm_stack_get_base(void)
{
    return rb_wasm_stack_base;
}

void *
rb_wasm_handle_scan_unwind(void)
{
    struct asyncify_buf *buf = _rb_wasm_active_scan_buf;
    if (buf == NULL) {
        return NULL;
    }
    // `top` is at its highest point now: the unwind is complete and the
    // rewind has not started.
    if (buf->top > buf->end) {
        // The unwind wrote past the buffer, so memory is corrupt.
        fprintf(stderr, "[FATAL] Asyncify spilled %zu bytes of Wasm locals "
                "into a %zu-byte GC scan buffer\n",
                (size_t)((uint8_t *)buf->top - scan_buffer), scan_buffer_size);
        abort();
    }
    scan_buffer_used = (uint8_t *)buf->top - scan_buffer;
    return buf;
}
