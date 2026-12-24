/* The settings menu's controller combination (Back + Start, overlay.cpp overlay_poll_pad)
 * kept from the game: a Start pressed while Back is held belongs to the menu until it is
 * released, so the game does not see Start (a movie was skipped, a menu opened, as the
 * settings menu came up). Back alone still reaches the game as Select; a Start pressed
 * first reaches the game as before. The game's own Select + Start test (the SoftReset,
 * mask 0x90c) is switched off (config/code_patches.txt no_reset_combo). */
#include <windows.h>
#include <xinput.h>

WORD pad_menu_start_filter(WORD b) {
    static int menu_start;          /* this Start press belongs to the menu */
    if (!(b & XINPUT_GAMEPAD_START)) menu_start = 0;
    else if (b & XINPUT_GAMEPAD_BACK) menu_start = 1;
    return menu_start ? (WORD)(b & ~XINPUT_GAMEPAD_START) : b;
}
