/* The ARM64 Android port's fixed addresses (PR #152 D3; native/SAVESTATES.md). One table for
 * packaging/android/boot.c, which reserves every range when ALBWActivity loads it, and for
 * runtime/pmem.c and runtime.h (ALBW_VRAM_HOME), which take the reservations over.
 * native/runtime/test/arm64_layout_test.c checks the table against ART's regions.
 *
 * The game keeps pointers in 32-bit words, so everything is below 2 GiB, and a save state is only
 * loadable by a later run when every range is at the same address again. ART takes the low 2 GiB
 * in the zygote, before any app code runs, so the table can only use what an app process finds free.
 * Pixel 8 Pro, Android 17, 4 KiB pages (heapsize 512m, heapgrowthlimit 256m), at libalbwboot load:
 *   0x02000000-0x12000000  main space (the zygote reserves 512 MiB; a non-largeHeap app is clamped to
 *                          the growth limit, which unmaps 0x12000000-0x22000000)
 *   0x22000000-0x32000000  large object space (the same clamp unmaps 0x32000000-0x42000000)
 *   0x42000000-0x4c36b000  zygote LinearAlloc / JIT cache, then the app's LinearAlloc, JIT cache, app image
 *   0x6f000000-0x773b0000  boot image, .oat, zygote and non-moving space: a random base per zygote
 *                          start (0x70000000 +-16 MiB), 0x63b0000 long
 * The heap, device memory, stacks and VRAM take the first freed gap, the arena the second. These are
 * the ranges the Pixel playtest ran the game in for 395 s. The manifest must not ask for largeHeap,
 * which keeps the heap spaces at full size (the test checks that). Another device or heap size may
 * hold these ranges: that run's states are this-run-only, and loads are refused by the recorded
 * VRAM base, as before. */
#pragma once

#define ALBW_A64_GAME_BASE   0x60000000u   /* tools/link.sh --image-base */
#define ALBW_A64_GAME_SPAN   0x04000000u   /* libmain.so needs 34 MiB (build_apk.sh checks it fits) */
#define ALBW_A64_HEAP_BASE   0x12000000u
#define ALBW_A64_HEAP_SIZE   0x04000000u
#define ALBW_A64_DEVICE_BASE 0x16000000u
#define ALBW_A64_DEVICE_SIZE 0x04000000u
#define ALBW_A64_STACKS_BASE 0x1A000000u
#define ALBW_A64_STACKS_SIZE 0x04000000u
#define ALBW_A64_VRAM_BASE   0x1E000000u
#define ALBW_A64_VRAM_SIZE   0x00600000u
#define ALBW_A64_ARENA_BASE  0x32000000u
#define ALBW_A64_ARENA_SIZE  0x10000000u
