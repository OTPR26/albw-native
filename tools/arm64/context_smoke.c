/* Exercise the actual runtime's save/jump and alternate-stack assembly on
 * Android. */
#include "../../native/runtime/runtime.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
uintptr_t __stack_chk_guard;
static AlbwCtx saved;
static volatile int switched;
static _Alignas(16) unsigned char other_stack[65536];
static void on_other_stack(void *arg) {
  uintptr_t sp;
  __asm__ volatile("mov %0, sp" : "=r"(sp));
  if ((uintptr_t)arg != 0x1234 || sp < (uintptr_t)other_stack ||
      sp >= (uintptr_t)(other_stack + sizeof other_stack))
    abort();
  switched = 1;
  albw_ctx_jump(&saved, 23);
}
int main(void) {
  int result = albw_ctx_save(&saved);
  if (result == 0) {
    if (!albw_ctx_sp(&saved))
      return 1;
    albw_ctx_run_on(other_stack + sizeof other_stack, on_other_stack,
                    (void *)0x1234);
  }
  if (result != 23 || !switched)
    return 2;
  puts("ARM64 context smoke: save/jump and alternate stack passed");
  return 0;
}
