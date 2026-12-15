#define _GNU_SOURCE
#include "../../native/runtime/runtime.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
void runtime_fatal(const char *fmt, ...) {
  (void)fmt;
  abort();
}
void *pmem_stack_slot(int slot, void **lo, void **data) {
  (void)slot;
  (void)lo;
  (void)data;
  return NULL;
}
static int low_stack;
static void *thread(void *arg) {
  volatile int marker = 0;
  low_stack = (uintptr_t)&marker < 0x80000000u && arg == (void *)0x1234;
  return NULL;
}
int main(void) {
  void *p = albw_low_map(65536, PROT_READ | PROT_WRITE, 0);
  void *q = albw_low_map(65536, PROT_READ | PROT_WRITE, 0);
  if (!p || !q || p == q || (uintptr_t)p >= 0x80000000u ||
      (uintptr_t)q >= 0x80000000u)
    return 1;
  *(uint32_t *)p = 0x12345678;
  *(uint32_t *)q = 0xabcdef01;
  if (*(uint32_t *)p != 0x12345678)
    return 2;
  pthread_t t;
  if (albw_thread_create_low(&t, NULL, thread, (void *)0x1234, 1 << 20))
    return 3;
  pthread_join(t, NULL);
  if (!low_stack)
    return 4;
  munmap(p, 65536);
  munmap(q, 65536);
  puts("ARM64 low-memory smoke: independent mappings and low thread stack "
       "passed");
  return 0;
}
