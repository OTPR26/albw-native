#pragma once
#include <stdint.h>

/* Single-screen mode's description popup (menu_control.c): the keys and the contact the player holds, and those the
 * game must not see until let go. The player's hands, not game state: menu_gesture.c is kept out of save states
 * (tools/gen_ssmap.py), so a load keeps a held key or contact the popup's until let go, and a key or contact the
 * saved popup held cannot take a press made after the save. */
typedef struct {
    uint32_t keys, eaten;   /* as last held; presses the game must not see (KEY_TOUCH: the contact too) */
    uint32_t touch_read;    /* albw_input_reads when the contact was pressed: the game has read it once this moves */
    int loaded;             /* a save state was loaded since the last poll (albw_menu_ss_loaded) */
    int slide;              /* after a load: the contact shown off the buttons the game holds pressed, for one read */
    int slide_x, slide_y;
    uint32_t slide_read;    /* albw_input_reads it is shown until */
} AlbwMenuHands;

extern AlbwMenuHands albw_menu_hands;
