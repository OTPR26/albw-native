/* American (USA) ROM support: the region and language folders the game loads from.
 *
 * The game code is the European release's. The two releases' World/ and Archive/ files are the same byte for byte,
 * their .rodata / .data differ only in relocated code addresses and the strings "EU" / "EU_English", and the USA
 * message archives hold the same labels in the same order. So an American ROM only needs the game to ask for US/ and
 * US_<language>/. Redirecting the file names alone would not do: files inside the archives are stored by the hash of
 * their path, which begins with the same folder name.
 *
 * The USA ROM has English, French and Spanish only: German and Italian get English. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int albw_rom_usa(void);   /* sdk/fs.c */
uint32_t func_00297AD8__decomp(uint32_t self);

/* sead::FixedSafeString in game memory: { vtable, char *buffer, int size } */
static void region_set(uint32_t str, const char *s) {
    snprintf((char *)(uintptr_t)*(uint32_t *)(uintptr_t)(str + 4), *(uint32_t *)(uintptr_t)(str + 8), "%s", s);
}

/* USA 00297AD8 (EU 00297B00)  system-settings object set-up: +1 language (1 EN, 2 DE, 3 FR, 4 ES, 5 IT),
 * +8 region folder name, +0x34 language folder name. Confidence: high. */
uint32_t func_00297AD8(uint32_t self) {
    uint32_t ret = func_00297AD8__decomp(self);
    if (!albw_rom_usa()) return ret;
    uint8_t *lang = (uint8_t *)(uintptr_t)(self + 1);
    if (*lang != 3 && *lang != 4) {
        if (*lang != 1) fprintf(stderr, "region: the USA ROM has no German or Italian text, using English\n");
        *lang = 1;
    }
    const char *dir = *lang == 3 ? "US_French" : *lang == 4 ? "US_Spanish" : "US_English";
    region_set(self + 8, "US");
    region_set(self + 0x34, dir);
    fprintf(stderr, "region: USA ROM, text from %s\n", dir);
    return ret;
}
