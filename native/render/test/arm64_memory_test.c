/* Standalone tests for Android address checks, using synthetic mappings. */
#include "../arm64_memory.h"
#include <assert.h>
#include <stdio.h>

static uint32_t vram = 0x2c000000u, heap = 0x10000000u;

uint32_t albw_vram_base(void) { return vram; }
int albw_mem_ss_region(int i, uint8_t **base, uint32_t *committed) {
    assert(i == 0 || i == 1);
    *base = (uint8_t *)(uintptr_t)(i ? 0x24000000u : heap);
    *committed = 0x2000000u;
    return 0;
}
void *pmem_area(int i, size_t *size) {
    assert(i == PMEM_ARENA);
    *size = 0x10000000u;
    return (void *)(uintptr_t)0x44000000u;
}
size_t pmem_arena_used(void) { return 0x8000; }

int main(void) {
    assert(gfx_call_span(heap, 16));
    assert(gfx_call_span(0x24001000u, 16384));
    assert(!gfx_call_span(heap, 12));
    assert(!gfx_call_span(heap, 16388));
    assert(!gfx_call_span(heap + 2, 16));
    assert(!gfx_call_span(heap, 17));
    assert(gfx_call_span(0x44007ff0u, 16));
    assert(!gfx_call_span(0x44007ff0u, 20));
    assert(!gfx_call_span(0x40000000u, 16));
    assert(!gfx_call_span(0x28000000u, 16));
    assert(!gfx_call_span(vram, 16));
    assert(gfx_index_span(vram, 16));
    assert(gfx_index_span(0x258c433cu, 1224)); /* castle entrance */
    assert(gfx_index_span(0x25fffffeu, 2));
    assert(!gfx_index_span(0x25fffffeu, 4));
    assert(!gfx_index_span(vram + 0x5fffffu, 2));
    assert(!gfx_index_span(heap, UINT64_MAX));
    assert(!gfx_index_span(0, 4));
    heap = 0x32000000u;
    vram = 0x1f000000u;
    assert(!gfx_call_span(0x10000000u, 16));
    assert(gfx_call_span(heap, 16));
    assert(!gfx_index_span(0x2c000000u, 16));
    assert(gfx_index_span(vram, 16));
    puts("ARM64 graphics memory tests passed");
}
