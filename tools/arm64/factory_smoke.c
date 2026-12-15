/* Regression using the actual actor-factory constructor that failed on first boot. */
#include <stdint.h>
uint32_t data_006CE0B4[4], data_006F5988[4], data_0069305C[4];
uint32_t data_00727C28[640], data_00728628[640];
uint32_t DAT_002e0180, DAT_002e0184;
static uint32_t names[1280];
static int copied_name;
int func_0019B51C(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
int func_00325094(void *self, int name) {
    uint32_t *p = (uint32_t *)(uintptr_t)(uint32_t)name;
    copied_name = p[0] == (uint32_t)(uintptr_t)data_006F5988 && p[1] == 0x12345678;
    return (int)(uintptr_t)self;
}
int layout_probe(uint32_t *memory) {
    uint32_t *safe = memory + 256;
    safe[0] = (uint32_t)(uintptr_t)data_006F5988; safe[1] = 0x11223344;
    DAT_002e0180 = (uint32_t)(uintptr_t)data_006F5988;
    DAT_002e0184 = (uint32_t)(uintptr_t)names;
    names[5] = 0x12345678;
    int result = func_0019B51C((uint32_t)(uintptr_t)memory, 0x1234, 2,
                              (uint32_t)(uintptr_t)safe, 0x5678, 0, 0);
    if ((uint32_t)result != (uint32_t)(uintptr_t)memory) return 20;
    if (!copied_name || memory[4] != 0x11223344) return 21;
    if (data_00727C28[2] != (uint32_t)(uintptr_t)memory || data_00728628[2] != 0x5678) return 22;
    return 0;
}
