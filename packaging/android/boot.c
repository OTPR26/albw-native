/* libalbwboot.so: SDL's activity (ALBWActivity.java) loads this instead of the game, and calls its
 * SDL_main. It reserves the game library's link address (tools/link.sh: --image-base=0x60000000),
 * loads libmain.so into that reservation (android_dlopen_ext, ANDROID_DLEXT_RESERVED_ADDRESS) and
 * runs the game's SDL_main. At the same address in every run, the pointers a save state holds into
 * the game's code and data stay valid (native/runtime/savestate.c). If the range is taken, the
 * library loads wherever Android puts it: the game runs, save states do not. */
#include <android/dlext.h>
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "../../native/runtime/arm64_layout.h"

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

#define GAME_BASE 0x60000000u
#ifdef __aarch64__
/* runtime/arm64_layout.h: 64 MiB, below the boot image's lowest base (0x6F000000 on the Pixel 8 Pro).
 * 256 MiB reached into it after about one zygote start in three, and the game did not start at all. */
#define GAME_SPAN ALBW_A64_GAME_SPAN
_Static_assert(GAME_BASE == ALBW_A64_GAME_BASE, "runtime/arm64_layout.h: the game's link address");
#else
#define GAME_SPAN 0x02000000u   /* 32 MiB: the library's segments end below 0x61500000 */
#endif

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "albw", __VA_ARGS__)

/* The 3DS VRAM range (native/sdk/gfx.c VRAM_3DS_BASE / VRAM_SIZE). gfx.c prefers to map VRAM there
 * (save states made elsewhere keep working); it is reserved here, when ALBWActivity loads this
 * library, before SDL opens a window or a GL context, and gfx.c maps VRAM over the reservation
 * (ALBW_VRAM_RESERVED). On some devices it is taken even this early (GitHub #31, AYN Thor); VRAM
 * then goes elsewhere, which the game handles since the converted code that hard-coded the 3DS
 * address asks gfx.c (albw_vram_base). */
/* ARM64: native/runtime/arm64_layout.h (runtime.h ALBW_VRAM_ARM64_BASE); the same fixed address every run,
 * so save states survive a restart (PR #152 D3; tools/run_host_tests.sh checks it) */
#define VRAM_BASE_ARM64 ALBW_A64_VRAM_BASE
#ifdef __aarch64__
#define VRAM_BASE VRAM_BASE_ARM64
#else
#define VRAM_BASE 0x1F000000u
#endif
#define VRAM_SPAN 0x00600000u

static void reserve_vram(void) {
    static int done;
    if (done) return;
    done = 1;
    void *want = (void *)(unsigned long)VRAM_BASE;
    void *p = mmap(want, VRAM_SPAN, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == want) {
        setenv("ALBW_VRAM_RESERVED", "1", 1);
        return;
    }
    LOG("boot: VRAM range %#x..%#x is in use (%s): game VRAM goes elsewhere", VRAM_BASE, VRAM_BASE + VRAM_SPAN,
        p == MAP_FAILED ? strerror(errno) : "another address");
    if (p != MAP_FAILED) munmap(p, VRAM_SPAN);
    /* what holds it, for albw.log (sdk/gfx.c prints ALBW_VRAM_BUSY): the game works either way */
    FILE *f = fopen("/proc/self/maps", "r");
    char line[256];
    while (f && fgets(line, sizeof line, f)) {
        unsigned long lo, hi;
        if (sscanf(line, "%lx-%lx", &lo, &hi) == 2 && lo < VRAM_BASE + VRAM_SPAN && hi > VRAM_BASE) {
            line[strcspn(line, "\n")] = 0;
            setenv("ALBW_VRAM_BUSY", line, 1);
            break;
        }
    }
    if (f) fclose(f);
}

#ifdef __aarch64__
/* ALBW_BOOT_RESERVE_BEGIN (native/runtime/test/arm64_layout_test.c compiles this block on the host)
 * ARM64: every fixed range of runtime/arm64_layout.h, reserved here when ALBWActivity loads this library.
 * pmem_init runs much later (libmain's main, after the window and the ROM step, on another thread); by
 * then a GL driver or ART could have mapped into a range, and runtime/lowmem.c's fallback scan starts
 * at 0x10000000. runtime/pmem.c takes over the areas set in ALBW_PMEM_RESERVED (bit i: area i), and
 * SDL_main loads the game into the game range. */
static int g_game_reserved;

/* the /proc/self/maps line of what holds part of [lo, hi), for the log; "" if none */
static void boot_holder(unsigned long lo, unsigned long hi, char *out, size_t n) {
    out[0] = 0;
    FILE *f = fopen("/proc/self/maps", "r");
    char line[256];
    while (f && fgets(line, sizeof line, f)) {
        unsigned long a, b;
        if (sscanf(line, "%lx-%lx", &a, &b) == 2 && a < hi && b > lo) {
            line[strcspn(line, "\n")] = 0;
            snprintf(out, n, "%s", line);
            break;
        }
    }
    if (f) fclose(f);
}

/* [base, base + span) as PROT_NONE address space nothing else can map into; 0 if it is taken */
static int boot_reserve(unsigned long base, unsigned long span, const char *what) {
    void *want = (void *)base;
    void *p = mmap(want, span, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == want) return 1;
    int err = errno;
    if (p != MAP_FAILED) munmap(p, span);   /* an old kernel took NOREPLACE as a hint */
    char holder[256];
    boot_holder(base, base + span, holder, sizeof holder);
    LOG("boot: %s range %#lx..%#lx is in use (%s)%s%s", what, base, base + span,
        p == MAP_FAILED ? strerror(err) : "another address", holder[0] ? ": " : "", holder);
    return 0;
}

static void boot_reserve_arm64(void) {
    static int done;
    if (done) return;
    done = 1;
    /* in the order of runtime/runtime.h PMEM_HEAP, PMEM_DEVICE, PMEM_ARENA, PMEM_STACKS */
    static const struct { unsigned long base, span; const char *what; } area[4] = {
        {ALBW_A64_HEAP_BASE, ALBW_A64_HEAP_SIZE, "pmem heap"},
        {ALBW_A64_DEVICE_BASE, ALBW_A64_DEVICE_SIZE, "pmem device"},
        {ALBW_A64_ARENA_BASE, ALBW_A64_ARENA_SIZE, "pmem arena"},
        {ALBW_A64_STACKS_BASE, ALBW_A64_STACKS_SIZE, "pmem stacks"},
    };
    g_game_reserved = boot_reserve(ALBW_A64_GAME_BASE, ALBW_A64_GAME_SPAN, "game");
    unsigned mask = 0;
    for (int i = 0; i < 4; i++)
        if (boot_reserve(area[i].base, area[i].span, area[i].what)) mask |= 1u << i;
    char v[16];
    snprintf(v, sizeof v, "%#x", mask);
    setenv("ALBW_PMEM_RESERVED", v, 1);   /* always set: 0 when none, never a stale value */
    /* reserve_vram ran first (ALBW_VRAM_RESERVED): the whole layout in one line */
    LOG("boot: ARM64 fixed layout: game %s, VRAM %#x %s, pmem areas %s of 0xf reserved",
        g_game_reserved ? "reserved" : "TAKEN", ALBW_A64_VRAM_BASE, getenv("ALBW_VRAM_RESERVED") ? "reserved" : "TAKEN", v);
}
/* ALBW_BOOT_RESERVE_END */
#endif

JNIEXPORT jint JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)vm, (void)reserved;
    reserve_vram();
#ifdef __aarch64__
    boot_reserve_arm64();
#endif
    return JNI_VERSION_1_6;
}

int SDL_main(int argc, char **argv) {
    reserve_vram();   /* no-op when JNI_OnLoad already ran */
#ifdef __aarch64__
    boot_reserve_arm64();   /* no-op when JNI_OnLoad already ran */
#endif
    void *want = (void *)(unsigned long)GAME_BASE, *h = NULL;
    void *p;
#ifdef __aarch64__
    if (g_game_reserved)   /* reserved at load (boot_reserve_arm64) */
        p = want;
    else
#endif
        p = mmap(want, GAME_SPAN, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == want) {
        android_dlextinfo ex;
        memset(&ex, 0, sizeof ex);
        ex.flags = ANDROID_DLEXT_RESERVED_ADDRESS;
        ex.reserved_addr = p;
        ex.reserved_size = GAME_SPAN;
        h = android_dlopen_ext("libmain.so", RTLD_NOW, &ex);
        if (!h) {
            LOG("boot: libmain.so not loaded at %#x: %s", GAME_BASE, dlerror());
            munmap(p, GAME_SPAN);
        }
    } else {
        LOG("boot: %#x..%#x is in use (%s): the game loads elsewhere, save states are unavailable", GAME_BASE,
            GAME_BASE + GAME_SPAN, p == MAP_FAILED ? strerror(errno) : "another address");
        if (p != MAP_FAILED) munmap(p, GAME_SPAN);
    }
#ifdef __aarch64__
    /* Every game pointer is four bytes even though its instructions are ARM64.
     * A high-address fallback would truncate them: fail before entering the game. */
    if (!h) {
        LOG("boot: ARM64 game requires the reserved low-address library mapping");
        return 1;
    }
    int (*init)(void) = (int (*)(void))dlsym(h, "albw_arm64_init");
    if (!init || init()) {
        LOG("boot: ARM64 game pointer initialization failed");
        return 1;
    }
#else
    if (!h) h = dlopen("libmain.so", RTLD_NOW);
#endif
    if (!h) {
        LOG("boot: libmain.so: %s", dlerror());
        return 1;
    }
    int (*game)(int, char **) = (int (*)(int, char **))dlsym(h, "SDL_main");
    if (!game) {
        LOG("boot: no SDL_main in libmain.so");
        return 1;
    }
    return game(argc, argv);
}
