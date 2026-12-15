/* Exact startup regression: the 0x88-byte object must not overwrite the following header. */
#include <stdint.h>
void *func_00106FC4(void *);
uint32_t func_0010C428(void *self) { return (uint32_t)(uintptr_t)self; }
int layout_probe(uint32_t *memory) {
    memory[0x88 / 4] = 0x12345678;
    void *result = func_00106FC4(memory);
    if (result != memory || memory[0x88 / 4] != 0x12345678) return 40;
    const uint8_t *bytes = (const uint8_t *)memory;
    return bytes[0x84] == 1 && bytes[0x85] == 1 && bytes[0x86] == 1 ? 0 : 41;
}
