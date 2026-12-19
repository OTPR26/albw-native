/* A translation made for one release of the game, used with the other one (sdk/fs.c). */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* The archives of the EU/ and US/ folders hold the same files, stored by the hash of their path, which begins with the
 * folder name. file: a translated .szs of one release; rom: the same archive from the player's ROM of the other one.
 * Returns file with the hashes rom uses (malloc, Yaz0), or NULL when a name has no counterpart in rom, a file whose
 * hash changes is named (SFNT), or file is damaged (sarc_check). */
uint8_t *region_archive(const uint8_t *file, size_t n, const uint8_t *rom, size_t rom_n, size_t *out_n);

/* NULL = d (n bytes, decoded) is a SARC the game can read, else what is wrong: the header, SFAT and SFNT blocks are
 * whole, the size field is n, every file's data and name lies inside the archive, and the hashes are in the order
 * the game's binary search needs. The game itself checks none of this. */
const char *sarc_check(const uint8_t *d, size_t n);
/* the same for a file as the player supplies it: a Yaz0-packed SARC (.szs) */
const char *region_archive_check(const uint8_t *file, size_t n);

/* native/arabic/archive.c */
uint8_t *yaz0_encode(const uint8_t *p, uint32_t n, size_t *size);
