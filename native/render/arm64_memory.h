/* ARM64 graphics buffers can live below VRAM. Check the live mappings,
 * including the entire read, instead of using desktop address bounds. */
#pragma once
#include "../runtime/runtime.h"

uint32_t albw_vram_base(void);
int albw_mem_ss_region(int i, uint8_t **base, uint32_t *committed);

static inline int gfx_span_in(uint32_t addr, uint64_t bytes, uintptr_t base, size_t size) {
    if (!base || addr < base || !bytes) return 0;
    uintptr_t offset = addr - base;
    return offset < size && bytes <= size - offset;
}

static inline int gfx_heap_span(uint32_t addr, uint64_t bytes) {
    for (int i = 0; i < 2; ++i) {
        uint8_t *base;
        uint32_t committed;
        if (!albw_mem_ss_region(i, &base, &committed) &&
            gfx_span_in(addr, bytes, (uintptr_t)base, committed)) return 1;
    }
    size_t reserved;
    uintptr_t arena = (uintptr_t)pmem_area(PMEM_ARENA, &reserved);
    return gfx_span_in(addr, bytes, arena, reserved) &&
           gfx_span_in(addr, bytes, arena, pmem_arena_used());
}

/* Runtime CALLs are arrays of word pairs built by the game, never VRAM. */
static inline int gfx_call_span(uint32_t addr, uint32_t bytes) {
    return !((addr | bytes) & 3u) && bytes >= 16 && bytes <= 4096 * 4 &&
           gfx_heap_span(addr, bytes);
}

static inline int gfx_index_span(uint32_t addr, uint64_t bytes) {
    return gfx_span_in(addr, bytes, albw_vram_base(), 0x600000u) ||
           gfx_heap_span(addr, bytes);
}
