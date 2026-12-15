/* An ARM32-layout caller invokes the native AArch64 variadic formatting override. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
int32_t func_003E6AA8(char *, uint32_t, int32_t, const char *, ...);
int layout_probe(uint32_t *memory) {
    if (fprintf(stderr, "stream %u\n", 7u) != 9) return 31;
    if (fwrite("ok\n", 1, 3, stderr) != 3) return 32;
    char *buf = (char *)memory;
    volatile uint64_t packed = ((uint64_t)0x12345678 << 32) | (uintptr_t)"world";
    int n = func_003E6AA8(buf, 128, 127, "%s-%d-%.2f", (char *)packed, 17, 1.25);
    return n == 13 && strcmp(buf, "world-17-1.25") == 0 ? 0 : 30;
}
