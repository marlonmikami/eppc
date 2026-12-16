/* The settings menu in the game's own look (menu_art.c): the art of the game's OPTIONS
 * screen and its English font, read from the player's disc when the menu first opens. */
#ifndef EP_MENU_ART_H
#define EP_MENU_ART_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct MenuSprite { int x, y, w, h, ax, ay; } MenuSprite;   /* a .uad record: texels, anchor */
typedef struct MenuTex {
    int w, h;
    uint32_t *rgba;             /* w * h, R G B A bytes (straight alpha, 0-255) */
    int nspr;
    MenuSprite spr[32];
    unsigned gen;               /* counts changes (the prompt style's pictures) */
    int prompts;                /* the sharper prompts that belong to it (prompt_hi_match), 0: none */
} MenuTex;

enum { MENU_BG, MENU_FRAME, MENU_PARTS, MENU_BOX, MENU_TEX_COUNT };   /* sbg000, sys010, sys009, ev_win2 */

int menu_art_load(void);                    /* 1: everything there (call when the menu opens) */
const MenuTex *menu_art_tex(int which);
/* the game's font: code 0x20..0xFF -> the letter's 24 x 24 cell, coverage 0..255 per
 * texel (the game's four levels); its advance in texels. 0 when not loaded. */
int menu_font_cell(int code, uint8_t out[24][24], int *advance);

/* iop_ezmidi.c: a top-level archive file by the game's path, replacements applied */
uint8_t *game_file_read(const char *path, uint32_t *size_out);

#ifdef __cplusplus
}
#endif
#endif
