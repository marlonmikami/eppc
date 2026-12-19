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

enum { MENU_BG, MENU_FRAME, MENU_PARTS, MENU_BOX, MENU_TEX_COUNT,   /* sbg000, sys010, sys009, ev_win2 */
       MENU_JB_BG = MENU_TEX_COUNT, MENU_JB_WORD,                     /* the Jukebox screen: ev107, its word, */
       MENU_JB_WIN, MENU_JB_BAR, MENU_JB_ICONS,                       /* sys024 (window, arrow), sys020 (bar,
                                                                     * scrollbar), sysicn (button icons) */
       MENU_GAL_WORD,                                                 /* the Gallery's header word, */
       MENU_LOAD_WORD, MENU_SAVE_WORD,                                /* the Load / save screen's, */
       MENU_F1_WORD, MENU_F1_WORD_END = MENU_F1_WORD + 5,             /* the settings menu's pages' */
       MENU_ALL_COUNT = MENU_F1_WORD_END };

int menu_art_load(void);                    /* 1: everything there (call when the menu opens) */
const MenuTex *menu_art_tex(int which);
/* the Jukebox screen's art too (ev107, the header word drawn from sys010): 1 when there.
 * Read once; call before the screen opens */
int menu_art_jukebox(void);
/* the Gallery's frame: the Jukebox's art and GALLERY drawn the same way. Read once */
int menu_art_gallery(void);
/* the Load / save screen's header: the Jukebox's art, LOAD and SAVE drawn the same way. Read once */
int menu_art_card(void);
/* the settings menu's page headers (MENU_F1_WORD + page) and the Jukebox's art (its button icons). Read once */
int menu_art_f1(void);
/* the game's font: code 0x20..0xFF -> the letter's 24 x 24 cell, coverage 0..255 per
 * texel (the game's four levels); its advance in texels. 0 when not loaded. */
int menu_font_cell(int code, uint8_t out[24][24], int *advance);

/* iop_ezmidi.c: an archive file by the game's path, replacements applied */
uint8_t *game_file_read(const char *path, uint32_t *size_out);
int game_file_place(const char *path, uint32_t *lsn, uint32_t *size);   /* its first sector, size */

#ifdef __cplusplus
}
#endif
#endif
