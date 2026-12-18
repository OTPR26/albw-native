/* A translation made for one release of the game, used with the other one (sdk/fs.c). */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* The archives of the EU/ and US/ folders hold the same files, stored by the hash of their path, which begins with the
 * folder name. file: a translated .szs of one release; rom: the same archive from the player's ROM of the other one.
 * Returns file with the hashes rom uses (malloc, Yaz0), or NULL when a name has no counterpart in rom. */
uint8_t *region_archive(const uint8_t *file, size_t n, const uint8_t *rom, size_t rom_n, size_t *out_n);

/* native/arabic/archive.c */
uint8_t *yaz0_encode(const uint8_t *p, uint32_t n, size_t *size);
