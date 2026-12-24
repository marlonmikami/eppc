/* pad_menu_start_filter (runtime/src/pad_combo.c): which Start presses reach the game */
#include <stdio.h>
#include <windows.h>
#include <xinput.h>
WORD pad_menu_start_filter(WORD b);
enum { BK = XINPUT_GAMEPAD_BACK, ST = XINPUT_GAMEPAD_START, X = XINPUT_GAMEPAD_A };
static int fails;
static void step(const char *what, WORD in, WORD want) {
    WORD got = pad_menu_start_filter(in);
    if (got != want) { printf("FAIL %s: in %04x got %04x want %04x\n", what, in, got, want); fails++; }
}
int main(void) {
    step("Start alone", ST, ST);
    step("released", 0, 0);
    step("Back alone", BK, BK);
    step("Back, then Start", BK | ST, BK);
    step("Back let go, Start still held", ST, 0);
    step("Start held, Cross", ST | X, X);
    step("all released", 0, 0);
    step("Start alone again", ST, ST);
    step("Start first, then Back", ST | BK, BK);   /* the game had this Start already */
    step("Back let go first", ST, 0);
    step("released", 0, 0);
    step("both at once", BK | ST, BK);
    step("released", 0, 0);
    step("Cross alone", X, X);
    printf(fails ? "%d failed\n" : "pad combo test: all passed\n", fails);
    return fails != 0;
}
