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

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

#define GAME_BASE 0x60000000u
#ifdef __aarch64__
#define GAME_SPAN 0x10000000u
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
/* ARM64: native/runtime/runtime.h ALBW_VRAM_ARM64_BASE (ART's main space covers 0x1F000000); the same
 * fixed address every run, so save states survive a restart (PR #152 D3; tools/run_host_tests.sh checks it) */
#define VRAM_BASE_ARM64 0x2C000000u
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

JNIEXPORT jint JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)vm, (void)reserved;
    reserve_vram();
    return JNI_VERSION_1_6;
}

int SDL_main(int argc, char **argv) {
    reserve_vram();   /* no-op when JNI_OnLoad already ran */
    void *want = (void *)(unsigned long)GAME_BASE, *h = NULL;
    void *p = mmap(want, GAME_SPAN, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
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
