#define _GNU_SOURCE
#include <android/dlext.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
struct Run {
  int (*probe)(uint32_t *);
  uint32_t *memory;
  int result;
};
static void *run(void *p) {
  struct Run *r = p;
  r->result = r->probe(r->memory);
  return NULL;
}
int main(int argc, char **argv) {
  if (argc != 2)
    return 10;
  void *want = (void *)0x40000000;
  void *base = mmap(want, 0x2000000, PROT_NONE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  if (base != want) {
    puts("reservation failed");
    return 11;
  }
  android_dlextinfo ex = {0};
  ex.flags = ANDROID_DLEXT_RESERVED_ADDRESS;
  ex.reserved_addr = base;
  ex.reserved_size = 0x2000000;
  void *lib = android_dlopen_ext(argv[1], RTLD_NOW, &ex);
  if (!lib) {
    puts(dlerror());
    return 12;
  }
  int (*init)(void) = dlsym(lib, "albw_arm64_init");
  int (*probe)(uint32_t *) = dlsym(lib, "layout_probe");
  if (!init || !probe)
    return 13;
  if ((uintptr_t)probe >= 0x80000000u)
    return 14;
  init();
  uint32_t *mem =
      mmap((void *)0x44000000, 0x10000, PROT_READ | PROT_WRITE,
           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  void *stack = mmap((void *)0x45000000, 0x100000, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  if (mem != (void *)0x44000000 || stack != (void *)0x45000000)
    return 15;
  pthread_attr_t a;
  pthread_attr_init(&a);
  pthread_attr_setstack(&a, stack, 0x100000);
  struct Run r = {probe, mem, -1};
  pthread_t t;
  if (pthread_create(&t, &a, run, &r))
    return 16;
  pthread_join(t, NULL);
  pthread_attr_destroy(&a);
  printf("ARM64 layout smoke: result=%d, library=%p, memory=%p\n", r.result,
         (void *)probe, (void *)mem);
  return r.result;
}
