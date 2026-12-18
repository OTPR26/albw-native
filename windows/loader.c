/* ALBW for Windows: a small loader that runs the Linux i386 build of the port (build/win/albw, an
 * ELF executable) on 32-bit / WOW64 Windows. Read windows/README.md first.
 *
 * Why a loader and not a native Windows compile: the game is 26 000 decompiled objects built as
 * position-independent Linux code, linked with fixed addresses (game data at 0x30000000, memory
 * areas at 0x40000000..0x5C000000) that save states rely on. The finished ELF has every internal
 * reference resolved; what it needs from outside is ~140 C library / POSIX functions and SDL3. This
 * loader does what Linux's ld.so does for it:
 *
 *   1. reserve the fixed address ranges before any DLL can take them
 *   2. copy the ELF's segments to their addresses
 *   3. patch the stack-protector canary reads (`mov %gs:0x14, reg`, Linux thread pointer) to read a
 *      constant from Windows' shared user page (0x7FFE026C) - Windows has no usable %gs
 *   4. fill the import slots (PLT / GOT) with Windows implementations: SDL3.dll for SDL_*, zlib,
 *      and the "lx_" functions below for the C library / pthread / POSIX calls (Linux structure
 *      layouts and constants: struct stat is 88 bytes, O_CREAT is 0x40, ...)
 *   5. give each page of the ELF its segment's final protection (r-x text, r-- read-only data)
 *   6. run the ELF's constructors and main()
 *
 * Calling conventions: Linux i386 and Windows i386 cdecl agree, with two exceptions handled here:
 *   - OpenGL entry points on Windows are __stdcall (the callee pops its arguments): every pointer
 *     SDL_GL_GetProcAddress returns is wrapped in a thunk that restores the stack (gl_thunk).
 *   - Linux code may assume a 16-byte aligned stack; Windows code calls back with 4-byte
 *     alignment: every call from here into ELF code goes through call_elf (aligns the stack).
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <commdlg.h>
#include <direct.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <math.h>
#include <process.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <zlib.h>
#include <mmsystem.h>
#include <tlhelp32.h>
#include "update_check.h"
#include "update_install.h"

/* ------------------------------------------------------------------ small helpers */

static char g_exe_dir[MAX_PATH];   /* this loader's directory, forward slashes */
static char g_elf_path[MAX_PATH];  /* the ELF (exe dir + "/albw") */
static char g_log_path[MAX_PATH * 2];   /* albw.log, empty when the output goes to a console */

/* The program has no console (-mwindows), so what it prints is only in albw.log. Show the end of
   it in a message box when the game stops with an error: without this a failed start looks like
   "nothing happens". */
/* last 60 KB of albw.log (with the version) onto the clipboard, ready to paste into an issue */
static void copy_log_to_clipboard(void) {
    if (!*g_log_path) return;
    FILE *f = fopen(g_log_path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f), from = n > 60000 ? n - 60000 : 0;
    fseek(f, from, SEEK_SET);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)(n - from) + 128);
    char *p = h ? (char *)GlobalLock(h) : NULL;
    if (!p) { fclose(f); if (h) GlobalFree(h); return; }
    const char *ver = getenv("ALBW_VERSION");
    int k = snprintf(p, 120, "ALBW native port %s | Windows\r\n", ver ? ver : "(version unknown)");
    size_t got = fread(p + k, 1, (size_t)(n - from), f);
    p[k + got] = 0;
    fclose(f);
    GlobalUnlock(h);
    if (OpenClipboard(NULL)) { EmptyClipboard(); if (!SetClipboardData(CF_TEXT, h)) GlobalFree(h); CloseClipboard(); }
    else GlobalFree(h);
}

static void show_log_tail(int code) {
    if (!*g_log_path) return;
    FILE *f = fopen(g_log_path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    long from = n > 900 ? n - 900 : 0;
    fseek(f, from, SEEK_SET);
    char tail[1000];
    size_t got = fread(tail, 1, sizeof tail - 1, f);
    tail[got] = 0;
    fclose(f);
    copy_log_to_clipboard();
    char msg[2048];
    snprintf(msg, sizeof msg, "The game stopped (code %d). The end of the log:\n\n%s\n\nThe log is copied to the clipboard: paste it (Ctrl+V) into your GitHub issue.\nFull log: %s",
             code, tail, g_log_path);
    MessageBoxA(NULL, msg, "A Link Between Worlds (native port)", MB_ICONERROR | MB_OK);
}

static void prof_stop(void);   /* the sampling profiler (ALBW_PROFILE), below: ended before the process ends */
static void fatal(const char *fmt, ...) {
    prof_stop();
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "albw: %s\n", msg);
    fflush(stderr);
    MessageBoxA(NULL, msg, "A Link Between Worlds (native port)", MB_ICONERROR | MB_OK);
    ExitProcess(1);
}

static void slashes(char *s) { for (; *s; s++) if (*s == '\\') *s = '/'; }

/* call an ELF function with a 16-byte aligned stack: fn(a[0], ..., a[n-1]) */
uintptr_t call_elf(void *fn, int n, const uintptr_t *a);
/* run fn(arg) with the stack pointer at top (16-byte aligned) */
uintptr_t stack_call(void *fn, void *arg, void *top);
__asm__(
    ".text\n"
    ".globl _call_elf\n"
    "_call_elf:\n"
    "  push %ebp\n"
    "  mov %esp, %ebp\n"
    "  push %esi\n"
    "  push %edi\n"
    "  mov 8(%ebp), %eax\n"      /* fn */
    "  mov 12(%ebp), %ecx\n"     /* n */
    "  mov 16(%ebp), %esi\n"     /* a */
    "  lea (,%ecx,4), %edx\n"
    "  sub %edx, %esp\n"
    "  and $-16, %esp\n"
    "  mov %esp, %edi\n"
    "  cld\n"
    "  rep movsl\n"
    "  call *%eax\n"
    "  lea -8(%ebp), %esp\n"
    "  pop %edi\n"
    "  pop %esi\n"
    "  pop %ebp\n"
    "  ret\n"
    ".globl _stack_call\n"
    "_stack_call:\n"
    "  push %ebp\n"
    "  mov %esp, %ebp\n"
    "  mov 8(%ebp), %eax\n"      /* fn */
    "  mov 12(%ebp), %ecx\n"     /* arg */
    "  mov 16(%ebp), %esp\n"     /* new stack top */
    "  and $-16, %esp\n"
    "  sub $12, %esp\n"
    "  push %ecx\n"
    "  call *%eax\n"
    "  mov %ebp, %esp\n"
    "  pop %ebp\n"
    "  ret\n");
static uintptr_t call_elf1(void *fn, uintptr_t x) { return call_elf(fn, 1, &x); }
static uintptr_t call_elf2(void *fn, uintptr_t x, uintptr_t y) { uintptr_t a[2] = {x, y}; return call_elf(fn, 2, a); }

/* ------------------------------------------------------------------ 1. fixed address ranges */

/* reserved at start-up, before SDL3.dll and the GL driver load; lx_mmap commits inside them */
static const struct { uintptr_t base, size; } g_fixed[] = {
    {0x08000000u, 0x02000000u},   /* the game program's image (ELF, linked at 0x08048000) */
    {0x1F000000u, 0x00600000u},   /* VRAM (sdk/gfx.c) */
    {0x30000000u, 0x00400000u},   /* the game's data (tools/gen_data.py sections .albw_ro / _rw / _zi) */
    {0x40000000u, 0x1C000000u},   /* pmem areas: heap, device, arena, stacks (runtime/pmem.c) */
};
static int in_fixed(uintptr_t a, size_t n) {
    for (size_t i = 0; i < sizeof g_fixed / sizeof *g_fixed; i++)
        if (a >= g_fixed[i].base && a + n <= g_fixed[i].base + g_fixed[i].size) return 1;
    return 0;
}
/* what sits in a range we need: "0x41000000 (+0x10000 bytes, mapped file) C:\\...\\x.dll" (for the error text) */
static void describe_blocker(uintptr_t base, size_t size, char *out, size_t n) {
    MEMORY_BASIC_INFORMATION mi;
    out[0] = 0;
    for (uintptr_t a = base; a < base + size; ) {
        if (!VirtualQuery((void *)a, &mi, sizeof mi)) return;
        if (mi.State != MEM_FREE) {
            char mod[MAX_PATH] = "";
            if (mi.AllocationBase) GetModuleFileNameA((HMODULE)mi.AllocationBase, mod, sizeof mod);
            snprintf(out, n, "\nIn the way: %#x (+%#x bytes, %s) %s", (unsigned)(uintptr_t)mi.BaseAddress, (unsigned)mi.RegionSize,
                     mi.Type == MEM_IMAGE ? "a DLL" : mi.Type == MEM_MAPPED ? "a mapped file" : "private memory", mod);
            return;
        }
        a = (uintptr_t)mi.BaseAddress + mi.RegionSize;
    }
}
/* Windows loads apphelp.dll (the compatibility shim) into a program it has not seen before. System DLLs
   keep one address until the next reboot, so when it lands inside a range the game needs, starting
   again does not help (issue 10: "In the way: 0x57f60000 ... apphelp.dll", fine on the second start).
   This program needs no compatibility fixes, so that one DLL is unloaded. Only apphelp.dll is touched:
   unloading an unknown DLL (antivirus hooks, overlays) could crash. Returns 1 if the DLL is gone. */
static char g_unloaded[MAX_PATH];   /* logged once the log file is open */
static int unload_blockers(uintptr_t base, size_t size) {
    MEMORY_BASIC_INFORMATION mi;
    int freed = 0;
    for (uintptr_t a = base; a < base + size; ) {
        if (!VirtualQuery((void *)a, &mi, sizeof mi)) break;
        if (mi.State != MEM_FREE && mi.Type == MEM_IMAGE && mi.AllocationBase) {
            HMODULE m = (HMODULE)mi.AllocationBase;
            char mod[MAX_PATH] = "";
            GetModuleFileNameA(m, mod, sizeof mod);
            const char *leaf = strrchr(mod, '\\');
            if (leaf && !_stricmp(leaf + 1, "apphelp.dll")) {
                for (int n = 0; n < 8; n++) {   /* the load count may be above 1 */
                    if (!FreeLibrary(m)) break;
                    MEMORY_BASIC_INFORMATION t;
                    if (!VirtualQuery(m, &t, sizeof t) || t.State == MEM_FREE || t.AllocationBase != m) {
                        snprintf(g_unloaded, sizeof g_unloaded, "%s", mod);
                        freed = 1;
                        break;
                    }
                }
            }
            a = (uintptr_t)m + 0x1000;
            continue;
        }
        a = (uintptr_t)mi.BaseAddress + mi.RegionSize;
    }
    return freed;
}
/* The reliable way to get the fixed ranges (issue 10): a DLL Windows loads on its own (apphelp.dll,
   antivirus hooks) or a heap can land inside them before this program's first line runs, and a
   system DLL keeps its address until the next reboot, so starting again does not always help.
   Instead the first process starts a copy of itself suspended - only the exe and ntdll are mapped
   then, no DLL has loaded - reserves the ranges inside that copy with VirtualAllocEx, and lets it
   run. Windows places every later DLL around them. The copy knows it was started this way from
   ALBW_LAUNCHED. If anything fails, this process carries on as before (reserve_fixed below). */
static int g_launched;   /* this process was started by launch_reserved(): the ranges are already reserved */
static void launch_reserved(const char *cur_ver) {
    char exe[MAX_PATH];
    if (!GetModuleFileNameA(NULL, exe, sizeof exe)) return;
    /* F13e: never offer self-update when launched from a renamed *.old backup executable */
    const char *leaf = strrchr(exe, '\\');
    const char *leaf2 = strrchr(exe, '/');
    if (leaf2 && (!leaf || leaf2 > leaf)) leaf = leaf2;
    leaf = leaf ? leaf + 1 : exe;
    int can_self_upd = !albw_upd_ends_ci(leaf, ".old");
    if (can_self_upd) {
        /* SPEC-update-flow 5.3: a folder the installer could not write (Program Files, read-only media) gets
           "Get vX from GitHub" in the menu instead of an install that fails after the game has closed */
        char dir[MAX_PATH];
        snprintf(dir, sizeof dir, "%.*s", (int)(leaf > exe ? leaf - exe - 1 : 0), exe);
        for (char *p = dir; *p; p++) if (*p == '\\') *p = '/';
        if (!dir[0] || albw_win_upd_check_writable(dir) != 0) can_self_upd = 0;
    }

    char req_token[17] = "", req_file[MAX_PATH * 2] = "";
    _putenv("ALBW_LAUNCHED=1");
    if (can_self_upd) {
        char cfg_dir[MAX_PATH * 2], tok_env[64], file_env[MAX_PATH * 2 + 32];
        albw_win_update_cfg_dir(cfg_dir, sizeof cfg_dir);
        albw_win_upd_mkdirs(cfg_dir, 0);
        albw_win_upd_gen_nonce(req_token);
        snprintf(req_file, sizeof req_file, "%s/update.req", cfg_dir);
        DeleteFileA(req_file);
        snprintf(tok_env, sizeof tok_env, "%s=%s", ALBW_UPD_REQ_TOKEN_ENV, req_token);
        snprintf(file_env, sizeof file_env, "%s=%s", ALBW_UPD_REQ_FILE_ENV, req_file);
        _putenv(ALBW_UPD_CAN_INSTALL_ENV "=1");
        _putenv(tok_env);
        _putenv(file_env);
    } else {
        _putenv(ALBW_UPD_CAN_INSTALL_ENV "=");
        _putenv(ALBW_UPD_REQ_TOKEN_ENV "=");
        _putenv(ALBW_UPD_REQ_FILE_ENV "=");
    }

    for (int attempt = 0; attempt < 6; attempt++) {
        STARTUPINFOA si = {sizeof si};
        PROCESS_INFORMATION pi;
        if (!CreateProcessA(exe, GetCommandLineA(), NULL, NULL, FALSE, CREATE_SUSPENDED, NULL, NULL, &si, &pi)) break;
        int ok = 1;
        for (size_t i = 0; i < sizeof g_fixed / sizeof *g_fixed && ok; i++)
            ok = VirtualAllocEx(pi.hProcess, (void *)g_fixed[i].base, g_fixed[i].size, MEM_RESERVE, PAGE_NOACCESS) != NULL;
        if (ok) {
            if (ResumeThread(pi.hThread) != (DWORD)-1) {
                CloseHandle(pi.hThread);
                /* stay until the game ends and pass its exit code on, so a script, "start /wait" or another
                   launcher sees the real run, not a process that ends at once */
                DWORD code = 0;
                WaitForSingleObject(pi.hProcess, INFINITE);
                GetExitCodeProcess(pi.hProcess, &code);
                CloseHandle(pi.hProcess);
                if (code == ALBW_UPD_EXIT_INSTALL && can_self_upd) {
                    /* F4: authenticate exit 42 via one-shot request token file, then delete it immediately */
                    int valid_req = albw_upd_token_file_matches(req_file, req_token);
                    DeleteFileA(req_file);
                    _putenv("ALBW_LAUNCHED=");
                    _putenv(ALBW_UPD_CAN_INSTALL_ENV "=");
                    _putenv(ALBW_UPD_REQ_TOKEN_ENV "=");
                    _putenv(ALBW_UPD_REQ_FILE_ENV "=");
                    if (valid_req)
                        ExitProcess((UINT)albw_win_update_run_install(cur_ver, GetCommandLineA()));
                } else if (can_self_upd && req_file[0]) {
                    DeleteFileA(req_file);
                }
                ExitProcess(code);
            }
        }
        /* the new process's own stack, heap or PEB took part of a range (placement is random): try again */
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
    if (can_self_upd && req_file[0]) DeleteFileA(req_file);
    _putenv("ALBW_LAUNCHED=");
    _putenv(ALBW_UPD_CAN_INSTALL_ENV "=");
    _putenv(ALBW_UPD_REQ_TOKEN_ENV "=");
    _putenv(ALBW_UPD_REQ_FILE_ENV "=");
}
/* every range reserved by launch_reserved()? */
static int already_reserved(uintptr_t base, size_t size) {
    MEMORY_BASIC_INFORMATION mi;
    return g_launched && VirtualQuery((void *)base, &mi, sizeof mi) && mi.State == MEM_RESERVE &&
           (uintptr_t)mi.AllocationBase == base && mi.RegionSize >= size;
}
static void reserve_fixed(void) {
    for (size_t i = 0; i < sizeof g_fixed / sizeof *g_fixed; i++)
        if (!already_reserved(g_fixed[i].base, g_fixed[i].size) &&
            !VirtualAlloc((void *)g_fixed[i].base, g_fixed[i].size, MEM_RESERVE, PAGE_NOACCESS) &&
            !(unload_blockers(g_fixed[i].base, g_fixed[i].size) &&
              VirtualAlloc((void *)g_fixed[i].base, g_fixed[i].size, MEM_RESERVE, PAGE_NOACCESS))) {
            DWORD err = GetLastError();
            /* Windows places heaps, stacks and DLLs differently on every start (ASLR): something
               sits in a range the game needs. Starting again almost always gets a free layout. */
            const char *r = getenv("ALBW_RELAUNCH");
            int tries = r ? atoi(r) : 0;
            if (tries < 12) {
                char env[32];
                snprintf(env, sizeof env, "ALBW_RELAUNCH=%d", tries + 1);
                _putenv(env);
                STARTUPINFOA si = {sizeof si};
                PROCESS_INFORMATION pi;
                if (CreateProcessA(NULL, GetCommandLineA(), NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) ExitProcess(0);
            }
            char why[600];
            describe_blocker(g_fixed[i].base, g_fixed[i].size, why, sizeof why);
            fatal("cannot reserve memory at %#x (+%#x): error %lu (tried %d times).%s\nRestart the program; if it keeps happening, tell the developer.",
                  (unsigned)g_fixed[i].base, (unsigned)g_fixed[i].size, err, tries + 1, why);
        }
}

/* ------------------------------------------------------------------ 2. the ELF image */

typedef struct { uint8_t ident[16]; uint16_t type, machine; uint32_t version, entry, phoff, shoff, flags;
                 uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; } Ehdr;
typedef struct { uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align; } Phdr;
typedef struct { uint32_t name, type, flags, addr, offset, size, link, info, addralign, entsize; } Shdr;
typedef struct { uint32_t name, value, size; uint8_t info, other; uint16_t shndx; } Sym;
typedef struct { uint32_t offset, info; } Rel;

static uint8_t *g_file;
static size_t g_file_size;
static uint32_t g_dyn_symtab, g_dyn_strtab, g_rel, g_relsz, g_jmprel, g_pltrelsz, g_init_array, g_init_arraysz;
/* the program headers as load_elf() found them (inside g_file, which is never freed): dl_iterate_phdr and the
   final page protections (protect_elf) read them */
static const Phdr *g_phdr;
static int g_phnum;

static void load_elf(void) {
    FILE *f = fopen(g_elf_path, "rb");
    if (!f) fatal("cannot open the game program %s (it must be next to ALBW.exe)", g_elf_path);
    fseek(f, 0, SEEK_END);
    g_file_size = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    g_file = malloc(g_file_size);
    if (!g_file || fread(g_file, 1, g_file_size, f) != g_file_size) fatal("cannot read %s", g_elf_path);
    fclose(f);
    if (g_file_size < sizeof(Ehdr)) fatal("%s is not a 32-bit x86 Linux executable (too short)", g_elf_path);
    const Ehdr *eh = (const Ehdr *)g_file;
    if (memcmp(eh->ident, "\x7f" "ELF", 4) || eh->ident[4] != 1 || eh->machine != 3 || eh->type != 2)
        fatal("%s is not a 32-bit x86 Linux executable", g_elf_path);
    if (eh->phentsize != sizeof(Phdr) || eh->phoff > g_file_size || (size_t)eh->phnum * sizeof(Phdr) > g_file_size - eh->phoff)
        fatal("%s has a broken program header table", g_elf_path);
    const Phdr *ph = (const Phdr *)(g_file + eh->phoff);
    g_phdr = ph;
    g_phnum = eh->phnum;
    /* each LOAD segment committed read-write-execute while it is filled, relocated and patched; protect_elf()
       gives every page its segment's final protection afterwards */
    for (int i = 0; i < eh->phnum; i++) {
        if (ph[i].type != 1) continue;
        uint32_t lo = ph[i].vaddr & ~0xFFFu, hi = (ph[i].vaddr + ph[i].memsz + 0xFFF) & ~0xFFFu;
        if (!in_fixed(lo, hi - lo)) fatal("the game program's segment %#x..%#x is outside the reserved ranges", lo, hi);
        if (!VirtualAlloc((void *)lo, hi - lo, MEM_COMMIT, PAGE_EXECUTE_READWRITE))
            fatal("cannot map the game program at %#x (+%#x): error %lu", lo, hi - lo, GetLastError());
        memcpy((void *)(uintptr_t)ph[i].vaddr, g_file + ph[i].offset, ph[i].filesz);
        /* the rest (bss) is zero: fresh VirtualAlloc pages */
    }
    for (int i = 0; i < eh->phnum; i++) {
        if (ph[i].type != 2) continue;   /* PT_DYNAMIC */
        for (const uint32_t *d = (const uint32_t *)(uintptr_t)ph[i].vaddr; d[0]; d += 2)
            switch (d[0]) {
            case 6: g_dyn_symtab = d[1]; break;
            case 5: g_dyn_strtab = d[1]; break;
            case 17: g_rel = d[1]; break;
            case 18: g_relsz = d[1]; break;
            case 23: g_jmprel = d[1]; break;
            case 2: g_pltrelsz = d[1]; break;
            case 25: g_init_array = d[1]; break;
            case 27: g_init_arraysz = d[1]; break;
            }
    }
    if (!g_dyn_symtab || !g_dyn_strtab) fatal("%s has no dynamic symbol table", g_elf_path);
}

/* dl_iterate_phdr for the game program (native/runtime/crash.c albw_code_range_init: the code range robust_pmf.h's
   delegate guard checks against; runtime/prof.c). One object, the main program: no name, load bias 0 (an ET_EXEC
   at its link addresses). The structure is glibc's i386 struct dl_phdr_info, spelled with 32-bit words: i386
   Linux aligns its two 64-bit counters to 4 bytes inside a struct, MinGW to 8, so `unsigned long long` here
   would only match by luck. */
typedef struct {
    uint32_t addr;            /* +0  dlpi_addr (Elf32_Addr) */
    const char *name;         /* +4  dlpi_name */
    const Phdr *phdr;         /* +8  dlpi_phdr (Elf32_Phdr: p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align) */
    uint16_t phnum, pad;      /* +12 dlpi_phnum (Elf32_Half) */
    uint32_t adds[2];         /* +16 dlpi_adds (unsigned long long) */
    uint32_t subs[2];         /* +24 dlpi_subs */
    uint32_t tls_modid;       /* +32 dlpi_tls_modid (size_t) */
    void *tls_data;           /* +36 dlpi_tls_data */
} LxDlPhdrInfo;
_Static_assert(sizeof(Phdr) == 32, "Elf32_Phdr is 32 bytes");
_Static_assert(offsetof(Phdr, vaddr) == 8 && offsetof(Phdr, memsz) == 20 && offsetof(Phdr, flags) == 24, "Elf32_Phdr layout");
_Static_assert(offsetof(LxDlPhdrInfo, name) == 4 && offsetof(LxDlPhdrInfo, phdr) == 8 && offsetof(LxDlPhdrInfo, phnum) == 12 &&
               offsetof(LxDlPhdrInfo, adds) == 16 && offsetof(LxDlPhdrInfo, tls_data) == 36 && sizeof(LxDlPhdrInfo) == 40,
               "glibc i386 struct dl_phdr_info layout");
static int lx_dl_iterate_phdr(void *cb, void *data) {
    if (!cb || !g_phdr) return 0;
    LxDlPhdrInfo info;
    memset(&info, 0, sizeof info);
    info.name = "";
    info.phdr = g_phdr;
    info.phnum = (uint16_t)g_phnum;
    info.adds[0] = 1;   /* one object loaded, none removed */
    uintptr_t a[3] = {(uintptr_t)&info, sizeof info, (uintptr_t)data};
    return (int)call_elf(cb, 3, a);   /* the callback is ELF code: aligned stack */
}

/* 6. the final page protections of the game program, once relocations and the canary patch are done: each page
   gets its LOAD segments' flags (PF_X 1, PF_W 2, PF_R 4), the union when two segments share a page - what Linux's
   loader maps. (GNU_RELRO is not applied: .got / .data.rel.ro stay writable, as before.) ALBW_ELF_RWX=1 keeps the
   old read-write-execute image, for a report that blames this. */
static DWORD seg_protection(uint32_t f) {
    if (f & 1) return (f & 2) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    if (f & 2) return PAGE_READWRITE;
    return (f & 4) ? PAGE_READONLY : PAGE_NOACCESS;
}
static const char *seg_protection_name(uint32_t f) {
    static const char *const n[8] = {"---", "--x", "-w-", "-wx", "r--", "r-x", "rw-", "rwx"};
    return n[f & 7];
}
static void protect_elf(void) {
    const char *rwx = getenv("ALBW_ELF_RWX");
    if (rwx && *rwx == '1') { fprintf(stderr, "albw: game program pages stay read-write-execute (ALBW_ELF_RWX=1)\n"); return; }
    uint32_t cut[128];
    int nc = 0;
    for (int i = 0; i < g_phnum; i++) {
        if (g_phdr[i].type != 1 || !g_phdr[i].memsz) continue;
        if (nc + 2 > (int)(sizeof cut / sizeof *cut)) { fprintf(stderr, "albw: warning: too many LOAD segments; game program pages stay read-write-execute\n"); return; }
        cut[nc++] = g_phdr[i].vaddr & ~0xFFFu;
        cut[nc++] = (g_phdr[i].vaddr + g_phdr[i].memsz + 0xFFF) & ~0xFFFu;
    }
    for (int i = 1; i < nc; i++)   /* sort the page boundaries (a handful) */
        for (int j = i; j > 0 && cut[j - 1] > cut[j]; j--) { uint32_t t = cut[j]; cut[j] = cut[j - 1]; cut[j - 1] = t; }
    /* every stretch between two neighbouring boundaries lies wholly inside or outside each segment's pages */
    for (int k = 0; k + 1 < nc; k++) {
        uint32_t lo = cut[k], hi = cut[k + 1], f = 0;
        int any = 0;
        if (lo == hi) continue;
        for (int i = 0; i < g_phnum; i++) {
            if (g_phdr[i].type != 1 || !g_phdr[i].memsz) continue;
            uint32_t slo = g_phdr[i].vaddr & ~0xFFFu, shi = (g_phdr[i].vaddr + g_phdr[i].memsz + 0xFFF) & ~0xFFFu;
            if (slo <= lo && hi <= shi) { f |= g_phdr[i].flags & 7; any = 1; }
        }
        if (!any) continue;
        DWORD old;
        if (!VirtualProtect((void *)(uintptr_t)lo, hi - lo, seg_protection(f), &old))
            fatal("cannot protect the game program at %#x (+%#x): error %lu", lo, hi - lo, GetLastError());
        fprintf(stderr, "albw: game program pages %#x..%#x %s\n", lo, hi, seg_protection_name(f));
    }
}
/* the final protection of a page of the game program (0 when not mapped there), for crash reports */
static DWORD elf_page_protection(uint32_t a) {
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery((void *)(uintptr_t)a, &mi, sizeof mi) || mi.State != MEM_COMMIT) return 0;
    return mi.Protect;
}

/* the ELF's own (static) symbol table: main */
static uint32_t elf_symbol(const char *want) {
    const Ehdr *eh = (const Ehdr *)g_file;
    const Shdr *sh = (const Shdr *)(g_file + eh->shoff);
    for (int i = 0; i < eh->shnum; i++) {
        if (sh[i].type != 2 && sh[i].type != 11) continue;   /* SYMTAB / DYNSYM */
        const Sym *s = (const Sym *)(g_file + sh[i].offset);
        const char *str = (const char *)(g_file + sh[sh[i].link].offset);
        for (uint32_t k = 0; k < sh[i].size / sizeof *s; k++)
            if (s[k].shndx && !strcmp(str + s[k].name, want)) return s[k].value;
    }
    return 0;
}

/* the ELF function containing an address (nearest symbol below it), for crash reports */
static const char *elf_name_of(uint32_t a, uint32_t *off) {
    const Ehdr *eh = (const Ehdr *)g_file;
    const Shdr *sh = (const Shdr *)(g_file + eh->shoff);
    const char *best = NULL;
    uint32_t bv = 0;
    for (int i = 0; i < eh->shnum; i++) {
        if (sh[i].type != 2) continue;   /* SYMTAB */
        const Sym *sy = (const Sym *)(g_file + sh[i].offset);
        const char *str = (const char *)(g_file + sh[sh[i].link].offset);
        for (uint32_t k = 0; k < sh[i].size / sizeof *sy; k++)
            if ((sy[k].info & 0xF) == 2 && sy[k].value <= a && sy[k].value > bv) { bv = sy[k].value; best = str + sy[k].name; }
    }
    *off = a - bv;
    return best;
}
static int in_elf(uint32_t a) { return (a >= 0x08048000u && a < 0x0A000000u) || (a >= 0x30000000u && a < 0x30400000u); }
static void where_is(uint32_t a, char *out, size_t n);
static int in_code(uint32_t a);
/* how many bytes from a on can be read without a new fault (committed, readable, no guard page; within one
   region, so a run that crosses into the next region counts only up to its end) */
static size_t readable_bytes(const void *a) {
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery(a, &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
    if (!(mi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) return 0;
    uintptr_t base = (uintptr_t)mi.BaseAddress, p = (uintptr_t)a;
    if (p < base || p - base >= mi.RegionSize) return 0;
    return mi.RegionSize - (p - base);   /* no base + size: overflow-free */
}
static int readable(const void *a, size_t n) { return n <= readable_bytes(a); }
/* the 3DS game's own code addresses (USA/EU .text, 0x00100000..0x007FFFFF): no code of the port lives there (the
   game program is linked at 0x08048000, ALBW.exe at 0x02000000: windows/build_windows.sh), so a jump there is a
   call through a function pointer the decompiled code never relocated */
static int in_3ds_text(uint32_t a) { return a >= 0x00100000u && a < 0x00800000u; }
/* the crash jumped to an address that is not code: why, or NULL */
static const char *bad_pc(uint32_t pc, const EXCEPTION_RECORD *er) {
    if (pc < 0x10000u) return "jumped to a null / low address";
    int dep = er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2 && er->ExceptionInformation[0] == 8 &&
              er->ExceptionInformation[1] == pc;   /* DEP: an instruction fetch from non-executable memory */
    MEMORY_BASIC_INFORMATION mi;
    int exec = VirtualQuery((void *)(uintptr_t)pc, &mi, sizeof mi) && mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
               (mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
    if (in_3ds_text(pc) && (dep || !exec)) return "called un-relocated 3DS address";
    if (dep || !exec) return "jumped to memory that is not code";
    return NULL;
}
/* this thread is inside report_exception() (a TLS slot, allocated in main before the handler is added: not
   __thread, whose MinGW emulation allocates and locks). A fault in the report itself is then passed on at once:
   no recursion, no second report taking stderr's lock again. */
static DWORD g_crash_tls = TLS_OUT_OF_INDEXES;
static void report_exception(EXCEPTION_POINTERS *ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    {   /* every exception that is raised (first 40): real Windows kills the process on a bad SEH chain, silently */
        static volatile LONG all;
        if (InterlockedIncrement(&all) <= 40) {
            NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
            char w[300];
            where_is((uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress, w, sizeof w);
            fprintf(stderr, "albw: exception %#lx at %s, thread %lu, esp %#lx, TEB stack %p..%p, seh %p\n", code, w, GetCurrentThreadId(),
                    ep->ContextRecord->Esp, tib->StackLimit, tib->StackBase, tib->ExceptionList);
            if (code == 0xE06D7363u && ep->ExceptionRecord->NumberParameters >= 3) {   /* MSVC C++ throw: name the type */
                const uint32_t *ti = (const uint32_t *)(uintptr_t)ep->ExceptionRecord->ExceptionInformation[2];
                if (ti && readable(ti, 16) && ti[3]) {
                    const uint32_t *arr = (const uint32_t *)(uintptr_t)ti[3];
                    if (readable(arr, 8) && arr[0] > 0 && arr[0] < 32) {
                        const uint32_t *ct = (const uint32_t *)(uintptr_t)arr[1];
                        if (readable(ct, 8) && ct[1]) {
                            const char *nm = (const char *)(uintptr_t)ct[1] + 8;
                            size_t nn = readable_bytes(nm);   /* the name may end at the region's end: print only what is there */
                            if (nn)
                                fprintf(stderr, "albw:    C++ type %.*s (%u catchable types)\n", (int)(nn < 80 ? nn : 80), nm, (unsigned)arr[0]);
                        }
                    }
                }
            }
            /* the SEH chain as Windows will walk it */
            int k = 0;
            for (void **r = (void **)tib->ExceptionList; r && r != (void **)-1 && k < 14; r = (void **)r[0], k++) {
                if (!readable(r, 8)) { fprintf(stderr, "albw:    seh[%d] %p UNREADABLE\n", k, (void *)r); break; }
                where_is((uint32_t)(uintptr_t)r[1], w, sizeof w);
                fprintf(stderr, "albw:    seh[%d] %p -> next %p handler %s%s\n", k, (void *)r, r[0], w,
                        ((uint8_t *)r < (uint8_t *)tib->StackLimit || (uint8_t *)r + 8 > (uint8_t *)tib->StackBase) ? "  OUTSIDE STACK BOUNDS" : "");
            }
            fflush(stderr);
        }
    }
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
        code != EXCEPTION_PRIV_INSTRUCTION && code != EXCEPTION_STACK_OVERFLOW)
        return;
    CONTEXT *c = ep->ContextRecord;
    uint32_t off;
    const char *n = in_code((uint32_t)c->Eip) ? elf_name_of((uint32_t)c->Eip, &off) : NULL;   /* data (.albw_ro / _rw) has no function to name */
    fprintf(stderr, "albw: CRASH %#lx at eip %#lx (%s+%#x) esp %#lx; thread %lu; eax %#lx ebx %#lx ecx %#lx edx %#lx esi %#lx edi %#lx ebp %#lx\n",
            code, c->Eip, n ? n : "?", n ? off : 0, c->Esp, GetCurrentThreadId(), c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp);
    const EXCEPTION_RECORD *er = ep->ExceptionRecord;
    if (code == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
        uint32_t fa = (uint32_t)er->ExceptionInformation[1];
        ULONG_PTR kind = er->ExceptionInformation[0];
        fprintf(stderr, "albw:   %s %#x\n", kind == 0 ? "read of" : kind == 1 ? "write to" : kind == 8 ? "instruction fetch from" : "access to", fa);
        if (kind == 1 && in_elf(fa)) {
            DWORD pp = elf_page_protection(fa) & 0xFF;   /* without PAGE_GUARD / NOCACHE / WRITECOMBINE */
            if (pp == PAGE_READONLY || pp == PAGE_EXECUTE_READ)
                fprintf(stderr, "albw:   that page of the game program is read-only (its segment has no PF_W); ALBW_ELF_RWX=1 keeps it writable\n");
        }
    }
    const char *bad = bad_pc((uint32_t)c->Eip, er);
    if (bad) {
        /* nothing at eip to name: the caller's return address is on top of the stack (a call pushed it) */
        char w[300];
        fprintf(stderr, "albw:   bad pc %#lx: %s\n", c->Eip, bad);
        if (readable((void *)(uintptr_t)c->Esp, 4)) {
            uint32_t ra;
            memcpy(&ra, (const void *)(uintptr_t)c->Esp, sizeof ra);
            where_is(ra, w, sizeof w);
            fprintf(stderr, "albw:   [esp+0] return address %s%s\n", w, in_code(ra) ? "" : " (not game code)");
        } else {
            fprintf(stderr, "albw:   [esp+0] unreadable\n");
        }
    }
    /* return addresses on the stack (words that point into the game program's executable segment) */
    uint32_t *sp = (uint32_t *)(uintptr_t)c->Esp;
    int shown = 0;
    for (int i = 0; i < 2048 && shown < 16; i++) {
        if (!readable(sp + i, 4)) break;
        uint32_t w = sp[i];
        if (in_code(w)) {
            const char *m = elf_name_of(w, &off);
            fprintf(stderr, "albw:   [esp+%#x] %#x %s+%#x\n", i * 4, w, m ? m : "?", m ? off : 0);
            shown++;
        }
    }
    fflush(stderr);
}
static LONG WINAPI on_exception(EXCEPTION_POINTERS *ep) {
    DWORD err = GetLastError();   /* TlsGetValue / the report change it; the faulting code may read it after a handler */
    if (g_crash_tls == TLS_OUT_OF_INDEXES || TlsGetValue(g_crash_tls)) { SetLastError(err); return EXCEPTION_CONTINUE_SEARCH; }
    TlsSetValue(g_crash_tls, (void *)1);
    report_exception(ep);
    TlsSetValue(g_crash_tls, NULL);
    SetLastError(err);
    return EXCEPTION_CONTINUE_SEARCH;
}


/* ------------------------------------------------------------------ boot watchdog
   Real-Windows reports (issue 7) end the log right after "audio: SDL3 'wasapi'" with a black window:
   the game is stuck somewhere and nothing says where. After the game starts, a helper thread
   samples every thread of the process (EIP, and the game functions found on its stack) a few
   times, so the next log shows who waits for whom. A thread that sits in Windows code is named
   by module (opengl32.dll+0x1234, SDL3.dll+..., a driver). */
static void where_is(uint32_t a, char *out, size_t n) {
    uint32_t off;
    if (in_elf(a)) {
        const char *m = elf_name_of(a, &off);
        snprintf(out, n, "%#x %s+%#x", a, m ? m : "?", m ? off : 0);
        return;
    }
    HMODULE mod = NULL;
    char path[MAX_PATH] = "";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(uintptr_t)a, &mod) &&
        GetModuleFileNameA(mod, path, sizeof path)) {
        const char *b = strrchr(path, '\\');
        snprintf(out, n, "%#x %s+%#x", a, b ? b + 1 : path, (unsigned)(a - (uint32_t)(uintptr_t)mod));
    } else {
        snprintf(out, n, "%#x (unknown)", a);
    }
}
/* an address inside an executable segment of the game program (return addresses, not data) */
static int in_code(uint32_t a) {
    const Ehdr *eh = (const Ehdr *)g_file;
    const Phdr *ph = (const Phdr *)(g_file + eh->phoff);
    for (int i = 0; i < eh->phnum; i++)
        if (ph[i].type == 1 && (ph[i].flags & 1) && a >= ph[i].vaddr && a < ph[i].vaddr + ph[i].filesz) return 1;
    return 0;
}
/* One thread's state, copied while it is suspended. Nothing in here may take a lock another thread could
   hold (no printf, no malloc, no module lookups): a suspended thread that holds the stderr, heap or
   loader lock would block the watchdog, and the game would never be resumed. */
#define SNAP_WORDS 4000
typedef struct { DWORD id; uint32_t eip, esp; int n; uint32_t w[SNAP_WORDS]; } ThreadSnap;
static int snap_thread(DWORD id, ThreadSnap *s) {
    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, id);
    if (!h) return 0;
    int ok = 0;
    if (SuspendThread(h) != (DWORD)-1) {
        CONTEXT c;
        memset(&c, 0, sizeof c);
        c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        if (GetThreadContext(h, &c)) {
            s->id = id; s->eip = c.Eip; s->esp = c.Esp; s->n = 0;
            MEMORY_BASIC_INFORMATION mbi;
            if (VirtualQuery((void *)(uintptr_t)c.Esp, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
                uintptr_t end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize, bytes = end - c.Esp;
                if (bytes > SNAP_WORDS * 4) bytes = SNAP_WORDS * 4;
                memcpy(s->w, (void *)(uintptr_t)c.Esp, bytes & ~(uintptr_t)3);
                s->n = (int)(bytes / 4);
            }
            ok = 1;
        }
        ResumeThread(h);
    }
    CloseHandle(h);
    return ok;
}
static void print_snap(int round, const ThreadSnap *s) {   /* the thread is running again here */
    char w[300], line[2600];
    where_is(s->eip, w, sizeof w);
    int k = snprintf(line, sizeof line, "albw: watchdog %d: thread %lu eip %s esp %#x", round, s->id, w, s->esp), shown = 0;
    for (int i = 0; i < s->n && shown < 14 && k < (int)sizeof line - 340; i++)
        if (in_code(s->w[i])) {   /* return addresses: words on the stack that point into the game's code */
            where_is(s->w[i], w, sizeof w);
            k += snprintf(line + k, sizeof line - (size_t)k, "\nalbw:     [esp+%#x] %s", i * 4, w);
            shown++;
        }
    fprintf(stderr, "%s\n", line);
}
/* Windows marks a window "not responding" after 5 s without message handling: the signal that something is stuck */
static BOOL CALLBACK hung_window_cb(HWND w, LPARAM p) {
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(w) && IsHungAppWindow(w)) *(int *)p = 1;
    return TRUE;
}
static volatile LONG g_watchdog_tid;
static volatile LONG g_prof_tid;

static DWORD WINAPI watchdog_main(void *p) {
    (void)p;
    InterlockedExchange(&g_watchdog_tid, (LONG)GetCurrentThreadId());
    static const int secs[] = {4, 4, 8, 16, 30, 60};   /* samples after 4, 8, 16, 32, 62, 122 s */
    int t = 0;
    for (unsigned r = 0; r < sizeof secs / sizeof *secs; r++) {
        Sleep((DWORD)secs[r] * 1000);
        t += secs[r];
        DWORD me = GetCurrentThreadId();
        int hung = 0;
        EnumWindows(hung_window_cb, (LPARAM)&hung);
        if (!hung) { fprintf(stderr, "albw: watchdog %u: %d s after start-up: the windows respond\n", r + 1, t); continue; }
        fprintf(stderr, "albw: watchdog %u: %d s after start-up: a window is NOT RESPONDING; threads of the game:\n", r + 1, t);
        {   /* who holds the C++ static-init guard lock (runtime/cxxabi.c)? LxMutex: state +0, owner +4, count +8, kind +12 */
            uint32_t ga = elf_symbol("guard_lock");
            if (ga) {
                volatile uint32_t *m = (volatile uint32_t *)(uintptr_t)ga;
                fprintf(stderr, "albw: watchdog %u: guard_lock owner thread %lu, count %d, kind %d, state %#x\n", r + 1, (unsigned long)m[1], (int)m[2], (int)m[3], (unsigned)m[0]);
            }
        }
        {   /* the game's own scheduler: which game thread holds the application core */
            uint32_t sd = elf_symbol("albw_sched_dump");
            if (sd) ((void (*)(void))(uintptr_t)sd)();
        }
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) continue;
        static ThreadSnap snaps[64];
        int ns = 0;
        THREADENTRY32 te = {sizeof te};
        DWORD ptid = (DWORD)InterlockedCompareExchange(&g_prof_tid, 0, 0);
        for (BOOL ok = Thread32First(snap, &te); ok && ns < 64; ok = Thread32Next(snap, &te))
            if (te.th32OwnerProcessID == GetCurrentProcessId() && te.th32ThreadID != me && (!ptid || te.th32ThreadID != ptid) &&
                snap_thread(te.th32ThreadID, &snaps[ns]))
                ns++;
        CloseHandle(snap);
        for (int i = 0; i < ns; i++) print_snap((int)r + 1, &snaps[i]);
        fflush(stderr);
    }
    InterlockedExchange(&g_watchdog_tid, 0);
    return 0;
}

/* ------------------------------------------------------------------ sampling profiler (ALBW_PROFILE)
   The Windows side of native/runtime/prof.c. There, SIGPROF samples the running thread's PC every 1 ms of CPU
   time; the loader stubs sigaction / setitimer, so on Windows a helper thread does it instead: about 1000 times a
   second it suspends each sampled thread, reads its EIP (GetThreadContext, CONTEXT_CONTROL) and resumes it. The
   file is the same as prof.c's (tools/prof_report.py reads both), plus "# thread" lines and extra header fields.

     ALBW_PROFILE=<file>        turn it on; <file> is rewritten every 600 presented frames (the game's prof_frame()
                                counts them in albw_prof_frames), every 10 s when no frames are presented, and when
                                the game exits. A relative path is relative to the working directory (logged).
     ALBW_PROFILE_HZ=<n>        ticks per second (default 1000, 10..10000)
     ALBW_PROFILE_THREADS=game  sample only the game's threads: the main thread, threads from pthread_create and the
                                thread running the audio callback. Default: every thread of the process (SDL, the
                                OpenGL driver's workers, ...), which is what SIGPROF sees on Linux
     ALBW_PROFILE_WALL=1        also sample threads that used no CPU since the last tick (blocked threads: wall-clock
                                time). By default such a thread is counted as "idle" and not sampled: a profile of
                                CPU time, like ITIMER_PROF

   Only the process that runs the game starts it: launch_reserved()'s outer process exits (or waits for the child)
   before prof_start(). It sets ALBW_PROFILE_LOADER=1 for the game's prof_init(), which then only counts frames and
   leaves <file> alone (two writers would clobber each other).

   Deadlock safety: between SuspendThread and ResumeThread the sampler only calls GetThreadContext and writes into
   the context on its own stack - no allocation, no output, no module or heap lock (a suspended thread may hold any
   of them; see snap_thread). Everything that may lock (thread list, symbol lookup, the file) runs while no thread
   is suspended. Exit: prof_stop() (exit, _exit, abort, "Reset game", fatal and a CRT atexit hook) raises the stop
   flag and waits up to 2 s for the sampler before the final dump, so the process never ends with a game thread
   left suspended by it, and never waits forever. A crash keeps the last periodic dump. */
#define PROF_OUT_RING 65536   /* the last outside-the-text EIPs, resolved to module + export at dump (prof.c's ring) */
#define PROF_MAX_THREADS 128
#define PROF_REG 64
#define PROF_STATS 256
/* a thread that used fewer CPU cycles than this since its last check is idle (blocked): the tail of the previous
   suspension (finishing its APC, waiting again) costs a few thousand; real work in a 1 ms tick costs millions */
#define PROF_IDLE_CYCLES 50000u
enum { PROF_ROLE_OTHER, PROF_ROLE_MAIN, PROF_ROLE_PTHREAD, PROF_ROLE_AUDIO };
static const char *const g_prof_role_name[] = {"other", "main", "pthread", "audio"};
static volatile LONG g_prof_on;          /* the sampler runs: threads register their role */
static volatile LONG g_prof_stop;        /* the sampler is asked to end */
static volatile LONG g_prof_stopping;    /* prof_stop() claimed by one thread */
static HANDLE g_prof_thread;
static HANDLE g_prof_done;
static char g_prof_path[MAX_PATH * 2];
static uint32_t *g_prof_hist;            /* 16-byte buckets of the game program's text */
static uint32_t g_prof_lo, g_prof_hi;
static uint32_t g_prof_total, g_prof_outside, g_prof_idle, g_prof_ticks;
static uint32_t g_prof_out_pc[PROF_OUT_RING];
static unsigned g_prof_hz = 1000;
static int g_prof_wall, g_prof_game_only;
static LARGE_INTEGER g_prof_t0, g_prof_qpf;
static volatile uint32_t *g_prof_frames;  /* the game's albw_prof_frames (native/runtime/prof.c), NULL if absent */
/* threads that said what they are (main, pthread, audio): written by those threads, read by the sampler */
static struct { volatile LONG tid, role; } g_prof_reg[PROF_REG];
static volatile LONG g_prof_reg_gen;
/* the sampler's own state (only the sampler thread touches it, and prof_dump after the sampler ended) */
typedef struct { DWORD tid; HANDLE h; ULONG64 cycles; int stat; } ProfThread;
static ProfThread g_prof_t[PROF_MAX_THREADS];
static int g_prof_nt;
typedef struct { DWORD tid; int role; uint32_t samples, idle; } ProfStat;
static ProfStat g_prof_st[PROF_STATS];
static int g_prof_nst;

static void prof_register(LONG role) {
    if (!g_prof_on) return;
    LONG me = (LONG)GetCurrentThreadId();
    for (int i = 0; i < PROF_REG; i++)
        if (g_prof_reg[i].tid == me) { g_prof_reg[i].role = role; return; }
    for (int i = 0; i < PROF_REG; i++)
        if (InterlockedCompareExchange(&g_prof_reg[i].tid, me, 0) == 0) {
            g_prof_reg[i].role = role;
            InterlockedIncrement(&g_prof_reg_gen);
            return;
        }
}
static void prof_unregister(DWORD tid) {   /* a thread that ends (or, for the audio role, was replaced) */
    if (!g_prof_on || !tid) return;
    for (int i = 0; i < PROF_REG; i++)
        if (g_prof_reg[i].tid == (LONG)tid) {
            g_prof_reg[i].role = 0;
            InterlockedCompareExchange(&g_prof_reg[i].tid, 0, (LONG)tid);
            InterlockedIncrement(&g_prof_reg_gen);
            return;
        }
}
static int prof_stat(DWORD tid) {
    for (int i = 0; i < g_prof_nst; i++) if (g_prof_st[i].tid == tid) return i;
    if (g_prof_nst == PROF_STATS) return -1;
    g_prof_st[g_prof_nst] = (ProfStat){tid, PROF_ROLE_OTHER, 0, 0};
    return g_prof_nst++;
}
/* the set of threads to sample (sampler thread, nothing suspended): the registered ones, or every thread of the
   process but the sampler. New threads are opened with the sampler's own handle (a handle keeps the thread's id
   from being reused); threads that are gone are closed. */
static void prof_refresh(DWORD self) {
    static DWORD want[PROF_MAX_THREADS];
    int nw = 0;
    DWORD wtid = (DWORD)InterlockedCompareExchange(&g_watchdog_tid, 0, 0);
    if (g_prof_game_only) {
        for (int i = 0; i < PROF_REG && nw < PROF_MAX_THREADS; i++) {
            DWORD t = (DWORD)g_prof_reg[i].tid;
            if (t && t != self && (!wtid || t != wtid)) want[nw++] = t;
        }
    } else {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) return;
        THREADENTRY32 te = {sizeof te};
        DWORD pid = GetCurrentProcessId();
        for (BOOL ok = Thread32First(snap, &te); ok && nw < PROF_MAX_THREADS; ok = Thread32Next(snap, &te))
            if (te.th32OwnerProcessID == pid && te.th32ThreadID != self && (!wtid || te.th32ThreadID != wtid))
                want[nw++] = te.th32ThreadID;
        CloseHandle(snap);
    }
    for (int i = 0; i < g_prof_nt;) {
        int keep = 0;
        for (int k = 0; k < nw && !keep; k++) keep = want[k] == g_prof_t[i].tid;
        if (keep) { i++; continue; }
        CloseHandle(g_prof_t[i].h);
        g_prof_t[i] = g_prof_t[--g_prof_nt];
    }
    for (int k = 0; k < nw && g_prof_nt < PROF_MAX_THREADS; k++) {
        int have = 0;
        for (int i = 0; i < g_prof_nt && !have; i++) have = g_prof_t[i].tid == want[k];
        if (have) continue;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, want[k]);
        if (!h) continue;
        ProfThread *t = &g_prof_t[g_prof_nt++];
        t->tid = want[k];
        t->h = h;
        t->cycles = 0;
        QueryThreadCycleTime(h, &t->cycles);   /* the first tick compares against now */
        t->stat = prof_stat(want[k]);
    }
    for (int i = 0; i < PROF_REG; i++) {   /* roles (a thread sets its role just after its id: read it each time) */
        DWORD tid = (DWORD)g_prof_reg[i].tid;
        LONG role = g_prof_reg[i].role;
        if (!tid || role <= 0 || role > PROF_ROLE_AUDIO) continue;
        for (int k = 0; k < g_prof_nst; k++) if (g_prof_st[k].tid == tid) g_prof_st[k].role = (int)role;
    }
}
static void prof_record(uint32_t pc) {
    g_prof_total++;
    if (pc >= g_prof_lo && pc < g_prof_hi) g_prof_hist[(pc - g_prof_lo) >> 4]++;
    else g_prof_out_pc[g_prof_outside++ % PROF_OUT_RING] = pc;
}
static void prof_tick(void) {
    g_prof_ticks++;
    for (int i = 0; i < g_prof_nt; i++) {
        ProfThread *t = &g_prof_t[i];
        ProfStat *st = t->stat >= 0 ? &g_prof_st[t->stat] : NULL;
        if (!g_prof_wall) {   /* no CPU used since the last tick: blocked, not sampled */
            ULONG64 cyc = 0;
            if (!QueryThreadCycleTime(t->h, &cyc)) continue;
            /* (the baseline stays: a thread that works a little on many ticks adds up and is sampled now and then) */
            if (cyc - t->cycles < PROF_IDLE_CYCLES) { g_prof_idle++; if (st) st->idle++; continue; }
        }
        CONTEXT c;
        c.ContextFlags = CONTEXT_CONTROL;
        if (SuspendThread(t->h) == (DWORD)-1) continue;
        /* the thread is stopped: nothing here but the context read (no lock, no allocation, no output) */
        BOOL ok = GetThreadContext(t->h, &c);
        ResumeThread(t->h);
        /* the suspension itself runs on the target (a kernel APC wakes even a waiting thread): baseline after it,
           or a blocked thread, once sampled, would look busy on every tick from then on */
        if (!g_prof_wall) QueryThreadCycleTime(t->h, &t->cycles);
        if (!ok) continue;
        prof_record((uint32_t)c.Eip);
        if (st) st->samples++;
    }
}

/* verify a NUL-terminated string starting at `rva` lies within a pinned module's readable image */
static const char *prof_rva_cstr(uintptr_t base, uint32_t size, uint32_t rva) {
    if (!rva || rva >= size) return NULL;
    const char *s = (const char *)(base + rva);
    size_t avail = readable_bytes(s), limit = (size_t)(size - rva);
    if (avail > limit) avail = limit;
    return avail && memchr(s, '\0', avail) != NULL ? s : NULL;
}
/* nearest exported name at or below rva in a pinned loaded module (NULL if none within 64 KB or invalid PE:
   an unexported function far from any export would get a wrong name) */
static const char *prof_export_below(uintptr_t base, uint32_t size, uint32_t rva) {
    if (size < sizeof(IMAGE_DOS_HEADER) || !readable((const void *)base, sizeof(IMAGE_DOS_HEADER))) return NULL;
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    if (dos->e_lfanew < 0 || (uint32_t)dos->e_lfanew > size - sizeof(IMAGE_NT_HEADERS)) return NULL;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + (uint32_t)dos->e_lfanew);
    if (!readable(nt, sizeof *nt) || nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT) return NULL;
    const IMAGE_DATA_DIRECTORY *dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dd->VirtualAddress || !dd->Size || dd->VirtualAddress >= size ||
        dd->Size > size - dd->VirtualAddress || dd->VirtualAddress > size - sizeof(IMAGE_EXPORT_DIRECTORY)) return NULL;
    const IMAGE_EXPORT_DIRECTORY *ed = (const IMAGE_EXPORT_DIRECTORY *)(base + dd->VirtualAddress);
    if (!readable(ed, sizeof *ed) || !ed->NumberOfNames || !ed->NumberOfFunctions) return NULL;
    if (ed->AddressOfFunctions >= size || ed->NumberOfFunctions > (size - ed->AddressOfFunctions) / sizeof(DWORD)) return NULL;
    if (ed->AddressOfNames >= size || ed->NumberOfNames > (size - ed->AddressOfNames) / sizeof(DWORD)) return NULL;
    if (ed->AddressOfNameOrdinals >= size || ed->NumberOfNames > (size - ed->AddressOfNameOrdinals) / sizeof(WORD)) return NULL;
    const DWORD *fn = (const DWORD *)(base + ed->AddressOfFunctions), *nm = (const DWORD *)(base + ed->AddressOfNames);
    const WORD *ord = (const WORD *)(base + ed->AddressOfNameOrdinals);
    if (!readable(fn, ed->NumberOfFunctions * sizeof(DWORD)) ||
        !readable(nm, ed->NumberOfNames * sizeof(DWORD)) ||
        !readable(ord, ed->NumberOfNames * sizeof(WORD))) return NULL;
    const char *best = NULL;
    uint32_t bv = 0;
    for (DWORD i = 0; i < ed->NumberOfNames; i++) {
        if (ord[i] >= ed->NumberOfFunctions) continue;
        uint32_t f = fn[ord[i]];
        if (f >= dd->VirtualAddress && f < dd->VirtualAddress + dd->Size) continue;   /* a forwarder string */
        if (f <= rva && (!best || f >= bv)) {
            const char *cand = prof_rva_cstr(base, size, nm[i]);
            if (cand) { bv = f; best = cand; }
        }
    }
    return best && rva - bv < 0x10000 ? best : NULL;
}
#define PROF_MOD_MAX 256
static struct { HMODULE mod; uintptr_t base, size; char path[MAX_PATH]; } g_prof_mod[PROF_MOD_MAX];
static int g_prof_nmod;
static int prof_module(uint32_t pc) {   /* index into g_prof_mod (pinned for this dump), -1 when no module holds pc */
    for (int i = 0; i < g_prof_nmod; i++)
        if ((uintptr_t)pc - g_prof_mod[i].base < g_prof_mod[i].size) return i;
    HMODULE m;
    if (g_prof_nmod == PROF_MOD_MAX ||
        !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCSTR)(uintptr_t)pc, &m))
        return -1;
    uintptr_t b = (uintptr_t)m;
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)b;
    if (!readable(dos, sizeof *dos) || dos->e_magic != IMAGE_DOS_SIGNATURE ||
        dos->e_lfanew < 0 || (uint32_t)dos->e_lfanew >= 0x100000u) {
        FreeLibrary(m);
        return -1;
    }
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(b + (uint32_t)dos->e_lfanew);
    if (!readable(nt, sizeof *nt) || nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->OptionalHeader.SizeOfImage < sizeof(IMAGE_DOS_HEADER)) {
        FreeLibrary(m);
        return -1;
    }
    g_prof_mod[g_prof_nmod].mod = m;
    g_prof_mod[g_prof_nmod].base = b;
    g_prof_mod[g_prof_nmod].size = nt->OptionalHeader.SizeOfImage;
    if (!GetModuleFileNameA(m, g_prof_mod[g_prof_nmod].path, MAX_PATH))
        snprintf(g_prof_mod[g_prof_nmod].path, MAX_PATH, "module@%08x", (unsigned)b);
    slashes(g_prof_mod[g_prof_nmod].path);
    return g_prof_nmod++;
}
static int prof_cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}
/* write <file> (prof.c's format; tmp + replace). Runs on the sampler thread with nothing suspended, or after it
   ended. Outside samples become "@ <module path> <export or +offset> <count>" (offset from the module base, in
   256-byte blocks, as prof.c); EIPs in no module: "@ [anonymous] +<address> <count>"; the game program outside
   its text segment: "@ albw <function> <count>". */
static void prof_dump(void) {
    if (!g_prof_path[0] || !g_prof_hist) return;
    char tmp[MAX_PATH * 2 + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", g_prof_path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double secs = g_prof_qpf.QuadPart ? (double)(now.QuadPart - g_prof_t0.QuadPart) / (double)g_prof_qpf.QuadPart : 0;
    uint32_t total = g_prof_total, out = g_prof_outside;
    fprintf(f, "# samples %u in_text %u outside %u frames %lu idle %u threads %d hz %u ticks %u seconds %.1f mode %s%s platform windows\n",
            total, total - out, out, g_prof_frames ? (unsigned long)__atomic_load_n(g_prof_frames, __ATOMIC_RELAXED) : 0ul,
            g_prof_idle, g_prof_nst, g_prof_hz, g_prof_ticks, secs, g_prof_game_only ? "game" : "all", g_prof_wall ? "-wall" : "");
    size_t n = (g_prof_hi - g_prof_lo) >> 4;
    for (size_t i = 0; i <= n; i++)
        if (g_prof_hist[i]) fprintf(f, "%x %u\n", (unsigned)(g_prof_lo + (i << 4)), g_prof_hist[i]);
    uint32_t nr = out < PROF_OUT_RING ? out : PROF_OUT_RING;
    uint32_t *pcs = nr ? malloc(nr * sizeof *pcs) : NULL;
    if (pcs) {
        memcpy(pcs, g_prof_out_pc, nr * sizeof *pcs);
        qsort(pcs, nr, sizeof *pcs, prof_cmp_u32);
        static struct { int mod; char sym[96]; uint32_t n; } agg[1024];
        int na = 0;
        for (uint32_t i = 0; i < nr;) {   /* one lookup per 256-byte block (the ring is sorted) */
            uint32_t pc = pcs[i], blk = pc & ~0xFFu, cnt = 0;
            while (i < nr && (pcs[i] & ~0xFFu) == blk) { i++; cnt++; }
            int mod;
            char sym[96];
            if (in_elf(pc)) {
                uint32_t off;
                const char *nm = elf_name_of(pc, &off);
                mod = -2;
                if (nm) snprintf(sym, sizeof sym, "%s", nm); else snprintf(sym, sizeof sym, "+%x", blk);
            } else if ((mod = prof_module(pc)) >= 0) {
                const char *nm = prof_export_below(g_prof_mod[mod].base, (uint32_t)g_prof_mod[mod].size,
                                                   pc - (uint32_t)g_prof_mod[mod].base);
                if (nm) snprintf(sym, sizeof sym, "%s", nm);
                else snprintf(sym, sizeof sym, "+%x", (unsigned)(blk - g_prof_mod[mod].base));
            } else {
                mod = -1;
                snprintf(sym, sizeof sym, "+%x", blk);
            }
            int k = 0;
            while (k < na && (agg[k].mod != mod || strcmp(agg[k].sym, sym))) k++;
            if (k == na) {
                if (na == (int)(sizeof agg / sizeof *agg)) continue;
                agg[na].mod = mod, snprintf(agg[na].sym, sizeof agg[na].sym, "%s", sym), agg[na].n = 0, na++;
            }
            agg[k].n += cnt;
        }
        free(pcs);
        for (int k = 0; k < na; k++)
            fprintf(f, "@ %s %s %u\n", agg[k].mod >= 0 ? g_prof_mod[agg[k].mod].path : agg[k].mod == -2 ? "albw" : "[anonymous]",
                    agg[k].sym, agg[k].n);
    }
    for (int i = 0; i < g_prof_nmod; i++) FreeLibrary(g_prof_mod[i].mod);
    g_prof_nmod = 0;
    for (int i = 0; i < g_prof_nst; i++)
        fprintf(f, "# thread %lu %s %u %u\n", (unsigned long)g_prof_st[i].tid, g_prof_role_name[g_prof_st[i].role],
                g_prof_st[i].samples, g_prof_st[i].idle);
    fclose(f);
    MoveFileExA(tmp, g_prof_path, MOVEFILE_REPLACE_EXISTING);   /* rename() refuses an existing target on Windows */
}
static DWORD WINAPI prof_main(void *p) {
    (void)p;
    DWORD self = GetCurrentThreadId();
    InterlockedExchange(&g_prof_tid, (LONG)self);
    timeBeginPeriod(1);   /* scoped to the sampler (main() holds its own period for the game) */
    HANDLE tm = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!tm) tm = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);   /* before Windows 10 1803 */
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    LARGE_INTEGER due, now, last_refresh, last_dump;
    prof_refresh(self);
    LONG gen = g_prof_reg_gen;
    QueryPerformanceCounter(&last_refresh);
    last_dump = last_refresh;
    uint32_t dumped_at = g_prof_frames ? __atomic_load_n(g_prof_frames, __ATOMIC_RELAXED) / 600 : 0;
    /* ticks on a fixed schedule (QPC deadlines): the time a tick takes does not stretch the period; a tick that is
       late by more than a period is dropped rather than caught up in a burst */
    LONGLONG period = g_prof_qpf.QuadPart / g_prof_hz, next = last_refresh.QuadPart + period;
    if (period < 1) period = 1;
    while (!g_prof_stop) {
        QueryPerformanceCounter(&now);
        LONGLONG wait = next - now.QuadPart;
        if (wait > 0) {
            due.QuadPart = -(wait * 10000000 / g_prof_qpf.QuadPart + 1);   /* relative, 100 ns units */
            if (!tm || !SetWaitableTimer(tm, &due, 0, NULL, NULL, FALSE) || WaitForSingleObject(tm, 1000) == WAIT_FAILED) Sleep(1);
        }
        next += period;
        if (g_prof_stop) break;
        QueryPerformanceCounter(&now);
        if (next <= now.QuadPart) next = now.QuadPart + period;
        if (gen != g_prof_reg_gen || now.QuadPart - last_refresh.QuadPart >= g_prof_qpf.QuadPart) {   /* thread list: 1 s */
            gen = g_prof_reg_gen;
            prof_refresh(self);
            last_refresh = now;
        }
        prof_tick();
        uint32_t fr = g_prof_frames ? __atomic_load_n(g_prof_frames, __ATOMIC_RELAXED) / 600 : 0;
        if (fr != dumped_at || now.QuadPart - last_dump.QuadPart >= 10 * g_prof_qpf.QuadPart) {
            dumped_at = fr;
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);   /* the dump is not time-critical */
            prof_dump();
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
            QueryPerformanceCounter(&last_dump);
        }
    }
    if (tm) CloseHandle(tm);
    timeEndPeriod(1);
    InterlockedExchange(&g_prof_tid, 0);
    return 0;
}
/* end the sampler and write the final profile; any thread, any number of times (the first runs it, others wait) */
static void prof_stop(void) {
    if (!g_prof_thread) return;
    if (InterlockedExchange(&g_prof_stopping, 1)) {
        if (g_prof_done) WaitForSingleObject(g_prof_done, 2500);
        return;
    }
    InterlockedExchange(&g_prof_stop, 1);
    DWORD w = WaitForSingleObject(g_prof_thread, 2000);
    InterlockedExchange(&g_prof_on, 0);
    if (w == WAIT_OBJECT_0) {
        for (int i = 0; i < g_prof_nt; i++) CloseHandle(g_prof_t[i].h);
        g_prof_nt = 0;
        prof_dump();
        fprintf(stderr, "albw: profile: %u samples (%u in the game's text, %u idle) -> %s\n", g_prof_total,
                g_prof_total - g_prof_outside, g_prof_idle, g_prof_path);
    } else {
        fprintf(stderr, "albw: profile: the sampler did not stop within 2 s; no final dump (the last periodic one stays)\n");
    }
    fflush(stderr);
    if (g_prof_done) SetEvent(g_prof_done);
}
static void prof_stop_atexit(void) { prof_stop(); }
/* ALBW_PROFILE set: start the sampler. In the process that runs the game, after the game program is mapped and
   before its constructors (on the thread that will run main) */
static void prof_start(void) {
    _putenv("ALBW_PROFILE_LOADER=");   /* inherited from a "Reset game" parent: only this process's sampler sets it */
    const char *p = getenv("ALBW_PROFILE");
    if (!p || !*p) return;
    for (int i = 0; i < g_phnum; i++)   /* the game program's text: its largest executable LOAD segment */
        if (g_phdr[i].type == 1 && (g_phdr[i].flags & 1) && g_phdr[i].memsz > g_prof_hi - g_prof_lo) {
            g_prof_lo = g_phdr[i].vaddr;
            g_prof_hi = g_phdr[i].vaddr + g_phdr[i].memsz;
        }
    if (g_prof_hi <= g_prof_lo) { fprintf(stderr, "albw: profile: the game program has no executable segment; not sampling\n"); return; }
    g_prof_hist = calloc(((g_prof_hi - g_prof_lo) >> 4) + 1, sizeof *g_prof_hist);
    if (!g_prof_hist) { fprintf(stderr, "albw: profile: out of memory; not sampling\n"); return; }
    const char *hz = getenv("ALBW_PROFILE_HZ");
    long h = hz ? atol(hz) : 0;
    g_prof_hz = h <= 0 ? 1000u : h < 10 ? 10u : h > 10000 ? 10000u : (unsigned)h;
    const char *th = getenv("ALBW_PROFILE_THREADS");
    g_prof_game_only = th && !_stricmp(th, "game");
    const char *wall = getenv("ALBW_PROFILE_WALL");
    g_prof_wall = wall && *wall == '1';
    uint32_t fa = elf_symbol("albw_prof_frames");
    g_prof_frames = fa ? (volatile uint32_t *)(uintptr_t)fa : NULL;
    if (!GetFullPathNameA(p, sizeof g_prof_path, g_prof_path, NULL)) snprintf(g_prof_path, sizeof g_prof_path, "%s", p);
    QueryPerformanceFrequency(&g_prof_qpf);
    QueryPerformanceCounter(&g_prof_t0);
    InterlockedExchange(&g_prof_on, 1);
    prof_register(PROF_ROLE_MAIN);
    g_prof_done = CreateEventA(NULL, TRUE, FALSE, NULL);
    DWORD ptid = 0;
    g_prof_thread = CreateThread(NULL, 256 << 10, prof_main, NULL, 0, &ptid);
    if (!g_prof_thread) {
        if (g_prof_done) { CloseHandle(g_prof_done); g_prof_done = NULL; }
        InterlockedExchange(&g_prof_on, 0);
        fprintf(stderr, "albw: profile: cannot start the sampler thread (error %lu); not sampling\n", GetLastError());
        return;
    }
    InterlockedExchange(&g_prof_tid, (LONG)ptid);
    atexit(prof_stop_atexit);   /* a CRT exit that bypasses lx_exit */
    _putenv("ALBW_PROFILE_LOADER=1");
    fprintf(stderr, "albw: profile: sampling %s threads at %u Hz (%s), text %#x..%#x%s -> %s\n",
            g_prof_game_only ? "the game's" : "all", g_prof_hz, g_prof_wall ? "wall clock" : "CPU time", g_prof_lo, g_prof_hi,
            g_prof_frames ? "" : " (no albw_prof_frames in the game program: dumps every 10 s)", g_prof_path);
}

/* ------------------------------------------------------------------ 3. canary patch */

static void patch_canary(void) {
    const Ehdr *eh = (const Ehdr *)g_file;
    const Phdr *ph = (const Phdr *)(g_file + eh->phoff);
    static const uint8_t cst[4] = {0x6C, 0x02, 0xFE, 0x7F};   /* 0x7FFE026C: NtMajorVersion, constant */
    unsigned n = 0, stores = 0;
    for (int i = 0; i < eh->phnum; i++) {
        if (ph[i].type != 1 || !(ph[i].flags & 1)) continue;   /* executable LOAD */
        uint8_t *p = (uint8_t *)(uintptr_t)ph[i].vaddr, *e = p + ph[i].filesz - 8;
        for (; p < e; p++) {
            if (p[0] != 0x65) continue;
            if (p[1] == 0xA1 && !memcmp(p + 2, "\x14\0\0\0", 4)) {   /* mov %gs:0x14, %eax */
                p[0] = 0xA1; memcpy(p + 1, cst, 4); p[5] = 0x90; n++; p += 5;
            } else if (p[1] == 0x8B && (p[2] & 0xC7) == 0x05 && !memcmp(p + 3, "\x14\0\0\0", 4)) {   /* mov %gs:0x14, %r32 */
                p[0] = 0x8B; p[1] = p[2]; memcpy(p + 2, cst, 4); p[6] = 0x90; n++; p += 6;
            } else if (p[1] == 0xA3 && !memcmp(p + 2, "\x14\0\0\0", 4)) {   /* mov %eax, %gs:0x14 (canary set) */
                memset(p, 0x90, 6); stores++; p += 5;
            }
        }
    }
    fprintf(stderr, "albw: %u stack-protector reads redirected, %u writes removed\n", n, stores);
}

/* ------------------------------------------------------------------ 4. the Linux C library on Windows */

#define LX_ETIMEDOUT 110
#define LX_EBUSY 16
#define LX_EINVAL 22

/* --- memory (16-byte aligned like glibc on i386: the game's SSE code may rely on it) --- */
static void *lx_malloc(size_t n) { return _aligned_malloc(n ? n : 1, 16); }
static void *lx_calloc(size_t a, size_t b) {
    if (b && a > SIZE_MAX / b) { errno = ENOMEM; return NULL; }   /* a * b would wrap */
    size_t n = a * b;
    void *p = _aligned_malloc(n ? n : 1, 16);
    if (p) memset(p, 0, n);
    return p;
}
static void *lx_realloc(void *p, size_t n) { return _aligned_realloc(p, n ? n : 1, 16); }
static void lx_free(void *p) { _aligned_free(p); }

static void *lx_mmap(void *addr, size_t len, int prot, int flags, int fd, long off) {
    (void)fd; (void)off;
    DWORD pp = (prot & 4) ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
    uintptr_t a = (uintptr_t)addr;
    if (a && (flags & (0x10 | 0x100000)) && in_fixed(a, len)) {   /* MAP_FIXED / _NOREPLACE in our ranges */
        if (prot && !VirtualAlloc(addr, len, MEM_COMMIT, pp)) return (void *)-1;
        return addr;
    }
    void *p = VirtualAlloc(a && (flags & (0x10 | 0x100000)) ? addr : NULL, len, MEM_RESERVE | (prot ? MEM_COMMIT : 0),
                           prot ? pp : PAGE_NOACCESS);
    if (!p) { errno = ENOMEM; return (void *)-1; }
    return p;
}
static int lx_munmap(void *addr, size_t len) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!in_fixed((uintptr_t)addr, len) && VirtualQuery(addr, &mbi, sizeof mbi) && mbi.AllocationBase == addr)
        return VirtualFree(addr, 0, MEM_RELEASE) ? 0 : -1;
    VirtualFree(addr, len, MEM_DECOMMIT);
    return 0;
}
static int lx_mprotect(void *addr, size_t len, int prot) {
    if (!prot) { VirtualFree(addr, len, MEM_DECOMMIT); return 0; }
    return VirtualAlloc(addr, len, MEM_COMMIT, (prot & 4) ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE) ? 0 : -1;
}
static int lx_madvise(void *addr, size_t len, int advice) {
    if (advice == 4) {   /* MADV_DONTNEED: the pages read back as zero */
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(addr, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT) {
            VirtualFree(addr, len, MEM_DECOMMIT);
            VirtualAlloc(addr, len, MEM_COMMIT, PAGE_READWRITE);
        }
    }
    return 0;
}

/* --- strings / ctype --- */
static void *lx_memmem(const void *h, size_t hn, const void *n, size_t nn) {
    if (!nn) return (void *)h;
    for (const uint8_t *p = h, *e = (const uint8_t *)h + hn; p + nn <= e; p++)
        if (*p == *(const uint8_t *)n && !memcmp(p, n, nn)) return (void *)p;
    return NULL;
}
static char *lx_strtok_r(char *s, const char *d, char **save) {
    if (!s) s = *save;
    s += strspn(s, d);
    if (!*s) { *save = s; return NULL; }
    char *e = s + strcspn(s, d);
    if (*e) *e++ = 0;
    *save = e;
    return s;
}
static int32_t g_tolower_tab[384];
static const int32_t *g_tolower_ptr = g_tolower_tab + 128;
static const int32_t **lx_ctype_tolower_loc(void) { return &g_tolower_ptr; }
static int *lx_errno_location(void) { return _errno(); }
static unsigned g_rand = 1;
static int lx_rand(void) { g_rand = g_rand * 1103515245u + 12345u; return (int)((g_rand >> 1) & 0x7FFFFFFF); }

/* --- stdio --- */
static FILE *lx_stderr_value;   /* the ELF's `stderr` (a copy relocation) is set to this */
static FILE *lx_fopen(const char *path, const char *mode) {
    if (!strcmp(path, "/proc/self/exe")) path = g_elf_path;   /* the game reads its own symbols (save states) */
    char m[16];
    snprintf(m, sizeof m, "%s%s", mode, strchr(mode, 'b') ? "" : "b");
    return fopen(path, m);
}
static FILE *lx_fdopen(int fd, const char *mode) {
    char m[16];
    snprintf(m, sizeof m, "%s%s", mode, strchr(mode, 'b') ? "" : "b");
    return _fdopen(fd, m);
}
static int lx_setenv(const char *name, const char *value, int overwrite) {
    if (!overwrite && getenv(name)) return 0;
    return _putenv_s(name, value);
}
static FILE *lx_fmemopen(void *buf, size_t size, const char *mode) {
    (void)mode;
    char tmp[MAX_PATH], name[MAX_PATH];
    GetTempPathA(sizeof tmp, tmp);
    GetTempFileNameA(tmp, "alb", 0, name);
    FILE *f = fopen(name, "w+bD");   /* D: deleted when closed */
    if (!f) return NULL;
    fwrite(buf, 1, size, f);
    rewind(f);
    return f;
}
static DWORD g_qsort_tls = TLS_OUT_OF_INDEXES;
static int qsort_cmp(const void *a, const void *b) { return (int)call_elf2(TlsGetValue(g_qsort_tls), (uintptr_t)a, (uintptr_t)b); }
static void lx_qsort(void *base, size_t n, size_t sz, void *cmp) {
    void *old = TlsGetValue(g_qsort_tls);
    TlsSetValue(g_qsort_tls, cmp);
    qsort(base, n, sz, qsort_cmp);
    TlsSetValue(g_qsort_tls, old);
}

/* --- files (Linux flag values) --- */
static int lx_open(const char *path, int flags, ...) {
    if (!strcmp(path, "/proc/self/exe")) path = g_elf_path;
    int f = _O_BINARY | ((flags & 3) == 1 ? _O_WRONLY : (flags & 3) == 2 ? _O_RDWR : _O_RDONLY);
    if (flags & 0x40) f |= _O_CREAT;
    if (flags & 0x80) f |= _O_EXCL;
    if (flags & 0x200) f |= _O_TRUNC;
    if (flags & 0x400) f |= _O_APPEND;
    return _open(path, f, _S_IREAD | _S_IWRITE);
}
static int lx_close(int fd) { return _close(fd); }
static int lx_read(int fd, void *b, size_t n) { return _read(fd, b, n > 0x7fffffffu ? 0x7fffffffu : (unsigned)n); }
static int lx_write(int fd, const void *b, size_t n) { return _write(fd, b, (unsigned)n); }
/* pread / pwrite take the offset with the call: several game threads read the same ROM descriptor at once. Seeking
   and then reading moved the shared file position under each other's feet, so one thread could get another's data
   (a load that failed on some PCs only). An OVERLAPPED offset on a synchronous handle is one operation. */
static int lx_pread(int fd, void *b, size_t n, long off) {
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) { errno = EBADF; return -1; }
    OVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    ov.Offset = (DWORD)off;
    DWORD got = 0;
    if (!ReadFile(h, b, (DWORD)n, &got, &ov)) {
        if (GetLastError() == ERROR_HANDLE_EOF) return 0;
        errno = EIO;
        return -1;
    }
    return (int)got;
}
static int lx_pwrite(int fd, const void *b, size_t n, long off) {
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) { errno = EBADF; return -1; }
    OVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    ov.Offset = (DWORD)off;
    DWORD put = 0;
    if (!WriteFile(h, b, (DWORD)n, &put, &ov)) { errno = EIO; return -1; }
    return (int)put;
}
/* Linux F_DUPFD (0) / F_DUPFD_CLOEXEC (1030): the lowest free descriptor >= the third argument. _dup returns the
   lowest free one, so dup until it clears min_fd, holding the lower ones open meanwhile (bounded at 64, then
   EMFILE), and release them after. CLOEXEC maps to a non-inheritable handle. (MSVCRT's EINVAL / EMFILE match
   Linux's, and __errno_location hands the guest this same errno.) */
#define LX_FCNTL_DUP_TRIES 64
static int lx_fcntl(int fd, int cmd, ...) {
    if (cmd != 0 && cmd != 1030) return 0;
    va_list ap;
    va_start(ap, cmd);
    int min_fd = va_arg(ap, int);
    va_end(ap);
    if (min_fd < 0) { errno = EINVAL; return -1; }
    int held[LX_FCNTL_DUP_TRIES];
    int n_held = 0;
    int nfd = _dup(fd);
    while (nfd >= 0 && nfd < min_fd) {
        if (n_held == LX_FCNTL_DUP_TRIES) {
            _close(nfd);
            nfd = -1;
            errno = EMFILE;
            break;
        }
        held[n_held++] = nfd;
        nfd = _dup(fd);
    }
    int saved_errno = errno;
    while (n_held > 0) _close(held[--n_held]);
    errno = saved_errno;
    if (cmd == 1030 && nfd >= 0) {
        HANDLE h = (HANDLE)_get_osfhandle(nfd);
        if (h != INVALID_HANDLE_VALUE) SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);
    }
    return nfd;
}
static int lx_fdatasync(int fd) { return _commit(fd); }
static int lx_fsync(int fd) { return _commit(fd); }
static int lx_fileno(FILE *f) { return _fileno(f); }
static int lx_ftruncate(int fd, long len) { return _chsize(fd, len); }
static void fill_stat(uint8_t *st, const struct _stat64 *w) {
    memset(st, 0, 88);
    uint32_t mode = (w->st_mode & _S_IFDIR) ? 0040755 : 0100644;
    memcpy(st + 16, &mode, 4);
    uint32_t nl = 1; memcpy(st + 20, &nl, 4);
    int32_t size = (int32_t)w->st_size; memcpy(st + 44, &size, 4);
    int32_t t = (int32_t)w->st_mtime; memcpy(st + 64, &t, 4); memcpy(st + 56, &t, 4); memcpy(st + 72, &t, 4);
}
static int lx_stat(const char *path, void *st) {
    struct _stat64 w;
    if (_stat64(path, &w)) return -1;
    fill_stat(st, &w);
    return 0;
}
static int lx_fstat(int fd, void *st) {
    struct _stat64 w;
    if (_fstat64(fd, &w)) return -1;
    fill_stat(st, &w);
    return 0;
}
static int lx_access(const char *path, int mode) { return _access(path, mode & 6); }
static int lx_mkdir(const char *path, int mode) {
    (void)mode;
    if (!_mkdir(path)) return 0;
    if (errno != EEXIST) {
        /* The game creates its folders one level at a time and accepts "exists". A drive ("D:", its
         * current folder) or a drive root answers "access denied" instead: started from a prompt at a
         * root, the save folder could not be created (GitHub issue 6). */
        DWORD a = GetFileAttributesA(path);
        errno = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) ? EEXIST : EACCES;
    }
    return -1;
}
static int lx_rename(const char *a, const char *b) {
    /* WRITE_THROUGH: the move is on disk when it returns (layout / input / save-state writes are
     * fsync + rename) */
    if (MoveFileExA(a, b, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH)) return 0;
    errno = EACCES;
    return -1;
}
static int lx_readlink(const char *path, char *buf, size_t n) {
    if (strcmp(path, "/proc/self/exe")) { errno = EINVAL; return -1; }
    size_t l = strlen(g_elf_path);
    if (l > n) l = n;
    memcpy(buf, g_elf_path, l);
    return (int)l;
}
/* nftw(dir, cb, fds, flags): depth-first walk (the game only deletes directory trees with it) */
static int nftw_walk(const char *path, void *cb, int level) {
    char pat[MAX_PATH * 2];
    snprintf(pat, sizeof pat, "%s/*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            char sub[MAX_PATH * 2];
            snprintf(sub, sizeof sub, "%s/%s", path, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (nftw_walk(sub, cb, level + 1)) { FindClose(h); return -1; }
            } else {
                uint8_t st[88] = {0};
                int32_t ftw[2] = {(int32_t)(strlen(sub) - strlen(fd.cFileName)), level + 1};
                uintptr_t a[4] = {(uintptr_t)sub, (uintptr_t)st, 0 /* FTW_F */, (uintptr_t)ftw};
                if (call_elf(cb, 4, a)) { FindClose(h); return -1; }
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    uint8_t st[88] = {0};
    const char *base = strrchr(path, '/');
    int32_t ftw[2] = {base ? (int32_t)(base + 1 - path) : 0, level};
    uintptr_t a[4] = {(uintptr_t)path, (uintptr_t)st, 5 /* FTW_DP */, (uintptr_t)ftw};
    return call_elf(cb, 4, a) ? -1 : 0;
}
static int lx_nftw(const char *dir, void *cb, int fds, int flags) { (void)fds; (void)flags; return nftw_walk(dir, cb, 0); }

/* --- time (32-bit time_t, Linux timespec {int32 sec, int32 nsec}) --- */
typedef struct { int32_t sec, nsec; } LxTs;
static LARGE_INTEGER g_qpf;
static void now_ts(int clk, LxTs *ts) {
    if (clk == 0) {   /* CLOCK_REALTIME */
        FILETIME ft;
        GetSystemTimePreciseAsFileTime(&ft);
        uint64_t t = ((uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime) - 116444736000000000ull;
        ts->sec = (int32_t)(t / 10000000);
        ts->nsec = (int32_t)(t % 10000000 * 100);
    } else {
        LARGE_INTEGER c;
        QueryPerformanceCounter(&c);
        ts->sec = (int32_t)(c.QuadPart / g_qpf.QuadPart);
        ts->nsec = (int32_t)((c.QuadPart % g_qpf.QuadPart) * 1000000000ll / g_qpf.QuadPart);
    }
}
static int lx_clock_gettime(int clk, LxTs *ts) { now_ts(clk, ts); return 0; }
/* A game thread (lx_pthread_create). sleep_timer is that thread's waitable timer for sleep_ns, created on its first
   sleep and closed by thread_on_exit on the thread itself, so a game that starts and ends threads does not leak one
   timer handle per thread. */
typedef struct {
    void *fn, *arg; uint8_t *stack; size_t size; uintptr_t ret; HANDLE h; DWORD id; int detached, done;
    HANDLE sleep_timer;
} LxThread;
static __thread LxThread *g_cur_thread;   /* set by thread_main; NULL on the main thread and other host threads */
/* The main thread (and any host thread that is not a game thread) keeps a thread-local timer: it is never shared
   between threads, since one thread's SetWaitableTimer would re-arm another's wait. It lives as long as the thread,
   which for the main thread is the process. */
static __thread HANDLE g_main_sleep_timer;
static void sleep_ns(int64_t ns) {
    if (ns <= 0) return;
    HANDLE *ptimer = g_cur_thread ? &g_cur_thread->sleep_timer : &g_main_sleep_timer;
    if (!*ptimer) *ptimer = CreateWaitableTimerExW(NULL, NULL, 2 /* HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
    if (!*ptimer) *ptimer = CreateWaitableTimerW(NULL, TRUE, NULL);
    HANDLE timer = *ptimer;
    LARGE_INTEGER due;
    due.QuadPart = -(ns / 100);
    if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, INFINITE);
    else Sleep((DWORD)(ns / 1000000));
}
static int lx_nanosleep(const LxTs *req, LxTs *rem) {
    sleep_ns((int64_t)req->sec * 1000000000ll + req->nsec);
    if (rem) rem->sec = rem->nsec = 0;
    return 0;
}
static int lx_clock_nanosleep(int clk, int flags, const LxTs *req, LxTs *rem) {
    int64_t ns = (int64_t)req->sec * 1000000000ll + req->nsec;
    if (flags & 1) { LxTs n; now_ts(clk, &n); ns -= (int64_t)n.sec * 1000000000ll + n.nsec; }
    sleep_ns(ns);
    if (rem) rem->sec = rem->nsec = 0;
    return 0;
}
static int32_t lx_time(int32_t *t) { int32_t v = (int32_t)_time64(NULL); if (t) *t = v; return v; }
static void *lx_localtime_r(const int32_t *t, void *out) {
    __time64_t v = *t;
    struct tm tm;
    if (_localtime64_s(&tm, &v)) return NULL;
    memset(out, 0, 44);
    memcpy(out, &tm, 36);   /* the nine ints; tm_gmtoff / tm_zone stay 0 */
    return out;
}
static size_t lx_strftime(char *s, size_t n, const char *fmt, const void *tm) {
    struct tm w;
    memcpy(&w, tm, 36);
    return strftime(s, n, fmt, &w);
}

/* --- process --- */
typedef struct { void *fn, *arg; } AtExit;
static AtExit g_atexit[256];
static int g_natexit;
static int lx_cxa_atexit(void *fn, void *arg, void *dso) {
    (void)dso;
    if (g_natexit < 256) g_atexit[g_natexit++] = (AtExit){fn, arg};
    return 0;
}
static void run_atexit(void) {
    while (g_natexit > 0) { g_natexit--; call_elf1(g_atexit[g_natexit].fn, (uintptr_t)g_atexit[g_natexit].arg); }
}
static void log_caller(const char *what, int code, void *caller) {
    char w[300];
    where_is((uint32_t)(uintptr_t)caller, w, sizeof w);
    fprintf(stderr, "albw: %s(%d) called from %s (thread %lu)\n", what, code, w, GetCurrentThreadId());
    fflush(stderr);
}
static void lx_exit(int code) { log_caller("exit", code, __builtin_return_address(0)); run_atexit(); prof_stop(); fflush(NULL); if (code) show_log_tail(code); exit(code); }
static void lx__exit(int code) { log_caller("_exit", code, __builtin_return_address(0)); prof_stop(); fflush(NULL); _exit(code); }
static long lx_sysconf(int name) {
    if (name == 84 || name == 83) { SYSTEM_INFO si; GetSystemInfo(&si); return (long)si.dwNumberOfProcessors; }
    if (name == 30) return 4096;
    return -1;
}
static int lx_getpid(void) { return (int)GetCurrentProcessId(); }
/* system(): the game no longer calls it (the screenshot folder is made with mkdir, platform.c plat_mkdirs;
   run_host_tests.sh rejects system() in native/). Kept for `mkdir -p '<dir>'` from older builds' code. */
static int lx_system(const char *cmd) {
    if (cmd && !strncmp(cmd, "mkdir -p '", 10)) {
        char d[MAX_PATH * 2];
        snprintf(d, sizeof d, "%s", cmd + 10);
        char *q = strrchr(d, '\'');
        if (q) *q = 0;
        for (char *p = d + 1; *p; p++)
            if (*p == '/' || *p == '\\') { char c = *p; *p = 0; _mkdir(d); *p = c; }
        _mkdir(d);
        return 0;
    }
    return -1;
}
/* execv("/proc/self/exe", argv): "Reset game" restarts the process */
static int lx_execv(const char *path, char *const argv[]) {
    (void)path; (void)argv;
    STARTUPINFOA si = {sizeof si};
    PROCESS_INFORMATION pi;
    char exe[MAX_PATH];
    GetModuleFileNameA(NULL, exe, sizeof exe);
    if (!CreateProcessA(exe, GetCommandLineA(), NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return -1;
    prof_stop();   /* the new process's sampler (if any) first writes 600 frames / 10 s later */
    ExitProcess(0);
}
static int lx_zero(void) { return 0; }
static int lx_minus1(void) { return -1; }
static void lx_abort(void) { log_caller("abort", 0, __builtin_return_address(0)); prof_stop(); fflush(NULL); abort(); }
static void lx_stack_chk_fail(void) { log_caller("__stack_chk_fail", 0, __builtin_return_address(0)); prof_stop(); fflush(NULL); abort(); }
static int lx_raise(int sig) { if (sig == 6) lx_abort(); return 0; }

/* --- threads (glibc object sizes: mutex 24, cond 48, attr 36) --- */
/* mutex: state word at +0 (0 free, 1 locked, 2 locked with waiters), owner thread id +4, recursion
   count +8, kind +12 (glibc's kind field: PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP sets it to 1).
   Not an SRWLOCK: releasing an SRW lock that is not held corrupts it on real Windows (Wine is
   lenient), and the game does that: a hung lock with no owner (issue 7). This word-based lock
   (WaitOnAddress) treats a stray unlock like glibc does, and the first one is logged. */
typedef struct { volatile LONG state; volatile DWORD owner; int count, kind; int pad[2]; } LxMutex;
/* cond: sequence number at +0, clock +4 */
typedef struct { volatile LONG seq; int clock; int pad[10]; } LxCond;
typedef struct { int detach; void *stack; size_t stacksize; int pad[6]; } LxAttr;
static int lx_mutex_init(LxMutex *m, const int *attr) { memset(m, 0, sizeof *m); m->kind = attr ? *attr : 0; return 0; }
static void mutex_acquire(LxMutex *m) {
    LONG c = InterlockedCompareExchange(&m->state, 1, 0);
    if (c == 0) return;
    do {
        if (c == 2 || InterlockedCompareExchange(&m->state, 2, 1) != 0) {
            LONG two = 2;
            WaitOnAddress(&m->state, &two, sizeof two, INFINITE);
        }
        c = InterlockedCompareExchange(&m->state, 2, 0);
    } while (c != 0);
}
static int mutex_release(LxMutex *m) {   /* 0: it was not locked */
    LONG old = InterlockedExchange(&m->state, 0);
    if (old == 2) WakeByAddressSingle((PVOID)&m->state);
    return old != 0;
}
static void stray_unlock(LxMutex *m, void *caller, const char *why) {
    static volatile LONG n;
    if (InterlockedIncrement(&n) > 5) return;
    char w[300];
    where_is((uint32_t)(uintptr_t)caller, w, sizeof w);
    fprintf(stderr, "albw: warning: pthread_mutex_unlock of a mutex %s: mutex %p kind %d owner %lu, called from %s\n",
            why, (void *)m, m->kind, (unsigned long)m->owner, w);
}
static int lx_mutex_lock(LxMutex *m) {
    DWORD me = GetCurrentThreadId();
    if (m->kind == 1 && m->owner == me) { m->count++; return 0; }
    mutex_acquire(m);
    m->owner = me;
    m->count = 1;
    return 0;
}
static int lx_mutex_unlock(LxMutex *m) {
    if (m->kind == 1) {
        if (m->owner != GetCurrentThreadId() || m->count <= 0) { stray_unlock(m, __builtin_return_address(0), "this thread does not hold"); return 1; /* EPERM */ }
        if (--m->count > 0) return 0;
    }
    m->owner = 0;
    m->count = 0;
    if (!mutex_release(m)) stray_unlock(m, __builtin_return_address(0), "that is not locked");
    return 0;
}
static int lx_mutex_trylock(LxMutex *m) {
    DWORD me = GetCurrentThreadId();
    if (m->kind == 1 && m->owner == me) { m->count++; return 0; }
    if (InterlockedCompareExchange(&m->state, 1, 0) != 0) return LX_EBUSY;
    m->owner = me;
    m->count = 1;
    return 0;
}
static int lx_mutexattr_init(int *a) { *a = 0; return 0; }
static int lx_mutexattr_settype(int *a, int t) { *a = t; return 0; }
static int lx_cond_init(LxCond *c, const int *attr) { memset(c, 0, sizeof *c); c->clock = attr ? *attr : 0; return 0; }
static int lx_condattr_init(int *a) { *a = 0; return 0; }
static int lx_condattr_setclock(int *a, int clk) { *a = clk; return 0; }
static int cond_wait_ms(LxCond *c, LxMutex *m, DWORD ms) {
    LONG seq = c->seq;   /* read before the mutex is released: a signal after this cannot be lost */
    int count = m->count;
    m->owner = 0;
    m->count = 0;
    mutex_release(m);
    BOOL ok = WaitOnAddress(&c->seq, &seq, sizeof seq, ms);
    int timed_out = !ok && GetLastError() == ERROR_TIMEOUT;
    mutex_acquire(m);
    m->owner = GetCurrentThreadId();
    m->count = count;
    return timed_out ? LX_ETIMEDOUT : 0;
}
static int lx_cond_wait(LxCond *c, LxMutex *m) { return cond_wait_ms(c, m, INFINITE); }
static int lx_cond_timedwait(LxCond *c, LxMutex *m, const LxTs *abs) {
    LxTs n;
    now_ts(c->clock, &n);
    /* rounded up: a deadline less than 1 ms away truncated to a 0 ms wait, which returns at once, and the caller's
       wait loop spun on the CPU until the deadline passed. A deadline already passed: no wait (ETIMEDOUT). */
    int64_t ns = ((int64_t)abs->sec - n.sec) * 1000000000ll + ((int64_t)abs->nsec - n.nsec);
    if (ns <= 0) return cond_wait_ms(c, m, 0);
    int64_t ms = (ns + 999999) / 1000000;
    return cond_wait_ms(c, m, ms >= (int64_t)INFINITE ? INFINITE - 1 : (DWORD)ms);
}
static int lx_cond_signal(LxCond *c) { InterlockedIncrement(&c->seq); WakeByAddressSingle((PVOID)&c->seq); return 0; }
static int lx_cond_broadcast(LxCond *c) { InterlockedIncrement(&c->seq); WakeByAddressAll((PVOID)&c->seq); return 0; }
static int lx_attr_init(LxAttr *a) { memset(a, 0, sizeof *a); return 0; }
static int lx_attr_setdetachstate(LxAttr *a, int d) { a->detach = d; return 0; }
static int lx_attr_setstacksize(LxAttr *a, size_t n) { a->stacksize = n; return 0; }
static int lx_attr_setstack(LxAttr *a, void *s, size_t n) { a->stack = s; a->stacksize = n; return 0; }

/* run fn(arg) on another stack: the thread's stack limits in its TEB follow (stack probes and
   exception dispatch check them). The SEH chain must stay valid: Windows 10 checks it when an
   exception is dispatched (SEHOP: all records inside the stack, the last one is ntdll's final
   handler record) and kills the process silently otherwise (FAST_FAIL_INVALID_EXCEPTION_CHAIN,
   issue 7: a C++ exception inside Mesa / WASAPI while the game ran on its own stack; Wine does not
   check). So the chain here is a copy of the thread's original last record at the top of the new
   stack, not "end of chain". */
typedef struct SehRec { struct SehRec *next; void *handler; } SehRec;
static uintptr_t run_on_stack(void *fn, void *arg, uint8_t *lo, uint8_t *hi) {
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    void *old_base = tib->StackBase, *old_limit = tib->StackLimit, *old_seh = tib->ExceptionList;
    void *final = NULL;
    for (SehRec *c = (SehRec *)old_seh, *prev = NULL; c && c != (SehRec *)-1 && c != prev; prev = c, c = c->next)
        if (c->next == (SehRec *)-1) { final = c->handler; break; }
    SehRec *rec = (SehRec *)(((uintptr_t)hi - 32) & ~(uintptr_t)15);
    rec->next = (SehRec *)-1;
    rec->handler = final;
    tib->StackBase = hi;
    tib->StackLimit = lo;
    tib->ExceptionList = final ? (void *)rec : (void *)-1;
    uintptr_t r = stack_call(fn, arg, final ? (uint8_t *)rec : hi);
    tib->StackBase = old_base;
    tib->StackLimit = old_limit;
    tib->ExceptionList = old_seh;
    return r;
}

static LxThread *g_threads[512];
static SRWLOCK g_threads_lock = SRWLOCK_INIT;
static LxThread *thread_find(DWORD id) {
    LxThread *t = NULL;
    AcquireSRWLockShared(&g_threads_lock);
    for (int i = 0; i < 512; i++) if (g_threads[i] && g_threads[i]->id == id) { t = g_threads[i]; break; }
    ReleaseSRWLockShared(&g_threads_lock);
    return t;
}
static int thread_reclaim(LxThread *t, uintptr_t *ret_out) {
    int found = 0;
    AcquireSRWLockExclusive(&g_threads_lock);
    for (int i = 0; i < 512; i++) {
        if (g_threads[i] == t) { g_threads[i] = NULL; found = 1; break; }
    }
    ReleaseSRWLockExclusive(&g_threads_lock);
    if (!found) return 0;
    if (ret_out) *ret_out = t->ret;
    HANDLE h = t->h;
    free(t);
    if (h) CloseHandle(h);
    return 1;
}
static void thread_on_exit(LxThread *t) {
    if (!t) return;
    /* runs on the exiting thread (normal return and lx_pthread_exit): close its sleep timer before t is marked done,
       since a joiner or detach may free t as soon as done is set */
    HANDLE st = t->sleep_timer;
    t->sleep_timer = NULL;
    if (st) CloseHandle(st);
    if (g_cur_thread == t) g_cur_thread = NULL;
    int detach_reap = 0;
    AcquireSRWLockExclusive(&g_threads_lock);
    t->done = 1;
    if (t->detached) {
        for (int i = 0; i < 512; i++) {
            if (g_threads[i] == t) { g_threads[i] = NULL; detach_reap = 1; break; }
        }
    }
    ReleaseSRWLockExclusive(&g_threads_lock);
    if (detach_reap) {
        HANDLE h = t->h;
        free(t);
        if (h) CloseHandle(h);
    }
}
static DWORD WINAPI thread_main(void *p) {
    LxThread *t = p;
    g_cur_thread = t;
    prof_register(PROF_ROLE_PTHREAD);
    if (t->stack) t->ret = run_on_stack(t->fn, t->arg, t->stack, t->stack + t->size);
    else t->ret = call_elf1(t->fn, (uintptr_t)t->arg);
    prof_unregister(GetCurrentThreadId());
    thread_on_exit(t);
    return 0;
}
static int lx_pthread_create(uint32_t *out, const LxAttr *attr, void *fn, void *arg) {
    LxThread *t = calloc(1, sizeof *t);
    if (!t) return 11;
    t->fn = fn;
    t->arg = arg;
    if (attr) { t->stack = attr->stack; t->size = attr->stacksize; t->detached = attr->detach; }
    /* own stack given: a small host stack is enough (the thread switches); else the size asked */
    SIZE_T host = t->stack ? 256 << 10 : (attr && attr->stacksize ? attr->stacksize : 8 << 20);
    t->h = CreateThread(NULL, host, thread_main, t, CREATE_SUSPENDED | STACK_SIZE_PARAM_IS_A_RESERVATION, &t->id);
    if (!t->h) { free(t); return 11; }
    int slot = -1;
    AcquireSRWLockExclusive(&g_threads_lock);
    for (int i = 0; i < 512; i++) if (!g_threads[i]) { g_threads[i] = t; slot = i; break; }
    ReleaseSRWLockExclusive(&g_threads_lock);
    if (slot < 0) {
        TerminateThread(t->h, 0);
        CloseHandle(t->h);
        free(t);
        return 11;
    }
    *out = t->id;
    ResumeThread(t->h);
    return 0;
}
static int lx_pthread_join(uint32_t id, void **ret) {
    LxThread *t = thread_find(id);
    if (!t) return 3;
    WaitForSingleObject(t->h, INFINITE);
    uintptr_t r = 0;
    if (!thread_reclaim(t, &r)) return 3;
    if (ret) *ret = (void *)r;
    return 0;
}
static int lx_pthread_tryjoin_np(uint32_t id, void **ret) {
    LxThread *t = thread_find(id);
    if (!t) return 3;
    if (WaitForSingleObject(t->h, 0) != WAIT_OBJECT_0) return LX_EBUSY;
    uintptr_t r = 0;
    if (!thread_reclaim(t, &r)) return 3;
    if (ret) *ret = (void *)r;
    return 0;
}
static int lx_pthread_detach(uint32_t id) {
    LxThread *t = NULL;
    int reap_now = 0;
    AcquireSRWLockExclusive(&g_threads_lock);
    for (int i = 0; i < 512; i++) {
        if (g_threads[i] && g_threads[i]->id == id) {
            t = g_threads[i];
            t->detached = 1;
            if (t->done) { g_threads[i] = NULL; reap_now = 1; }
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_threads_lock);
    if (!t) return 3;
    if (reap_now) {
        HANDLE h = t->h;
        free(t);
        if (h) CloseHandle(h);
    }
    return 0;
}
static uint32_t lx_pthread_self(void) { return GetCurrentThreadId(); }
static void lx_pthread_exit(void *r) {
    prof_unregister(GetCurrentThreadId());
    LxThread *t = thread_find(GetCurrentThreadId());
    if (t) {
        t->ret = (uintptr_t)r;
        thread_on_exit(t);
    }
    ExitThread(0);
}
/* Key destructors: glibc runs them when a thread ends; the game relies on that (its thread key's destructor gives the
   thread's scheduler core back and wakes joiners). Without them a finished game thread kept the application core for
   ever and every other game thread waited for it (the freeze after the file select, issues 7, 10, 12, 13). A fiber-local
   storage callback gets only the value, so each key gets its own small stub. */
#define LX_MAX_DTORS 24
static void *g_key_dtor[LX_MAX_DTORS];
static void key_dtor_stub(int i, PVOID v) { if (v && g_key_dtor[i]) call_elf1(g_key_dtor[i], (uintptr_t)v); }
#define KD(n) static void WINAPI key_dtor_##n(PVOID v) { key_dtor_stub(n, v); }
KD(0) KD(1) KD(2) KD(3) KD(4) KD(5) KD(6) KD(7) KD(8) KD(9) KD(10) KD(11) KD(12) KD(13) KD(14) KD(15) KD(16) KD(17) KD(18) KD(19) KD(20) KD(21) KD(22) KD(23)
#define KDP(n) key_dtor_##n
static PFLS_CALLBACK_FUNCTION const g_key_stubs[LX_MAX_DTORS] = {KDP(0), KDP(1), KDP(2), KDP(3), KDP(4), KDP(5), KDP(6), KDP(7), KDP(8), KDP(9), KDP(10), KDP(11), KDP(12), KDP(13), KDP(14), KDP(15), KDP(16), KDP(17), KDP(18), KDP(19), KDP(20), KDP(21), KDP(22), KDP(23)};
static volatile LONG g_key_n;
static int lx_key_create(uint32_t *k, void *dtor) {
    PFLS_CALLBACK_FUNCTION cb = NULL;
    /* only the game's own thread-end destructor (os.c thread_finished): the C runtime's (emutls) never ran here and
       running them now would free thread-local data the game still uses while it exits */
    static uint32_t only;
    if (!only) only = elf_symbol("thread_finished");
    if (dtor && (uint32_t)(uintptr_t)dtor == only) {
        LONG i = InterlockedIncrement(&g_key_n) - 1;
        if (i < LX_MAX_DTORS) { g_key_dtor[i] = dtor; cb = g_key_stubs[i]; }
        else fprintf(stderr, "albw: warning: more than %d pthread keys with destructors; the destructor of this one will not run\n", LX_MAX_DTORS);
    }
    *k = FlsAlloc(cb);
    return *k == FLS_OUT_OF_INDEXES ? 11 : 0;
}
static void *lx_getspecific(uint32_t k) { return FlsGetValue(k); }
static int lx_setspecific(uint32_t k, const void *v) { return FlsSetValue(k, (void *)v) ? 0 : LX_EINVAL; }
static int lx_once(volatile LONG *o, void *fn) {
    if (InterlockedCompareExchange(o, 0, 0) == 2) return 0;
    if (InterlockedCompareExchange(o, 1, 0) == 0) {
        call_elf(fn, 0, NULL);
        InterlockedExchange(o, 2);
        WakeByAddressAll((PVOID)o);
        return 0;
    }
    for (;;) {
        LONG state = InterlockedCompareExchange(o, 0, 0);
        if (state == 2) return 0;
        WaitOnAddress((volatile void *)o, &state, sizeof state, INFINITE);
    }
}
static int lx_sched_yield(void) { SwitchToThread(); return 0; }

/* --- getcontext / makecontext / swapcontext: only runtime/lowmem.c's "run fn on this fixed
   stack and come back" (glibc ucontext_t: uc_link +4, uc_stack {ss_sp +8, ss_size +16}; the
   function pointer is kept in the mcontext area, +20) --- */
static int lx_makecontext(uint8_t *uc, void *fn, int argc) { (void)argc; memcpy(uc + 20, &fn, 4); return 0; }
static int lx_swapcontext(uint8_t *oucp, uint8_t *ucp) {
    (void)oucp;
    void *fn, *sp;
    uint32_t size;
    memcpy(&fn, ucp + 20, 4);
    memcpy(&sp, ucp + 8, 4);
    memcpy(&size, ucp + 16, 4);
    run_on_stack(fn, NULL, sp, (uint8_t *)sp + size);
    return 0;
}

/* --- zlib (static) --- */
static int lx_compress2(void *d, unsigned long *dn, const void *s, unsigned long sn, int lvl) { return compress2(d, dn, s, sn, lvl); }
static unsigned long lx_compressBound(unsigned long n) { return compressBound(n); }
static int lx_uncompress(void *d, unsigned long *dn, const void *s, unsigned long sn) { return uncompress(d, dn, s, sn); }

/* ------------------------------------------------------------------ SDL3 + OpenGL */

static HMODULE g_sdl;
static void *(*real_GL_GetProcAddress)(const char *);
static void *(*real_OpenAudioDeviceStream)(uint32_t, const void *, void *, void *);
static DWORD g_gl_tls_ret, g_gl_tls_esp;   /* TEB TlsSlots indexes for the GL thunks: return address, stack pointer */

/* cdecl -> stdcall: pop the caller's return address into a TLS slot, remember esp, call the GL
   function (it pops its own arguments), put esp back for the cdecl caller, return */
static void *make_gl_thunk(void *target) {   /* called with g_thunk_lock held */
    static uint8_t *page;
    static size_t used;
    if (!page || used + 48 > 65536) {
        uint8_t *np = VirtualAlloc(NULL, 65536, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (!np) return NULL;
        page = np;
        used = 0;
    }
    uint8_t *c = page + used, *p = c;
    uint32_t slot_ret = 0xE10 + 4 * g_gl_tls_ret, slot_esp = 0xE10 + 4 * g_gl_tls_esp;
    *p++ = 0x64; *p++ = 0x8F; *p++ = 0x05; memcpy(p, &slot_ret, 4); p += 4;   /* pop fs:[ret] */
    *p++ = 0x64; *p++ = 0x89; *p++ = 0x25; memcpy(p, &slot_esp, 4); p += 4;   /* mov fs:[esp_slot], esp */
    *p++ = 0xB8; memcpy(p, &target, 4); p += 4;                               /* mov eax, target */
    *p++ = 0xFF; *p++ = 0xD0;                                                 /* call eax */
    *p++ = 0x64; *p++ = 0x8B; *p++ = 0x25; memcpy(p, &slot_esp, 4); p += 4;   /* mov esp, fs:[esp_slot] */
    *p++ = 0x64; *p++ = 0xFF; *p++ = 0x35; memcpy(p, &slot_ret, 4); p += 4;   /* push fs:[ret] */
    *p++ = 0xC3;                                                              /* ret */
    used += 48;
    return c;
}
/* One thunk per GL entry point: the game asks for the same names again (each context, each renderer reset), and a
   new 48-byte executable thunk per call grew without bound. Keyed by the address the driver returned, not the
   name: a thunk is fully defined by its target, and WGL may hand out different addresses for one name in another
   context, which then gets its own thunk. Open addressing; a full table only stops caching. */
#define GL_THUNK_CACHE 4096   /* power of two; a GL driver exposes a few thousand entry points at most */
static SRWLOCK g_thunk_lock = SRWLOCK_INIT;
static struct { void *target, *thunk; } g_thunk_cache[GL_THUNK_CACHE];
static void *gl_thunk(void *target) {
    AcquireSRWLockExclusive(&g_thunk_lock);
    uint32_t i = (((uint32_t)(uintptr_t)target * 2654435761u) >> 20) & (GL_THUNK_CACHE - 1), probe = 0;
    for (; probe < GL_THUNK_CACHE && g_thunk_cache[i].target; probe++, i = (i + 1) & (GL_THUNK_CACHE - 1))
        if (g_thunk_cache[i].target == target) {
            void *t = g_thunk_cache[i].thunk;
            ReleaseSRWLockExclusive(&g_thunk_lock);
            return t;
        }
    void *t = make_gl_thunk(target);
    if (t && probe < GL_THUNK_CACHE) { g_thunk_cache[i].target = target; g_thunk_cache[i].thunk = t; }
    ReleaseSRWLockExclusive(&g_thunk_lock);
    return t;
}
static void *lx_SDL_GL_GetProcAddress(const char *name) {
    void *p = real_GL_GetProcAddress(name);
    return p ? gl_thunk(p) : NULL;
}
/* Functions that return a struct (SDL_GUID, 16 bytes) take a hidden result pointer: Linux i386
   code expects the callee to pop it (`ret $4`); MinGW-built SDL3.dll leaves it to the caller. These
   adapters call SDL the Windows way and return the Linux way. */
void *real_GetGamepadGUIDForID, *real_GetJoystickGUID;
void lx_SDL_GetGamepadGUIDForID(void), lx_SDL_GetJoystickGUID(void);
#define SRET1(name) \
    ".globl _lx_SDL_" #name "\n" \
    "_lx_SDL_" #name ":\n" \
    "  push 8(%esp)\n"          /* the argument */ \
    "  push 8(%esp)\n"          /* the hidden result pointer */ \
    "  call *_real_" #name "\n" \
    "  add $8, %esp\n" \
    "  mov 4(%esp), %eax\n"     /* the result pointer, as both conventions return it */ \
    "  ret $4\n"
__asm__(".text\n" SRET1(GetGamepadGUIDForID) SRET1(GetJoystickGUID));

/* the audio callback runs on SDL's audio thread: call the ELF's with an aligned stack */
static void *g_audio_cb;
static DWORD g_audio_tid;   /* the thread last seen running the callback (the profiler's "audio" role) */
static void SDLCALL_audio(void *ud, void *stream, int add, int total) {
    if (g_prof_on && GetCurrentThreadId() != g_audio_tid) {   /* a new audio thread (device change): it takes the role */
        prof_unregister(g_audio_tid);
        g_audio_tid = GetCurrentThreadId();
        prof_register(PROF_ROLE_AUDIO);
    }
    uintptr_t a[4] = {(uintptr_t)ud, (uintptr_t)stream, (uintptr_t)add, (uintptr_t)total};
    call_elf(g_audio_cb, 4, a);
}
static void *lx_SDL_OpenAudioDeviceStream(uint32_t dev, const void *spec, void *cb, void *ud) {
    g_audio_cb = cb;
    return real_OpenAudioDeviceStream(dev, spec, cb ? (void *)SDLCALL_audio : NULL, ud);
}

/* ------------------------------------------------------------------ import table */

typedef struct { const char *name; void *fn; } Imp;
#define I(n, f) {n, (void *)(f)}
static const Imp g_imports[] = {
    I("malloc", lx_malloc), I("calloc", lx_calloc), I("realloc", lx_realloc), I("free", lx_free),
    I("mmap", lx_mmap), I("munmap", lx_munmap), I("mprotect", lx_mprotect), I("madvise", lx_madvise),
    I("memchr", memchr), I("memcpy", memcpy), I("memmove", memmove), I("memset", memset), I("bcmp", memcmp),
    I("memmem", lx_memmem), I("strchr", strchr), I("strcspn", strcspn), I("strlen", strlen), I("strncmp", strncmp),
    I("strnlen", strnlen), I("strrchr", strrchr), I("strstr", strstr), I("strtod", strtod), I("strtol", strtol),
    I("strtoul", strtoul), I("strtok_r", lx_strtok_r), I("strcasecmp", _stricmp), I("strncasecmp", _strnicmp),
    I("strerror", strerror), I("atoi", atoi), I("getenv", getenv), I("qsort", lx_qsort), I("rand", lx_rand),
    I("__ctype_tolower_loc", lx_ctype_tolower_loc), I("__errno_location", lx_errno_location),
    I("cos", cos), I("pow", pow), I("powf", powf), I("expf", expf), I("sqrt", sqrt), I("sqrtf", sqrtf), I("fmodf", fmodf), I("lrintf", lrintf),
    I("sinf", sinf), I("cosf", cosf), I("floorf", floorf), I("ceilf", ceilf),   /* assets/bch.c, runtime/neighbour_terrain.c */
    I("fopen", lx_fopen), I("fdopen", lx_fdopen), I("freopen", freopen), I("setvbuf", setvbuf), I("putenv", _putenv), I("setenv", lx_setenv), I("strncat", strncat), I("fclose", fclose), I("fread", fread), I("fwrite", fwrite), I("fseek", fseek), I("ftell", ftell),
    I("fflush", fflush), I("fgets", fgets), I("fputc", fputc), I("ferror", ferror), I("fprintf", fprintf),
    I("vfprintf", vfprintf), I("snprintf", snprintf), I("vsnprintf", vsnprintf), I("__isoc99_sscanf", sscanf),
    I("vsscanf", vsscanf), I("vfscanf", vfscanf), I("fmemopen", lx_fmemopen),
    I("open", lx_open), I("close", lx_close), I("read", lx_read), I("write", lx_write), I("pread", lx_pread), I("pwrite", lx_pwrite),
    I("fcntl", lx_fcntl), I("fdatasync", lx_fdatasync), I("ftruncate", lx_ftruncate), I("fstat", lx_fstat),
    I("fsync", lx_fsync), I("fileno", lx_fileno),
    I("stat", lx_stat), I("lstat", lx_stat), I("access", lx_access), I("mkdir", lx_mkdir), I("rename", lx_rename),
    I("remove", remove), I("unlink", _unlink), I("readlink", lx_readlink), I("nftw", lx_nftw),
    I("clock_gettime", lx_clock_gettime), I("nanosleep", lx_nanosleep), I("clock_nanosleep", lx_clock_nanosleep),
    I("time", lx_time), I("localtime_r", lx_localtime_r), I("strftime", lx_strftime),
    I("__cxa_atexit", lx_cxa_atexit), I("exit", lx_exit), I("_exit", lx__exit), I("abort", lx_abort),
    I("__stack_chk_fail", lx_stack_chk_fail), I("raise", lx_raise), I("sysconf", lx_sysconf), I("getpid", lx_getpid),
    I("system", lx_system), I("execv", lx_execv),
    /* not needed on Windows (crash handler, profiler, symbol lookup): do nothing; dl_iterate_phdr reports the
       game program (robust_pmf.h's code range) */
    I("sigaction", lx_zero), I("sigaltstack", lx_zero), I("sigemptyset", lx_zero), I("setitimer", lx_zero),
    I("backtrace", lx_zero), I("backtrace_symbols_fd", lx_zero), I("dladdr", lx_zero), I("dl_iterate_phdr", lx_dl_iterate_phdr),
    I("getcontext", lx_zero), I("makecontext", lx_makecontext), I("swapcontext", lx_swapcontext),
    I("pthread_attr_init", lx_attr_init), I("pthread_attr_destroy", lx_zero), I("pthread_attr_setdetachstate", lx_attr_setdetachstate),
    I("pthread_attr_setstack", lx_attr_setstack), I("pthread_attr_setstacksize", lx_attr_setstacksize),
    I("pthread_condattr_init", lx_condattr_init), I("pthread_condattr_destroy", lx_zero), I("pthread_condattr_setclock", lx_condattr_setclock),
    I("pthread_cond_init", lx_cond_init), I("pthread_cond_wait", lx_cond_wait), I("pthread_cond_timedwait", lx_cond_timedwait),
    I("pthread_cond_signal", lx_cond_signal), I("pthread_cond_broadcast", lx_cond_broadcast),
    I("pthread_mutexattr_init", lx_mutexattr_init), I("pthread_mutexattr_destroy", lx_zero), I("pthread_mutexattr_settype", lx_mutexattr_settype),
    I("pthread_mutex_init", lx_mutex_init), I("pthread_mutex_lock", lx_mutex_lock), I("pthread_mutex_unlock", lx_mutex_unlock), I("pthread_mutex_trylock", lx_mutex_trylock),
    I("pthread_create", lx_pthread_create), I("pthread_join", lx_pthread_join), I("pthread_tryjoin_np", lx_pthread_tryjoin_np),
    I("pthread_detach", lx_pthread_detach),
    I("pthread_self", lx_pthread_self), I("pthread_exit", lx_pthread_exit), I("pthread_setname_np", lx_zero),
    I("pthread_key_create", lx_key_create), I("pthread_getspecific", lx_getspecific), I("pthread_setspecific", lx_setspecific),
    I("pthread_once", lx_once), I("sched_yield", lx_sched_yield),
    I("compress2", lx_compress2), I("compressBound", lx_compressBound), I("uncompress", lx_uncompress),
    I("SDL_GL_GetProcAddress", lx_SDL_GL_GetProcAddress), I("SDL_OpenAudioDeviceStream", lx_SDL_OpenAudioDeviceStream),
    I("SDL_GetGamepadGUIDForID", lx_SDL_GetGamepadGUIDForID), I("SDL_GetJoystickGUID", lx_SDL_GetJoystickGUID),
    I("stderr", &lx_stderr_value),
    /* weak / glibc start-up symbols the loader does not use */
    I("__gmon_start__", NULL), I("_ITM_deregisterTMCloneTable", NULL), I("_ITM_registerTMCloneTable", NULL),
    I("__libc_start_main", NULL),
};

static void *resolve(const char *name, int *found) {
    *found = 1;
    for (size_t i = 0; i < sizeof g_imports / sizeof *g_imports; i++)
        if (!strcmp(g_imports[i].name, name)) return g_imports[i].fn;
    if (!strncmp(name, "SDL_", 4)) {
        void *p = (void *)GetProcAddress(g_sdl, name);
        if (p) return p;
    }
    *found = 0;
    return NULL;
}

static void apply_rels(uint32_t at, uint32_t size) {
    const Sym *syms = (const Sym *)(uintptr_t)g_dyn_symtab;
    const char *str = (const char *)(uintptr_t)g_dyn_strtab;
    char missing[4096] = "";
    int nmiss = 0;
    for (const Rel *r = (const Rel *)(uintptr_t)at, *e = (const Rel *)(uintptr_t)(at + size); r < e; r++) {
        uint32_t type = r->info & 0xFF, si = r->info >> 8;
        uint32_t *where = (uint32_t *)(uintptr_t)r->offset;
        const Sym *s = &syms[si];
        const char *name = str + s->name;
        int found = 1;
        void *v = si && !s->shndx ? resolve(name, &found) : (void *)(uintptr_t)s->value;
        if (!found) {
            if ((s->info >> 4) != 2 /* not weak */) {
                nmiss++;
                if (strlen(missing) + strlen(name) + 2 < sizeof missing) { strcat(missing, " "); strcat(missing, name); }
            }
            continue;
        }
        switch (type) {
        case 1: *where += (uint32_t)(uintptr_t)v; break;                     /* R_386_32 */
        case 2: *where += (uint32_t)(uintptr_t)v - r->offset; break;         /* R_386_PC32 */
        case 5: if (v) memcpy(where, v, s->size); break;                     /* R_386_COPY */
        case 6: case 7: *where = (uint32_t)(uintptr_t)v; break;              /* GLOB_DAT, JUMP_SLOT */
        case 8: break;                                                       /* RELATIVE (fixed address) */
        default: fatal("unsupported relocation type %u for %s", type, name);
        }
    }
    if (nmiss) fatal("the game program needs %d functions this loader does not provide:%s", nmiss, missing);
}

/* ------------------------------------------------------------------ OpenGL: driver or software */

/* Does Windows give us a real OpenGL driver? A legacy context on a hidden window reports the
   driver's version and name; Microsoft's own "GDI Generic" (OpenGL 1.1, no GPU driver: virtual
   machines, Remote Desktop, a fresh install) cannot run the game. */
static int system_gl_ok(char *what, size_t n) {
    HMODULE gl = LoadLibraryA("opengl32.dll");
    if (!gl) { snprintf(what, n, "no opengl32.dll"); return 0; }
    HGLRC (WINAPI *create)(HDC) = (void *)GetProcAddress(gl, "wglCreateContext");
    BOOL (WINAPI *make)(HDC, HGLRC) = (void *)GetProcAddress(gl, "wglMakeCurrent");
    BOOL (WINAPI *del)(HGLRC) = (void *)GetProcAddress(gl, "wglDeleteContext");
    const char *(WINAPI *gs)(unsigned) = (void *)GetProcAddress(gl, "glGetString");
    int ok = 0;
    HWND w = CreateWindowA("STATIC", "", WS_POPUP, 0, 0, 16, 16, NULL, NULL, GetModuleHandleA(NULL), NULL);
    HDC dc = w ? GetDC(w) : NULL;
    PIXELFORMATDESCRIPTOR pfd = {sizeof pfd, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
    pfd.cDepthBits = 24;
    int pf = dc ? ChoosePixelFormat(dc, &pfd) : 0;
    if (pf && SetPixelFormat(dc, pf, &pfd) && create && make && gs) {
        HGLRC rc = create(dc);
        if (rc && make(dc, rc)) {
            const char *ver = gs(0x1F02), *ren = gs(0x1F01);   /* GL_VERSION, GL_RENDERER */
            snprintf(what, n, "%s | %s", ren ? ren : "?", ver ? ver : "?");
            ok = ver && atoi(ver) >= 2 && !(ren && strstr(ren, "GDI Generic"));
            make(NULL, NULL);
        }
        if (rc) del(rc);
    } else snprintf(what, n, "no OpenGL pixel format");
    if (dc) ReleaseDC(w, dc);
    if (w) DestroyWindow(w);
    FreeLibrary(gl);
    return ok;
}
/* Is there a real graphics adapter for Mesa's Direct3D 12 driver? (With one, Mesa's default is fine and fast: that
   is what ALBW_SOFTWARE_GL=1 gives a PC whose OpenGL driver is missing or broken. Only Microsoft's own software
   adapters - vendor 0x1414: WARP / Basic Render Driver - mean there is none.) */
static int hardware_adapter(void) {
    typedef struct { void **vtbl; } Obj;
    HMODULE m = LoadLibraryA("dxgi.dll");
    if (!m) return 0;
    HRESULT (WINAPI *create)(const GUID *, void **) = (void *)GetProcAddress(m, "CreateDXGIFactory1");
    static const GUID iid_factory1 = {0x770aae78, 0xf26f, 0x4dba, {0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87}};
    Obj *f = NULL;
    int found = 0;
    if (create && create(&iid_factory1, (void **)&f) == 0 && f) {
        for (UINT i = 0; i < 16; i++) {
            Obj *a = NULL;
            /* IDXGIFactory1::EnumAdapters1 is vtable slot 12 */
            if (((HRESULT(STDMETHODCALLTYPE *)(Obj *, UINT, Obj **))f->vtbl[12])(f, i, &a) != 0 || !a) break;
            struct { WCHAR name[128]; UINT vendor, device, subsys, rev; SIZE_T vmem, smem, shared; LUID luid; UINT flags; } d;
            /* IDXGIAdapter1::GetDesc1 is slot 10 */
            if (((HRESULT(STDMETHODCALLTYPE *)(Obj *, void *))a->vtbl[10])(a, &d) == 0 && d.vendor != 0x1414 && !(d.flags & 2 /* SOFTWARE */)) found = 1;
            ((ULONG(STDMETHODCALLTYPE *)(Obj *))a->vtbl[2])(a);   /* Release */
        }
        ((ULONG(STDMETHODCALLTYPE *)(Obj *))f->vtbl[2])(f);
    }
    return found;
}
/* Laptops with an integrated and a discrete GPU: the NVIDIA and AMD drivers read these two exports from the
   program's exe and run its OpenGL on the discrete GPU when they are 1 (NVIDIA "Optimus" and AMD "PowerXpress"
   developer notes). Without them the system OpenGL can end up on the slow integrated chip. */
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;

static void choose_gl(void) {
    char mesa[MAX_PATH * 2], what[256] = "";
    snprintf(mesa, sizeof mesa, "%s/mesa/opengl32.dll", g_exe_dir);
    const char *force = getenv("ALBW_SOFTWARE_GL");
    int soft = force && *force == '1';
    if (!soft && !(force && *force == '0')) soft = !system_gl_ok(what, sizeof what);
    fprintf(stderr, "albw: OpenGL: %s%s\n", soft ? "software renderer (Mesa)" : "system driver", *what ? (soft ? " - the system offers only " : " - ") : "");
    if (*what) fprintf(stderr, "albw:   %s\n", what);
    if (soft && !(force && *force == '1'))
        MessageBoxA(NULL, "No usable 32-bit OpenGL graphics driver was found, so the game will use the slow software\n"
                          "renderer. The first start can take a minute or more and it will not run at full speed.\n\n"
                          "Install or update your graphics driver, or see albw.log for details.",
                    "A Link Between Worlds (native port)", MB_ICONWARNING | MB_OK);
    if (soft) {
        if (_access(mesa, 0)) fatal("No usable OpenGL driver (%s) and the software renderer %s is missing.\nInstall your graphics driver.", what, mesa);
        static char env[MAX_PATH * 2 + 32];
        snprintf(env, sizeof env, "SDL_OPENGL_LIBRARY=%s", mesa);
        _putenv(env);
        /* mesa-dist-win also holds a Direct3D 12 driver, which Mesa prefers on Windows 10: it runs on
           Microsoft's WARP, whose C++ exceptions (_com_error inside D3D12Core.dll) end the whole process
           here (observed in a Windows 10 VM without a GPU). softpipe is slow but works; llvmpipe gave "No
           matching GL pixel format" there. Under Wine Mesa already picks llvmpipe, so leave it alone. */
        if (!getenv("GALLIUM_DRIVER") && !GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version")) {
            int hw = hardware_adapter();
            fprintf(stderr, "albw: Direct3D 12 hardware adapter: %s\n", hw ? "yes (Mesa keeps its default)" : "no (Mesa's softpipe is used)");
            if (!hw) _putenv("GALLIUM_DRIVER=softpipe");
        }
        /* its libgallium_wgl.dll sits next to it: Windows looks for a DLL's dependencies in the
           program's folder, not the DLL's, so add the mesa folder to the search path */
        char dir[MAX_PATH * 2];
        snprintf(dir, sizeof dir, "%s/mesa", g_exe_dir);
        SetDllDirectoryA(dir);
    }
}

/* ------------------------------------------------------------------ 5. start */

/* ALBW_ROMCODE_BLOCK_BEGIN (tools/run_host_tests.sh tests it on the host: stdio and string.h only) */
/* Whether a game file is one the port opens, by its product code (NCCH +0x150; in a .3ds / .cci the first partition,
   NCSD +0x120 in 0x200-byte units), as sdk/fs.c checks it:
     2 = the European or American A Link Between Worlds (CTR-P-BZLP / CTR-P-BZLE);
     1 = an NCCH image with no CTR- product code (a rebuilt image): fs.c plays it as the European one;
     0 = another game or release, or no NCCH: refused at every start, so a stray .3ds next to ALBW.exe is not picked. */
static int rom_is_albw(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    unsigned char h[0x200];
    long base = 0;
    int ok = fread(h, 1, sizeof h, f) == sizeof h;
    if (ok && !memcmp(h + 0x100, "NCSD", 4)) {
        unsigned long media = h[0x120] | (unsigned long)h[0x121] << 8 | (unsigned long)h[0x122] << 16 | (unsigned long)h[0x123] << 24;
        ok = media < 0x400000ul;   /* under 2 GiB: a long offset */
        base = (long)(media * 0x200);
        ok = ok && !fseek(f, base, SEEK_SET) && fread(h, 1, sizeof h, f) == sizeof h;
    }
    fclose(f);
    if (!ok || memcmp(h + 0x100, "NCCH", 4)) return 0;
    if (memcmp(h + 0x150, "CTR-", 4)) return 1;
    return !memcmp(h + 0x150, "CTR-P-BZL", 9) && (h[0x159] == 'P' || h[0x159] == 'E') ? 2 : 0;
}
/* the discovery order (higher first; the first found among equals): 3 = a verified file with the size of the
   European dump, 2 = any verified file, 1 = an image without a product code, 0 = never */
static int rom_rank(int code, int eu_size) {
    return code == 2 ? 2 + !!eu_size : code == 1;
}
/* ALBW_ROMCODE_BLOCK_END */

static void pick_rom(void) {
    if (getenv("ALBW_ROM") && *getenv("ALBW_ROM")) return;
    char cfg[MAX_PATH * 2], line[MAX_PATH * 2] = "";
    const char *home = getenv("HOME");
    snprintf(cfg, sizeof cfg, "%s/.config/albw-port/rom_path", home);
    FILE *f = fopen(cfg, "r");
    if (f) { if (fgets(line, sizeof line, f)) line[strcspn(line, "\r\n")] = 0; fclose(f); }
    if (!*line || _access(line, 4)) {
        /* no saved choice: a .3ds / .cci file next to ALBW.exe or in its roms folder, in rom_rank order: the
           European or American release with the size of the European dump (748,580,864 bytes), else the first
           verified one, else the first image without a product code (a rebuilt one, played as the European) */
        static const char *dirs[] = {"", "roms/"}, *pat[] = {"*.3ds", "*.cci"};
        int search = !*line, best = 0;   /* a saved choice that cannot be read: no search, the file dialog (as before) */
        for (int d = 0; search && d < 2 && best < 3; d++)
            for (int k = 0; k < 2 && best < 3; k++) {
                char find[MAX_PATH * 2];
                WIN32_FIND_DATAA fd;
                snprintf(find, sizeof find, "%s/%s%s", g_exe_dir, dirs[d], pat[k]);
                HANDLE h = FindFirstFileA(find, &fd);
                if (h == INVALID_HANDLE_VALUE) continue;
                do {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    char path[MAX_PATH * 2];
                    snprintf(path, sizeof path, "%s/%s%s", g_exe_dir, dirs[d], fd.cFileName);
                    int code = rom_is_albw(path);
                    if (!code) {
                        fprintf(stderr, "albw: not using %s: not the European or American A Link Between Worlds\n", path);
                        continue;
                    }
                    if (code == 1)
                        fprintf(stderr, "albw: %s has no product code (a rebuilt image?): used only when no verified dump is found\n", path);
                    int rank = rom_rank(code, fd.nFileSizeHigh == 0 && fd.nFileSizeLow == 748580864u);
                    if (rank > best) { best = rank; snprintf(line, sizeof line, "%s", path); }
                } while (best < 3 && FindNextFileA(h, &fd));
                FindClose(h);
            }
        if (search && *line) fprintf(stderr, "albw: using the game file found next to ALBW.exe: %s\n", line);
    }
    if (!*line || _access(line, 4)) {
        OPENFILENAMEA ofn = {sizeof ofn};
        line[0] = 0;
        ofn.lpstrFilter = "3DS game (*.3ds, *.cci)\0*.3ds;*.cci\0All files\0*.*\0";
        ofn.lpstrFile = line;
        ofn.nMaxFile = sizeof line;
        ofn.lpstrTitle = "Choose your decrypted A Link Between Worlds .3ds (EU or USA)";
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (!GetOpenFileNameA(&ofn)) ExitProcess(0);
        slashes(line);
        char dir[MAX_PATH * 2];
        snprintf(dir, sizeof dir, "%s/.config", home); _mkdir(dir);
        snprintf(dir, sizeof dir, "%s/.config/albw-port", home); _mkdir(dir);
        if ((f = fopen(cfg, "w"))) { fprintf(f, "%s\n", line); fclose(f); }
    }
    static char env[MAX_PATH * 2 + 16];
    snprintf(env, sizeof env, "ALBW_ROM=%s", line);
    _putenv(env);
}

/* --software-gl: use the bundled software renderer; --console: show the log in a console window
   (for a shortcut: ALBW.exe --software-gl); --rom <file> / --rom=<file>: the game file to use this time (as
   the AppImage's --rom; RecompLauncher passes the player's copy so). Removed from the arguments the game sees. */
static int take_options(int argc, char **argv) {
    int out = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--software-gl")) _putenv("ALBW_SOFTWARE_GL=1");
        else if (!strcmp(argv[i], "--system-gl")) _putenv("ALBW_SOFTWARE_GL=0");
        else if (!strcmp(argv[i], "--console")) _putenv("ALBW_CONSOLE=1");
        else if (!strcmp(argv[i], "--rom") || !strncmp(argv[i], "--rom=", 6)) {
            const char *v = argv[i][5] == '=' ? argv[i] + 6 : (i + 1 < argc ? argv[++i] : "");
            static char env[MAX_PATH * 2 + 16];
            snprintf(env, sizeof env, "ALBW_ROM=%s", v);
            slashes(env);
            _putenv(env);
        }
        else argv[out++] = argv[i];
    }
    argv[out] = NULL;
    return out;
}

/* the folder (at most `depth` levels down) that holds pack.json or tex1_*.png files; 0 if none */
static int find_pack_dir(const char *dir, int depth, int *budget, char *out, size_t n) {
    char pat[MAX_PATH * 2];
    WIN32_FIND_DATAA fd;
    snprintf(pat, sizeof pat, "%s/*", dir);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int found = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && (!_stricmp(fd.cFileName, "pack.json") || !strncmp(fd.cFileName, "tex1_", 5))) {
            snprintf(out, n, "%s", dir);
            found = 1;
        }
    } while (!found && --*budget > 0 && FindNextFileA(h, &fd));
    FindClose(h);
    if (found || depth <= 0) return found;
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != '.') {
            char sub[MAX_PATH * 2];
            snprintf(sub, sizeof sub, "%s/%s", dir, fd.cFileName);
            found = find_pack_dir(sub, depth - 1, budget, out, n);
        }
    } while (!found && --*budget > 0 && FindNextFileA(h, &fd));
    FindClose(h);
    return found;
}
int main(int argc, char **argv) {
    argc = take_options(argc, argv);
    GetModuleFileNameA(NULL, g_exe_dir, sizeof g_exe_dir);
    slashes(g_exe_dir);
    char *sl = strrchr(g_exe_dir, '/');
    if (sl) *sl = 0;
    snprintf(g_elf_path, sizeof g_elf_path, "%s/albw", g_exe_dir);

    /* running version (VERSION next to ALBW.exe), needed by both launch_reserved()'s updater and ALBW_VERSION */
    char vb[64] = "";
    {
        char vp[MAX_PATH * 2];
        snprintf(vp, sizeof vp, "%s/VERSION", g_exe_dir);
        FILE *vf = fopen(vp, "rb");
        if (vf) { if (fgets(vb, sizeof vb, vf)) vb[strcspn(vb, "\r\n")] = 0; fclose(vf); }
    }

    /* first: before any DLL is loaded */
    if (getenv("ALBW_LAUNCHED")) { g_launched = 1; _putenv("ALBW_LAUNCHED="); }   /* not inherited by "Reset game" */
    else {
        /* F3: if another process is actively updating this folder, exit cleanly (skip when smoke-testing boot) */
        const char *boot_tok = getenv(ALBW_UPD_BOOT_TOKEN_ENV);
        if (!boot_tok || !*boot_tok) {
            char mtx_name[96];
            albw_upd_mutex_name(g_exe_dir, mtx_name, sizeof mtx_name);
            HANDLE hm = OpenMutexA(SYNCHRONIZE, FALSE, mtx_name);
            if (hm) {
                CloseHandle(hm);
                MessageBoxA(NULL,
                            "An update is already in progress in this folder. Please wait for it to finish.",
                            "A Link Between Worlds - Updater", MB_ICONINFORMATION | MB_OK);
                ExitProcess(0);
            }
            /* clean up any leftover ALBW.exe.old from a previous self-update silently */
            char old_exe[MAX_PATH * 2];
            snprintf(old_exe, sizeof old_exe, "%s/ALBW.exe.old", g_exe_dir);
            DeleteFileA(old_exe);
        }
        if (!getenv("ALBW_NO_LAUNCHER")) launch_reserved(vb);
        _putenv(ALBW_UPD_CAN_INSTALL_ENV "=");
        _putenv(ALBW_UPD_REQ_TOKEN_ENV "=");
        _putenv(ALBW_UPD_REQ_FILE_ENV "=");
    }
    if (!getenv("LANG") && !getenv("LC_ALL")) {   /* the game's language follows the computer's (services.c: LANG, e.g. fr_FR) */
        WCHAR wl[LOCALE_NAME_MAX_LENGTH];
        if (GetUserDefaultLocaleName(wl, LOCALE_NAME_MAX_LENGTH) > 0) {
            char l[64], e[80];
            int k = 0;
            for (; wl[k] && k < 60; k++) l[k] = wl[k] == '-' ? '_' : (char)wl[k];
            l[k] = 0;
            snprintf(e, sizeof e, "LANG=%s", l);
            _putenv(e);
        }
    }
    reserve_fixed();

    /* replacement textures (issues 1 and 4): a folder "texture-pack" next to ALBW.exe, unless ALBW_TEXTURE_PACK says
       otherwise. A pack zip unpacks into folders inside folders: look for the one that holds pack.json (or the
       tex1_ files), because the game itself cannot list folders */
    if (!getenv("ALBW_TEXTURE_PACK")) {
        static char tp[MAX_PATH + 24], found[MAX_PATH];
        snprintf(tp, sizeof tp, "%s/texture-pack", g_exe_dir);
        if (GetFileAttributesA(tp) != INVALID_FILE_ATTRIBUTES) {
            int budget = 4000;
            if (!find_pack_dir(tp, 6, &budget, found, sizeof found)) snprintf(found, sizeof found, "%s", tp);
            static char env[MAX_PATH + 24];
            snprintf(env, sizeof env, "ALBW_TEXTURE_PACK=%s", found);
            slashes(env);
            _putenv(env);
        }
    }

    /* HOME for the game's ~/.config and ~/.local/share paths */
    if (!getenv("HOME")) {
        static char env[MAX_PATH + 8];
        const char *up = getenv("USERPROFILE");
        snprintf(env, sizeof env, "HOME=%s", up ? up : g_exe_dir);
        slashes(env);
        _putenv(env);
    }
    /* ALBW_VERSION from the VERSION file next to ALBW.exe, in console mode too (Esc > Support and the
       clipboard copy name it) */
    if (vb[0]) {
        static char env_ver[80];
        snprintf(env_ver, sizeof env_ver, "ALBW_VERSION=%s", vb);
        _putenv(env_ver);
    }
    /* the game's log (stderr): albw.log in its data folder, unless run from a console */
    if (getenv("ALBW_CONSOLE") && !GetConsoleWindow()) {
        if (AllocConsole()) { freopen("CONOUT$", "w", stderr); freopen("CONOUT$", "w", stdout); }
    } else if (!getenv("ALBW_CONSOLE") && !GetConsoleWindow()) {
        char dir[MAX_PATH * 2], log[MAX_PATH * 2];
        snprintf(dir, sizeof dir, "%s/.local", getenv("HOME")); _mkdir(dir);
        snprintf(dir, sizeof dir, "%s/.local/share", getenv("HOME")); _mkdir(dir);
        snprintf(dir, sizeof dir, "%s/.local/share/albw-port", getenv("HOME")); _mkdir(dir);
        snprintf(log, sizeof log, "%s/albw.log", dir);
        /* the log goes next to ALBW.exe (easy to find and send); the user folder if that is not writable */
        char beside[MAX_PATH * 2];
        snprintf(beside, sizeof beside, "%s/albw.log", g_exe_dir);
        char old[MAX_PATH * 2 + 4];   /* the previous run's log stays as albw.log.1 (bug reports) */
        snprintf(old, sizeof old, "%s.1", beside);
        const char *bmode = "w";
        if (GetFileAttributesA(beside) != INVALID_FILE_ATTRIBUTES &&
            !MoveFileExA(beside, old, MOVEFILE_REPLACE_EXISTING))
            bmode = "a";   /* rotation failed: preserve the existing log instead of truncating it */
        FILE *probe = fopen(beside, bmode);   /* a failed freopen would leave stderr closed */
        if (probe) { fclose(probe); freopen(beside, bmode, stderr); snprintf(log, sizeof log, "%s", beside); }
        else {   /* the user folder's log keeps its previous run as well */
            snprintf(old, sizeof old, "%s.1", log);
            const char *lmode = "w";
            if (GetFileAttributesA(log) != INVALID_FILE_ATTRIBUTES &&
                !MoveFileExA(log, old, MOVEFILE_REPLACE_EXISTING))
                lmode = "a";
            freopen(log, lmode, stderr);
        }
        snprintf(g_log_path, sizeof g_log_path, "%s", log);
        static char env_log[MAX_PATH * 2 + 20];
        snprintf(env_log, sizeof env_log, "ALBW_LOG_FILE=%s", log);
        _putenv(env_log);   /* Esc > Support > Copy diagnostic log copies this file */
    }
    setvbuf(stderr, NULL, _IONBF, 0);   /* a game that hangs never flushes: every line must reach the log at once */
    if (vb[0]) fprintf(stderr, "albw: version %s\n", vb);
    albw_win_update_check_start(NULL, vb);
    {   /* where Windows put this exe (ASLR moves it up to 16 MB from its image base): never inside the 3DS code range */
        const uint8_t *base = (const uint8_t *)GetModuleHandleA(NULL);
        const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
        uint32_t lo = (uint32_t)(uintptr_t)base, hi = lo + nt->OptionalHeader.SizeOfImage;
        fprintf(stderr, "albw: ALBW.exe at %#x..%#x%s\n", lo, hi,
                lo < 0x00800000u && hi > 0x00100000u ? " - inside the 3DS code range 0x00100000..0x007FFFFF: un-relocated 3DS calls may run loader code" : "");
    }
    lx_stderr_value = stderr;
    QueryPerformanceFrequency(&g_qpf);
    timeBeginPeriod(1);
    for (int c = -128; c < 256; c++) g_tolower_tab[c + 128] = (c >= 'A' && c <= 'Z') ? c + 32 : c;
    g_gl_tls_ret = TlsAlloc();
    g_gl_tls_esp = TlsAlloc();
    g_qsort_tls = TlsAlloc();
    g_crash_tls = TlsAlloc();   /* before on_exception is added (TLS_OUT_OF_INDEXES: the handler reports nothing) */
    if (g_gl_tls_ret >= 64 || g_gl_tls_esp >= 64) fatal("no TLS slots for the OpenGL thunks");
    if (g_qsort_tls == TLS_OUT_OF_INDEXES) fatal("no TLS slot for qsort");

    fprintf(stderr, "albw: log started (%s)\n", g_log_path[0] ? g_log_path : "console");
    fprintf(stderr, "albw: memory ranges: %s\n", g_launched ? "reserved by the launcher before any DLL loaded" : "reserved in this process (launcher unavailable)");
    if (g_unloaded[0]) fprintf(stderr, "albw: unloaded %s, it sat inside the memory the game needs\n", g_unloaded);
    fprintf(stderr, "albw: stage: choosing OpenGL\n");
    choose_gl();
    fprintf(stderr, "albw: stage: loading SDL3.dll\n");
    char sdl_path[MAX_PATH * 2];
    snprintf(sdl_path, sizeof sdl_path, "%s/SDL3.dll", g_exe_dir);
    g_sdl = LoadLibraryA(sdl_path);
    if (!g_sdl) fatal("cannot load %s (error %lu).\nIf you unzipped a download: right-click the .zip > Properties > tick Unblock,\nthen unzip it again. Keep all files in one folder.", sdl_path, GetLastError());
    real_GL_GetProcAddress = (void *)GetProcAddress(g_sdl, "SDL_GL_GetProcAddress");
    real_OpenAudioDeviceStream = (void *)GetProcAddress(g_sdl, "SDL_OpenAudioDeviceStream");
    real_GetGamepadGUIDForID = (void *)GetProcAddress(g_sdl, "SDL_GetGamepadGUIDForID");
    real_GetJoystickGUID = (void *)GetProcAddress(g_sdl, "SDL_GetJoystickGUID");

    fprintf(stderr, "albw: stage: loading the game program\n");
    load_elf();
    AddVectoredExceptionHandler(1, on_exception);
    patch_canary();
    apply_rels(g_rel, g_relsz);
    apply_rels(g_jmprel, g_pltrelsz);
    protect_elf();   /* after every write into the image: canary patch, relocations, import slots */
    fprintf(stderr, "albw: stage: choosing the game file\n");
    pick_rom();
    fprintf(stderr, "albw: stage: starting the game\n");
    prof_start();   /* ALBW_PROFILE: here, not in launch_reserved()'s outer process (it never gets this far) */
    if (!getenv("ALBW_NO_WATCHDOG")) {
        DWORD wtid = 0;
        HANDLE wt = CreateThread(NULL, 256 << 10, watchdog_main, NULL, 0, &wtid);
        if (wt) { InterlockedExchange(&g_watchdog_tid, (LONG)wtid); CloseHandle(wt); }
    }

    /* argv for the game: argv[0] = the ELF's path (the game finds albw.ssmap next to it) */
    char **eargv = calloc((size_t)argc + 1, sizeof *eargv);
    eargv[0] = g_elf_path;
    for (int i = 1; i < argc; i++) eargv[i] = argv[i];
    for (uint32_t i = 0; i < g_init_arraysz / 4; i++) {
        void *fn = ((void **)(uintptr_t)g_init_array)[i];
        if (fn && fn != (void *)-1) {
            uintptr_t a[3] = {(uintptr_t)argc, (uintptr_t)eargv, (uintptr_t)_environ};
            call_elf(fn, 3, a);
        }
    }
    uint32_t main_addr = elf_symbol("main");
    if (!main_addr) fatal("the game program has no main()");
    uintptr_t a[3] = {(uintptr_t)argc, (uintptr_t)eargv, (uintptr_t)_environ};
    int r = (int)call_elf((void *)(uintptr_t)main_addr, 3, a);
    lx_exit(r);
    return r;
}
