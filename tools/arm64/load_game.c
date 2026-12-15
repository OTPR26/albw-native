/* Load and initialize the whole game library without entering SDL/Java. */
#define _GNU_SOURCE
#include <android/dlext.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
  void *base = mmap((void *)0x60000000, 0x10000000, PROT_NONE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  if (base != (void *)0x60000000) {
    puts("low-address reservation failed");
    return 3;
  }
  android_dlextinfo ex = {0};
  ex.flags = ANDROID_DLEXT_RESERVED_ADDRESS;
  ex.reserved_addr = base;
  ex.reserved_size = 0x10000000;
  void *h = android_dlopen_ext(argv[1], RTLD_NOW, &ex);
  if (!h) {
    puts(dlerror());
    return 4;
  }
  int (*init)(void) = (int (*)(void))dlsym(h, "albw_arm64_init");
  if (!init || (uintptr_t)init >= 0x80000000u)
    return 5;
  int result = init();
  printf("ARM64 game library loaded at %p; pointer initialization=%d\n",
         (void *)init, result);
  return result ? 6 : 0;
}
