// Simon: repeat the growing sequence of colours. The classic game has four pads in a diamond
// (green, red, blue, yellow); the six-colour game adds orange and purple, like the Communicator's
// colour buttons. Played with the joystick (switched to arrow keys while the game is open) plus
// A (orange) and B (purple), the pointer, the arrow keys or WASD plus Q and E, or the Communicator's
// colour buttons (F1 red, F2 orange, F3 yellow, F4 green, F5 blue, F6 purple). Between games A,
// the 4 and 6 keys or a click on the mode line choose four or six colours. Each pad has its tone
// on the buzzer and lights the badge's five LEDs and the Communicator's LED in its colour.
#include <stdio.h>
#include <stdlib.h>
#include "apps.h"
#include "os.h"
#include "badge_hw.h"
#include "esp_timer.h"
#include "esp_random.h"

void badge_comm_led(uint8_t r, uint8_t g, uint8_t b);   // badge_input.c
void badge_comm_led_idle(void);
bool badge_joy_keys(void);
void badge_joy_set_keys(bool keys);

#define BEST_FILE DISK_ROOT "/System/simon.dat"
#define MAXSEQ 100
#define ALL 6                                     // light every pad (game over)

enum { P_GREEN, P_RED, P_BLUE, P_YELLOW, P_ORANGE, P_PURPLE };   // top, right, bottom, left, corners
static const struct {
    uint8_t on, off;                              // RGB222 lit and dim
    uint8_t r, g, b;                              // LEDs
    int hz;                                       // the original game's tones
    int x, y;                                     // pad position on the canvas
} s_pad[6] = {
    {RGB222(0, 3, 0), RGB222(0, 1, 0), 0x00, 0xff, 0x00, 415, 110, 22},
    {RGB222(3, 0, 0), RGB222(1, 0, 0), 0xff, 0x00, 0x00, 310, 180, 70},
    {RGB222(0, 1, 3), RGB222(0, 0, 1), 0x00, 0x00, 0xff, 209, 110, 118},
    {RGB222(3, 3, 0), RGB222(1, 1, 0), 0xff, 0xc0, 0x00, 252, 40, 70},
    {RGB222(3, 2, 0), RGB222(2, 1, 0), 0xff, 0x2c, 0x00, 349, 200, 22},
    {RGB222(2, 0, 3), RGB222(1, 0, 1), 0x80, 0x00, 0x80, 466, 20, 22},
};
#define PW 64
#define PH 44

enum { S_IDLE, S_SHOW, S_INPUT, S_NEXT, S_OVER };
static window_t *s_win;
static widget_t *s_cv;
static int s_timer;
static int s_state, s_lit = -1, s_len, s_pos;
static int s_colours = 4;                         // 4 or 6
static int s_best[2];                             // four colours, six colours
static uint8_t s_seq[MAXSEQ];
static int64_t s_due;                             // ms: next step of the state
static int64_t s_off;                             // ms: when the lit pad goes dark
static int64_t s_calm;                            // ms: arrows count from then on (see app_simon)
static bool s_old_keys;
static uint8_t s_old_led[HW_LEDS][3];

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

static void light(int p, int ms)
{
    s_lit = p;
    s_off = p < 0 ? 0 : now_ms() + ms;
    uint8_t r = 0, g = 0, b = 0;
    if (p >= 0 && p < 6) { r = s_pad[p].r; g = s_pad[p].g; b = s_pad[p].b; hw_beep(s_pad[p].hz, ms); }
    else if (p == ALL) { r = 0xff; g = 0x20; b = 0x20; hw_beep(110, ms); }
    for (int i = 0; i < HW_LEDS; i++) hw_led_set(i, r, g, b);
    hw_led_show();
    if (p >= 0) badge_comm_led(r, g, b); else badge_comm_led(0, 0, 0);
    ui_invalidate(s_cv);
}

static int show_ms(void) { int t = 420 - 15 * s_len; return t < 180 ? 180 : t; }

static void start(void)
{
    s_len = 0;
    for (int i = 0; i < MAXSEQ; i++) s_seq[i] = esp_random() % s_colours;
    s_state = S_NEXT;
    s_due = now_ms() + 400;
    ui_invalidate(s_cv);
}

static void game_over(void)
{
    s_state = S_OVER;
    light(ALL, 700);
    s_due = now_ms() + 1200;
    int *best = &s_best[s_colours == 6];
    if (s_len - 1 > *best) {
        *best = s_len - 1;
        FILE *f = fopen(BEST_FILE, "w");
        if (f) { fprintf(f, "%d %d\n", s_best[0], s_best[1]); fclose(f); }
    }
}

static bool idle(void) { return s_state == S_IDLE || s_state == S_OVER; }

static void set_colours(int n)
{
    if (!idle() || n == s_colours) return;
    s_colours = n;
    s_len = 0;
    ui_invalidate(s_cv);
}

static void press(int p)
{
    if (p >= s_colours || now_ms() < s_calm) return;
    if (idle()) { start(); return; }
    if (s_state != S_INPUT) return;
    if (p != s_seq[s_pos]) { game_over(); return; }
    light(p, 250);
    if (++s_pos == s_len) {
        if (s_len == MAXSEQ) { game_over(); return; }   // a perfect game ends with a fanfare too
        s_state = S_NEXT;
        s_due = now_ms() + 800;
    }
}

static void tick(void *arg)
{
    int64_t t = now_ms();
    if (s_lit >= 0 && t >= s_off) light(-1, 0);
    if (t < s_due) return;
    switch (s_state) {
    case S_NEXT:                                  // the sequence grows by one, then is shown
        s_len++;
        s_pos = 0;
        s_state = S_SHOW;
        s_due = t;
        ui_invalidate(s_cv);
        break;
    case S_SHOW:
        if (s_lit >= 0) return;
        if (s_pos < s_len) {
            light(s_seq[s_pos++], show_ms());
            s_due = t + show_ms() + 120;
        } else {
            s_state = S_INPUT;
            s_pos = 0;
            ui_invalidate(s_cv);
        }
        break;
    case S_OVER:
        s_state = S_IDLE;
        ui_invalidate(s_cv);
        break;
    }
}

// ---------------------------------------------------------------- drawing and input

static void paint(widget_t *w, gfx_t *g)
{
    gfx_fill(g, 0, 0, w->r.w, w->r.h, C_BLACK);
    for (int p = 0; p < s_colours; p++) {
        bool on = s_lit == p || s_lit == ALL;
        gfx_fill(g, s_pad[p].x, s_pad[p].y, PW, PH, on ? s_pad[p].on : s_pad[p].off);
        gfx_frame(g, s_pad[p].x, s_pad[p].y, PW, PH, on ? C_WHITE : C_DKGREY);
    }
    char t[48];
    int score = s_state == S_INPUT || s_state == S_SHOW ? s_len - 1 : s_state == S_OVER ? s_len - 1 : s_len > 0 ? s_len - 1 : 0;
    if (score < 0) score = 0;
    snprintf(t, sizeof(t), "Score %d", score);
    gfx_text(g, 6, 4, t, -1, FONT_UI_BOLD, C_WHITE);
    snprintf(t, sizeof(t), "Best %d", s_best[s_colours == 6]);
    gfx_text(g, w->r.w - 6 - gfx_text_w(t, -1, FONT_UI), 4, t, -1, FONT_UI, C_GREY);
    const char *msg = s_state == S_IDLE ? (s_len ? "Game over. Y or B: again" : "Y or B starts, A: colours")
                    : s_state == S_SHOW ? "Watch..."
                    : s_state == S_INPUT ? "Your turn"
                    : s_state == S_OVER ? "Wrong colour!" : "Well done";
    gfx_text(g, (w->r.w - gfx_text_w(msg, -1, FONT_UI)) / 2, w->r.h - 18, msg, -1, FONT_UI, C_WHITE);
    if (idle()) {                                 // the mode line, between games only
        snprintf(t, sizeof(t), "%d colours (A: %d)", s_colours, s_colours == 4 ? 6 : 4);
        gfx_text(g, (w->r.w - gfx_text_w(t, -1, FONT_UI)) / 2, 4, t, -1, FONT_UI, C_GREY);
    }
}

static bool key(widget_t *w, const event_t *e)
{
    if (!e->down) return false;
    if (e->key >= K_F1 && e->key <= K_F6) {       // colour buttons: never launch programs here
        if (!e->repeat) {
            static const int8_t f[6] = {P_RED, P_ORANGE, P_YELLOW, P_GREEN, P_BLUE, P_PURPLE};
            press(f[e->key - K_F1]);
        }
        return true;
    }
    if (e->repeat) return false;
    switch (e->key) {
    // the joystick and the arrows only play: between games they do nothing, so a twitch of the
    // stick cannot start one
    case K_UP: case K_W: if (!idle()) press(P_GREEN); return true;
    case K_RIGHT: case K_D: if (!idle()) press(P_RED); return true;
    case K_DOWN: case K_S: if (!idle()) press(P_BLUE); return true;
    case K_LEFT: case K_A: if (!idle()) press(P_YELLOW); return true;
    case K_Q: press(P_ORANGE); return true;
    case K_E: press(P_PURPLE); return true;
    case K_LCTRL: case K_RCTRL:                   // badge A (arrow-key mode): orange, or the mode
        if (idle()) set_colours(s_colours == 4 ? 6 : 4); else press(P_ORANGE);
        return true;
    case K_SPACE:                                 // badge B: purple, or start
        if (idle()) start(); else press(P_PURPLE);
        return true;
    case K_4: set_colours(4); return true;
    case K_6: set_colours(6); return true;
    case K_ENTER: if (idle()) start(); return true;
    case K_ESC: wm_close(s_win); return true;
    }
    return false;
}

static void mouse(widget_t *w, int type, int x, int y, int btn, int clicks)
{
    if (type != EV_MOUSE_DOWN) return;
    if (idle() && y < 20 && x > 70 && x < w->r.w - 70) { set_colours(s_colours == 4 ? 6 : 4); return; }
    for (int p = 0; p < s_colours; p++)
        if (x >= s_pad[p].x && x < s_pad[p].x + PW && y >= s_pad[p].y && y < s_pad[p].y + PH) { press(p); return; }
}

static const canvas_ops_t ops = {paint, key, mouse};

static void on_destroy(window_t *w)
{
    timer_del(s_timer);
    for (int i = 0; i < HW_LEDS; i++) hw_led_set(i, s_old_led[i][0], s_old_led[i][1], s_old_led[i][2]);
    hw_led_show();
    badge_comm_led_idle();
    badge_joy_set_keys(s_old_keys);
    s_win = NULL;
}

void app_simon(const char *arg)
{
    if (s_win) { wm_activate(s_win); return; }
    FILE *f = fopen(BEST_FILE, "r");
    s_best[0] = s_best[1] = 0;
    if (f) { if (fscanf(f, "%d %d", &s_best[0], &s_best[1]) < 1) s_best[0] = 0; fclose(f); }
    for (int i = 0; i < 2; i++) if (s_best[i] < 0 || s_best[i] > MAXSEQ) s_best[i] = 0;
    for (int i = 0; i < HW_LEDS; i++) hw_led_get(i, &s_old_led[i][0], &s_old_led[i][1], &s_old_led[i][2]);
    s_old_keys = badge_joy_keys();
    badge_joy_set_keys(true);                     // the joystick plays the four pads
    s_calm = now_ms() + 600;                      // switching it can send one stray arrow

    window_t *w = wm_create("Simon", 284, 186, 0);
    w->icon = &icon16_game;
    s_win = w;
    s_cv = ui_canvas(w, 0, 0, 284, 186, &ops, true);
    w->focus = s_cv;
    w->on_destroy = on_destroy;
    s_state = S_IDLE; s_len = 0; s_lit = -1; s_due = 0;
    s_timer = timer_add(20, true, tick, NULL);
    wm_show(w);
}
