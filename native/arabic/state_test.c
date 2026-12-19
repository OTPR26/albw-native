/* Empty tables still need the correct mounted language. No filesystem access. */
#include "../runtime/runtime.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

int albw_arabic, albw_files_lang;
uint8_t *region_archive(const uint8_t *f, size_t n, const uint8_t *r, size_t m, size_t *o) { (void)f; (void)n; (void)r; (void)m; (void)o; return NULL; }
const char *region_archive_check(const uint8_t *f, size_t n) { (void)f; (void)n; return NULL; }
void albw_fs_ss_write(SsBuf *);
int albw_fs_ss_check(SsBuf *, char *, size_t);

int main(void) {
    for (int ar = 0; ar <= 1; ar++) {
        char why[128];
        SsBuf state = {0};
        albw_arabic = ar;
        albw_fs_ss_write(&state);
        assert(!state.err && !memcmp(state.p, ar ? "FRAA" : "FRA1", 4));
        albw_arabic = !ar;
        assert(albw_fs_ss_check(&state, why, sizeof why) < 0 && strstr(why, "Arabic"));
        assert(!state.rd && !state.err);
        albw_arabic = ar;
        assert(!albw_fs_ss_check(&state, why, sizeof why) && state.rd == state.n);
        state.rd = 0;
        state.n--;
        assert(albw_fs_ss_check(&state, why, sizeof why) < 0);
        free(state.p);
    }
}
