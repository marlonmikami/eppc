/* Recorder round trip (pad_script.c): feed made-up buttons and stick positions
 * to pad_record frame by frame, then replay the written recording with
 * pad_script_buttons / pad_script_sticks and compare, frame by frame.
 * Game-neutral. Built with the program (CMake target pad_record_test); run it in
 * an empty folder (it writes recordings\recording_0.txt there); exit code 0 = exact.
 */
#include <windows.h>
static SHORT g_f9;
#define GetAsyncKeyState(vk) ((vk) == VK_F9 ? g_f9 : 0)
#include "../runtime/src/pad_script.c"

/* the stubs pad_script.c needs from the runtime */
void (*ep_log_hook)(const char *, const char *);
void ep_log(const char *chan, const char *fmt, ...) { (void)chan; (void)fmt; }
double host_seconds(void) { return 0; }
int mc_copy_saves(const char *dir) { (void)dir; return 1; }

/* the made-up player: frame n -> buttons and sticks */
static void player(int n, uint32_t *b, uint8_t st[4]) {
    *b = 0;
    st[0] = st[1] = st[2] = st[3] = 128;
    if (n >= 30 && n < 42) *b |= 1u << B_CROSS;                 /* a press */
    if (n >= 60 && n < 200) {                                     /* walk: half right, easing down */
        st[0] = (uint8_t)(128 + 60);
        st[1] = (uint8_t)(128 + (n - 60) / 3);
    }
    if (n >= 100 && n < 160) *b |= 1u << B_SQUARE;               /* a long hold while walking */
    if (n >= 110 && n < 113) *b |= 1u << B_CROSS;                 /* taps during that hold */
    if (n >= 116 && n < 119) *b |= 1u << B_CROSS;
    if (n >= 120 && n < 125) *b |= 1u << B_CIRCLE;               /* overlapping press */
    if (n >= 250 && n < 260) { st[2] = 20; st[3] = 128; }        /* right stick flick */
    if (n >= 300 && n < 304) *b |= 1u << B_UP;
    /* keyboard style: left held, right tapped twice meanwhile (the second tap
     * used to overwrite the first: two identical lines) */
    if (n >= 320 && n < 360) *b |= 1u << B_LEFT;
    if ((n >= 325 && n < 330) || (n >= 335 && n < 345)) *b |= 1u << B_RIGHT;
}

/* a shot (F12) at frame 330, while left is held */
static int shot_at(int n) { return n == 330; }

int main(void) {
    const int frames = 400;
    /* record: F9 at frame 1, again at the end */
    for (int n = 0; n <= frames; n++) {
        uint32_t b; uint8_t st[4];
        player(n, &b, st);
        g_f9 = (n == 1 || n == frames) ? (SHORT)0x8000 : 0;
        if (shot_at(n)) g_record_shot = 1;
        pad_record(b, st, n / 60.0, 1);
    }
    /* replay */
    _putenv("EP_PAD_SCRIPT=recordings\\recording_0.txt");
    script_parse();
    int bad = 0, stick_off = 0, shots_bad = 0;
    for (int n = 2; n < frames; n++) {
        uint32_t b, rb; uint8_t st[4], rs[4] = {128, 128, 128, 128};
        player(n, &b, st);
        rb = pad_script_buttons(n / 60.0 + 1e-9) & 0xFFFF;
        pad_script_sticks(rs);
        if (g_shot_request != shot_at(n)) shots_bad++;
        g_shot_request = 0;
        for (int k = 0; k < 4; k++) {
            int d = rs[k] - st[k];
            if (d < -8 || d > 8) stick_off++;
        }
        if (rb != b) bad++;
        if ((rb != b) && bad < 5) printf("frame %d: buttons %04x, replay %04x\n", n, b, rb);
    }
    printf("%d steps; frames with other buttons: %d; stick values off by more than 8: %d; shots off: %d\n",
           g_nscript, bad, stick_off, shots_bad);
    return bad || stick_off || shots_bad;
}
