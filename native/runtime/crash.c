/* Crash reporting: SIGSEGV / SIGBUS / SIGILL / SIGFPE / SIGABRT print what a bug report needs
 * (signal, fault address, faulting instruction, presented frame number, symbolized backtrace:
 * the game functions keep their func_<USA ADDR> names through -rdynamic) to stderr and append
 * it to a crash log, then the default action runs (core dump / exit status unchanged, so gdb,
 * coredumpctl and the test scripts see the crash as before).
 *   log file: $ALBW_CRASH_LOG, else $XDG_STATE_HOME/albw-port/crash.log, else
 *             ~/.local/state/albw-port/crash.log (directory created at install)
 *   ALBW_CRASH_HANDLER=0 leaves the signals alone.
 * Runs on an alternate signal stack, so a stack overflow is reported too. Only async-signal-safe
 * calls in the handler (write/open/close, backtrace pre-warmed at install so it does not load
 * libgcc from inside the handler). */
#define _GNU_SOURCE
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <ucontext.h>
#include <unistd.h>
#include "runtime.h"

extern long g_plat_frames; /* native/platform/platform.c */
extern uintptr_t albw_code_lo, albw_code_hi;   /* below */
void albw_code_range_init(void);

static char g_log_path[512];
static char g_altstack[64 * 1024];

/* --- async-signal-safe formatting */
static void put(int fd, const char *s) {
    size_t n = strlen(s);
    while (n) {
        ssize_t w = write(fd, s, n);
        if (w <= 0) { if (w < 0 && errno == EINTR) continue; return; }
        s += w; n -= (size_t)w;
    }
}
static void put_hex(int fd, uintptr_t v) {
    char b[2 + 2 * sizeof v + 1];
    int i = (int)sizeof b - 1;
    b[i] = 0;
    do { b[--i] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v && i > 2);
    b[--i] = 'x'; b[--i] = '0';
    put(fd, b + i);
}
static void put_dec(int fd, long v) {
    char b[24];
    int i = (int)sizeof b - 1;
    b[i] = 0;
    unsigned long u = v < 0 ? 0UL - (unsigned long)v : (unsigned long)v;
    do { b[--i] = (char)('0' + u % 10); u /= 10; } while (u && i > 1);
    if (v < 0) b[--i] = '-';
    put(fd, b + i);
}

static const char *sig_name(int s) {
    switch (s) {
    case SIGSEGV: return "SIGSEGV (invalid memory access)";
    case SIGBUS: return "SIGBUS (bus error)";
    case SIGILL: return "SIGILL (illegal instruction)";
    case SIGFPE: return "SIGFPE (arithmetic error)";
    case SIGABRT: return "SIGABRT (abort)";
    default: return "signal";
    }
}

/* The mapping that holds address a, from /proc/self/maps (open / read / close only: async-signal-safe, no lock
 * of the dynamic loader, which the crashing thread may hold): 1 found (*perm: r 4, w 2, x 1; *end: its end),
 * 0 not mapped, -1 unknown (no /proc, e.g. under the Windows loader, where this handler is not installed). */
static int hexval(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 0; }
static int maps_lookup(uintptr_t a, int *perm, uintptr_t *end) {
    int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[1024];
    uintptr_t lo = 0, hi = 0;
    int st = 0, k = 0, p = 0, found = 0;   /* st: 0 start, 1 end, 2 permissions, 3 rest of the line */
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        for (ssize_t i = 0; i < n && !found; i++) {
            char ch = buf[i];
            if (ch == '\n') { st = 0; lo = hi = 0; k = 0; p = 0; continue; }
            if (st == 0) { if (ch == '-') st = 1; else lo = lo << 4 | (uintptr_t)hexval(ch); }
            else if (st == 1) { if (ch == ' ') st = 2; else hi = hi << 4 | (uintptr_t)hexval(ch); }
            else if (st == 2) {
                p |= (k == 0 && ch == 'r') ? 4 : (k == 1 && ch == 'w') ? 2 : (k == 2 && ch == 'x') ? 1 : 0;
                if (++k == 4) {
                    if (a >= lo && a < hi) { found = 1; *perm = p; *end = hi; }
                    st = 3;
                }
            }
        }
        if (found) break;
    }
    close(fd);
    return found;
}

/* Is pc not code? Then the unwinder would fault on its frame (lamp / bush crash, BOOT_LOG 160t: no report at
 * all), so report() names the reason and the caller instead of calling backtrace(). */
static const char *bad_pc(uintptr_t pc) {
    if (pc < 0x10000) return "jumped to a null / low address";
    int perm = 0;
    uintptr_t end = 0;
    int m = maps_lookup(pc, &perm, &end);
    int not_code = m == 0 || (m == 1 && !(perm & 1));
    /* the 3DS game's own code addresses (0x00100000..0x007FFFFF): a function pointer the decompiled code never
     * relocated; nothing of the port is mapped there (with no /proc to ask, the range decides, unless the game
     * program's own code is known to sit there: a position-independent build may be loaded low) */
    int in_game_code = albw_code_hi && albw_code_hi != UINTPTR_MAX && pc >= albw_code_lo && pc < albw_code_hi;
    if (pc >= 0x00100000 && pc < 0x00800000 && (not_code || (m < 0 && !in_game_code))) return "called un-relocated 3DS address";
    return not_code ? "jumped to memory that is not code" : NULL;
}

static void report(int fd, int sig, siginfo_t *si, void *uc_v) {
    put(fd, "\n==== ALBW crash: ");
    put(fd, sig_name(sig));
    put(fd, "\n  fault address ");
    put_hex(fd, (uintptr_t)(si ? si->si_addr : 0));
    uintptr_t pc = 0, sp = 0;
#if defined(__i386__)
    if (uc_v) pc = (uintptr_t)((ucontext_t *)uc_v)->uc_mcontext.gregs[REG_EIP];
    if (uc_v) sp = (uintptr_t)((ucontext_t *)uc_v)->uc_mcontext.gregs[REG_ESP];
#elif defined(__x86_64__)
    if (uc_v) pc = (uintptr_t)((ucontext_t *)uc_v)->uc_mcontext.gregs[REG_RIP];
    if (uc_v) sp = (uintptr_t)((ucontext_t *)uc_v)->uc_mcontext.gregs[REG_RSP];
#elif defined(__aarch64__)
    if (uc_v) pc = (uintptr_t)((ucontext_t *)uc_v)->uc_mcontext.pc;
    if (uc_v) sp = (uintptr_t)((ucontext_t *)uc_v)->uc_mcontext.sp;
#elif defined(__arm__)
    if (uc_v) pc = (uintptr_t)((ucontext_t *)uc_v)->uc_mcontext.arm_pc;
    if (uc_v) sp = (uintptr_t)((ucontext_t *)uc_v)->uc_mcontext.arm_sp;
#endif
    put(fd, "  pc ");
    put_hex(fd, pc);
    put(fd, "  sp ");
    put_hex(fd, sp);
#if defined(__aarch64__)
    if (uc_v) {
        put(fd, "  lr ");
        put_hex(fd, ((ucontext_t *)uc_v)->uc_mcontext.regs[30]);
    }
#endif
    put(fd, "  frame ");
    put_dec(fd, g_plat_frames);
    put(fd, "\n");
    const char *bad = uc_v ? bad_pc(pc) : NULL;
    if (bad) {
        /* a call through a bad pointer: no backtrace() (it faults, and a second fault ends the report: g_in_crash).
         * The caller's return address is on top of the stack (ARM: in lr); then the words on the stack that point
         * into the game program's code, read only where /proc/self/maps says the stack is readable. */
        put(fd, "  bad pc: ");
        put(fd, bad);
        put(fd, "\n");
        int perm = 0;
        uintptr_t end = 0;
        int m = sp ? maps_lookup(sp, &perm, &end) : 0;
        /* sp inside a readable mapping (maps_lookup: lo <= sp < end), or unknown (no /proc): read it, as before */
        int sp_ok = m == 1 ? (perm & 4) && end - sp >= sizeof(void *) : m < 0 && sp;
#if defined(__arm__) || defined(__aarch64__)
        /* ARM: a call leaves the return address in lr, not on the stack */
        put(fd, "  return address lr (the caller):\n  ");
#if defined(__aarch64__)
        void *ra = (void *)((ucontext_t *)uc_v)->uc_mcontext.regs[30];
#else
        void *ra = (void *)((ucontext_t *)uc_v)->uc_mcontext.arm_lr;
#endif
        backtrace_symbols_fd(&ra, 1, fd);
        (void)sp_ok;
#else
        put(fd, "  return address [sp+0] (the caller):\n  ");
        if (sp_ok) {
            void *ra;
            memcpy(&ra, (const void *)sp, sizeof ra);   /* sp may be misaligned after a bad jump */
            backtrace_symbols_fd(&ra, 1, fd);
        } else {
            put(fd, "(stack unreadable)\n");
        }
#endif
        if (m == 1 && (perm & 4) && sp <= end && albw_code_hi && albw_code_hi != UINTPTR_MAX) {
            /* aligned words from sp up to the end of its mapping (at most 1024), every bound without overflow */
            uintptr_t mis = sp & (sizeof(void *) - 1), base = sp;
            if (mis && sizeof(void *) - mis <= end - sp) base = sp + (sizeof(void *) - mis);
            else if (mis) base = end;   /* no whole word left */
            put(fd, "  return address candidates on the stack:\n");
            int shown = 0;
            for (uintptr_t i = 0; i < 1024 && shown < 16 && end - base >= (i + 1) * sizeof(void *); i++) {
                uintptr_t a = base + i * sizeof(void *);
                void *w;
                memcpy(&w, (const void *)a, sizeof w);
                if ((uintptr_t)w < albw_code_lo || (uintptr_t)w >= albw_code_hi) continue;
                put(fd, "  [sp+");
                put_hex(fd, a - sp);
                put(fd, "] ");
                backtrace_symbols_fd(&w, 1, fd);
                shown++;
            }
        }
        put(fd, "==== end of crash report\n");
        return;
    }
    put(fd, "  backtrace (innermost first; func_XXXXXXXX = USA game address):\n");
    void *bt[48];
    int n = backtrace(bt, 48);
    if (pc) {
        void *p = (void *)pc;
        put(fd, "  [pc] ");
        backtrace_symbols_fd(&p, 1, fd);
    }
    backtrace_symbols_fd(bt, n, fd);
    put(fd, "  (unnamed ./albw() [0x...] frames: addr2line -f -e build/albw <addresses>)\n");
    put(fd, "==== end of crash report\n");
}

/* the path as runtime_install_crash_handler made it: absolute, printable, ending in ".log". A save
 * state loaded from another build can leave other bytes here (its data is written at the old
 * addresses before it is moved); a report then must not create a file with a garbage name (Android:
 * hundreds of them, one over 1 GB, in the app's folder) */
static int log_path_ok(void) {
    size_t n = 0;
    if (g_log_path[0] != '/') return 0;
    while (n < sizeof g_log_path && g_log_path[n]) {
        if (g_log_path[n] < 0x20 || g_log_path[n] > 0x7e) return 0;
        n++;
    }
    return n < sizeof g_log_path && n > 4 && !memcmp(g_log_path + n - 4, ".log", 4);
}

static volatile sig_atomic_t g_in_crash;   /* (crash.o is left out of save states: tools/gen_ssmap.py) */

static void on_crash(int sig, siginfo_t *si, void *uc) {
    /* A second signal while reporting (or the re-raise below coming back here): exit at once. On
     * Android the runtime chains signal handlers and SA_RESETHAND did not restore the default action,
     * so raise() re-entered this handler for ever and the log grew to gigabytes (GitHub #31). */
    if (g_in_crash) _exit(128 + sig);
    g_in_crash = 1;
    int saved = errno;
    int log_ok = log_path_ok();
    /* the log file first: if writing the report faults again, the file still has it */
    if (log_ok) {
        int fd = open(g_log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (fd >= 0) {
            report(fd, sig, si, uc);
            close(fd);
        }
    }
    report(2, sig, si, uc);
    if (log_ok) {
        put(2, "crash report appended to ");
        put(2, g_log_path);
        put(2, "\n");
    }
    errno = saved;
    /* SA_RESETHAND restored the default action: re-raise for the core dump / exit status (a fault
     * would also repeat on return, but SIGABRT / raised signals would not) */
    {   /* sigaction, not signal(): the Windows loader provides only sigaction */
        struct sigaction dfl;
        memset(&dfl, 0, sizeof dfl);
        dfl.sa_handler = SIG_DFL;
        sigemptyset(&dfl.sa_mask);
        sigaction(sig, &dfl, NULL);
    }
    raise(sig);
    _exit(128 + sig);   /* the default action did not end the process */
}

static void mkdir_p(char *path) {
    for (char *p = path + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        mkdir(path, 0755);
        *p = '/';
    }
}

void runtime_install_crash_handler(void) {
    /* the code range now, not lazily in the handler (dl_iterate_phdr takes the loader's lock): report()'s stack
     * scan reads it; robust_pmf.h's delegate guard would do the same on its first use */
    if (!albw_code_hi) albw_code_range_init();
    const char *off = getenv("ALBW_CRASH_HANDLER");
    if (off && !strcmp(off, "0")) return;
    const char *p = getenv("ALBW_CRASH_LOG");
    if (p && *p) {
        snprintf(g_log_path, sizeof g_log_path, "%s", p);
    } else {
        const char *st = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
        if (st && *st) snprintf(g_log_path, sizeof g_log_path, "%s/albw-port/crash.log", st);
        else if (home && *home) snprintf(g_log_path, sizeof g_log_path, "%s/.local/state/albw-port/crash.log", home);
    }
    if (g_log_path[0]) mkdir_p(g_log_path);
    { void *warm[2]; (void)backtrace(warm, 2); } /* load libgcc's unwinder now, not in the handler */
    stack_t ss = {0};
    ss.ss_sp = g_altstack;
    ss.ss_size = sizeof g_altstack;
    sigaltstack(&ss, NULL);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    const int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
    for (size_t i = 0; i < sizeof sigs / sizeof *sigs; i++) sigaction(sigs[i], &sa, NULL);
}

/* the executable's code segment (PT_LOAD with PF_X of the main program), for robust_pmf.h. Kept
 * here, outside what save states hold (BOOT_LOG 172): restored from a state of another build, the old
 * bounds rejected real functions and their delegate calls were skipped. */
#include <link.h>
uintptr_t albw_code_lo, albw_code_hi;
static int code_range_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size; (void)data;
#if defined(ALBW_ARM64_LAYOUT)
    if (!info->dlpi_name || !strstr(info->dlpi_name, "/libmain.so")) return 0;
#else
    if (info->dlpi_name && info->dlpi_name[0])   /* the main program comes first, with no name */
        return 0;
#endif
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type == PT_LOAD && (ph->p_flags & PF_X)) {
            uintptr_t lo = info->dlpi_addr + ph->p_vaddr, hi = lo + ph->p_memsz;
            if (!albw_code_hi || lo < albw_code_lo) albw_code_lo = lo;
            if (hi > albw_code_hi) albw_code_hi = hi;
        }
    }
    return 1;
}
void albw_code_range_init(void) {
    dl_iterate_phdr(code_range_cb, 0);
    if (!albw_code_hi) { albw_code_lo = 0; albw_code_hi = UINTPTR_MAX; }   /* unknown: never reject */
}
