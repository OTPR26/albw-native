/* Run before any game constructors. The library must already be loaded low. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
extern void (*__start_albw_layout_fixups[])(void);
extern void (*__stop_albw_layout_fixups[])(void);
struct DataFixup {
  uint32_t *slot;
  uintptr_t value;
};
#ifdef ALBW_ARM64_GAME
extern const struct DataFixup __start_albw_data_fixups[];
extern const struct DataFixup __stop_albw_data_fixups[];
#endif
int albw_arm64_init(void) {
#ifdef ALBW_ARM64_GAME
  for (const struct DataFixup *p = __start_albw_data_fixups;
       p < __stop_albw_data_fixups; ++p) {
    if (p->value >= 0x80000000u || (uintptr_t)p->slot >= 0x80000000u) {
      fprintf(stderr, "ARM64 game pointer outside low memory: %p -> %p\n",
              (void *)p->slot, (void *)p->value);
      return -1;
    }
    *p->slot = (uint32_t)p->value;
  }
#endif
  for (void (**p)(void) = __start_albw_layout_fixups;
       p < __stop_albw_layout_fixups; ++p)
    (*p)();
  return 0;
}
