/* Host unit test for savestate.c's VRAM rules (PR #152 D3): a state is loadable by a later run of the
 * build (session 0) only when VRAM is at its fixed address too (0x1F000000; ARM64 0x1E000000, runtime/arm64_layout.h);
 * the state records the VRAM base it was saved with (VBAS) and a load into VRAM elsewhere is refused,
 * never accepted silently.
 *
 *   sed -n '/ALBW_SS_VRAM_BEGIN/,/ALBW_SS_VRAM_END/p' native/runtime/savestate.c > <dir>/ss_vram_block.inc
 *   clang -std=gnu11 -Wall -Wextra -Werror -Inative/include -I<dir> native/runtime/test/ss_vram_test.c && ./a.out
 * (tools/run_host_tests.sh runs it on both 32-bit and 64-bit.) */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../runtime.h"
#include "ss_vram_block.inc"

static int g_checks, g_fail;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

int main(void) {
    /* session: 0 (any later run of this build) only with every address fixed */
    CHECK(ss_state_session(1, 1, 1, 77) == 0);
    CHECK(ss_state_session(1, 1, 0, 77) == 77);   /* VRAM relocated: this run only */
    CHECK(ss_state_session(0, 1, 1, 77) == 77);
    CHECK(ss_state_session(1, 0, 1, 77) == 77);

    char why[200];
    uint64_t at = 0x1E000000u, other = 0x30000000u;
    why[0] = 0;
    CHECK(ss_vram_base_check(&at, sizeof at, 0x1E000000u, why, sizeof why) == 0);
    CHECK(ss_vram_base_check(&at, sizeof at, 0x1F000000u, why, sizeof why) == -1);
    CHECK(strstr(why, "0x1e000000") && strstr(why, "0x1f000000"));
    CHECK(ss_vram_base_check(&other, sizeof other, 0x1E000000u, why, sizeof why) == -1);
    /* no VBAS section (a state of a build without it), or a damaged one: refused */
    CHECK(ss_vram_base_check(NULL, 0, 0x1E000000u, why, sizeof why) == -1 && why[0]);
    CHECK(ss_vram_base_check(&at, 4, 0x1E000000u, why, sizeof why) == -1);

    /* the fixed address per target (runtime.h, the one value sdk/gfx.c and pmem.c use) */
    CHECK(albw_vram_home_for(0) == 0x1F000000u);
    CHECK(albw_vram_home_for(1) == 0x1E000000u);
    CHECK(ALBW_VRAM_SIZE == 0x600000u);

    printf("ss_vram: %d checks, %d failed (%d-bit)\n", g_checks, g_fail, (int)(sizeof(void *) * 8));
    return g_fail != 0;
}
