// Campfire Pinball for Bevel OS: an original pinball table, a night in the woods around a fire.
//
// Left flipper: B (Space), Left arrow or Z. Right flipper: A (Ctrl), Right arrow or /.
// (On the badge B is the left button and A the right one.)
// Plunger: hold Y (Enter) or Down arrow, release to launch. N or F2: new game, P: pause, Esc: leave.
// On the Fri3d badge A and B are the flippers in either joystick mode (in pointer mode they are the
// mouse buttons, which work as flippers too) and Y is the plunger.
//
// Three fire bumpers, two slingshots, three lanes at the top (light all three: the bonus multiplier
// goes up) and three tent targets on the right (all three: 5000). Three balls; the best score is
// kept on the drive. Physics: gravity, wall and bumper bounces, flippers that hand their speed to
// the ball, 4 steps per frame at 60 frames per second. Only the areas that change are flushed.
#include <stdbool.h>
#include "bevel.h"

#define CW 288
#define CH 186
#define TW 160                    // the table is the left part of the canvas
#define BALL_R 3.0f
#define GRAVITY 300.0f
#define MAX_SPEED 650.0f
#define STEPS 4
#define DT (1.0f / 60 / STEPS)

#define C_NIGHT  BV_RGB(0, 0, 1)
#define C_GRASS  BV_RGB(0, 1, 0)
#define C_WALL   BV_RGB(2, 2, 3)
#define C_FIRE   BV_RGB(3, 1, 0)
#define C_FLAME  BV_RGB(3, 3, 0)
#define C_FLIP   BV_RGB(3, 3, 3)
#define C_FLIP2  BV_RGB(3, 0, 0)
#define C_BALL   BV_RGB(3, 3, 3)
#define C_BALL2  BV_RGB(2, 2, 2)
#define C_OFF    BV_RGB(1, 1, 1)
#define C_LIT    BV_RGB(3, 3, 0)
#define C_TENT   BV_RGB(1, 2, 0)
#define C_TENTL  BV_RGB(3, 2, 0)
#define C_PANEL  BV_RGB(0, 0, 1)
#define C_TEXT   BV_RGB(3, 3, 3)
#define C_DIM    BV_RGB(1, 2, 3)

static const bevel_api_t *os;
static uint8_t *cv;              // canvas, CW x CH
static uint8_t s_bg[TW * CH];    // static table picture

static float fsqrt(float v)
{
    if (v <= 0) return 0;
    union { float f; int32_t i; } u = {v};
    u.i = 0x1fbd1df5 + (u.i >> 1);           // first guess, then Newton
    float r = u.f;
    r = 0.5f * (r + v / r);
    r = 0.5f * (r + v / r);
    return 0.5f * (r + v / r);
}

// ---------------------------------------------------------------- table

typedef struct { float x0, y0, x1, y1; float bounce; float kick; } seg_t;
static const seg_t s_walls[] = {
    // outer wall and the arch at the top
    {6, 186, 6, 40, 0.5f, 0}, {6, 40, 20, 16, 0.5f, 0}, {20, 16, 50, 4, 0.5f, 0}, {50, 4, 110, 4, 0.5f, 0},
    {110, 4, 140, 16, 0.5f, 0}, {140, 16, 156, 40, 0.5f, 0}, {156, 40, 156, 186, 0.5f, 0},
    // plunger lane wall and the plunger's resting plate
    {142, 186, 142, 50, 0.4f, 0}, {142, 182, 156, 182, 0.2f, 0},
    // guides from the walls down to the flippers. They run on along the flipper's top surface, past
    // the pivot and at its resting slope: ending at the pivot left a small V between the guide and
    // the flipper's rounded end where a slow ball came to rest.
    {6, 140, 46, 163.3f, 0.3f, 0}, {142, 140, 102, 163.3f, 0.3f, 0},
    // slingshots: the long edge kicks
    {18, 116, 34, 144, 0.6f, 160}, {18, 116, 18, 136, 0.4f, 0}, {18, 136, 34, 144, 0.4f, 0},
    {130, 116, 114, 144, 0.6f, 160}, {130, 116, 130, 136, 0.4f, 0}, {130, 136, 114, 144, 0.4f, 0},
    // top lane guides
    {58, 12, 58, 26, 0.4f, 0}, {74, 12, 74, 26, 0.4f, 0}, {90, 12, 90, 26, 0.4f, 0}, {106, 12, 106, 26, 0.4f, 0},
};
#define NWALLS ((int)(sizeof(s_walls) / sizeof(s_walls[0])))

typedef struct { float x, y, r; } bumper_t;
static const bumper_t s_bump[3] = {{50, 52, 8}, {94, 52, 8}, {72, 80, 8}};
static int s_bump_flash[3];

// tent targets: short vertical segments on the right
static const float s_tent_x = 134, s_tent_y[3] = {66, 80, 94};
static bool s_tent[3];
static const float s_lane_x[3] = {66, 82, 98};
static bool s_lane[3];

// flippers
typedef struct { float px, py, len, rest, up, ang, w; bool left; } flipper_t;
static flipper_t s_flip[2] = {
    {42, 163, 25, 0.52f, -0.45f, 0.52f, 0, true},
    {106, 163, 25, 0.52f, -0.45f, 0.52f, 0, false},
};
static bool s_key_l, s_key_r, s_key_plunger;

// ball and game state
static float bx, by, bvx, bvy;
static bool s_in_play, s_on_plunger, s_paused, s_over;
static float s_power;
static int s_balls, s_mult, s_still_ms;
static uint32_t s_score, s_best;
static bool s_panel_dirty = true, s_full = true;   // s_full: flush the whole window next frame

static void flip_tip(const flipper_t *f, float *tx, float *ty)
{
    float a = f->ang;
    // small angle: cos/sin by series (angles stay within +-0.6 rad)
    float c = 1 - a * a / 2 + a * a * a * a / 24, s = a - a * a * a / 6 + a * a * a * a * a / 120;
    *tx = f->px + (f->left ? c : -c) * f->len;
    *ty = f->py + s * f->len;
}

// ---------------------------------------------------------------- drawing

static inline void px_set(int x, int y, uint8_t c) { if ((unsigned)x < CW && (unsigned)y < CH) cv[y * CW + x] = c; }

static void disc(uint8_t *buf, int stride, int cx, int cy, int r, uint8_t c)
{
    for (int y = -r; y <= r; y++)
        for (int x = -r; x <= r; x++)
            if (x * x + y * y <= r * r + r) {
                int X = cx + x, Y = cy + y;
                if (X >= 0 && X < stride && Y >= 0 && Y < CH) buf[Y * stride + X] = c;
            }
}

static void bg_line(int x0, int y0, int x1, int y1, uint8_t c)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y0 - y1 : y1 - y0;
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, e = dx + dy;
    for (;;) {
        for (int k = 0; k < 2; k++) if (x0 + k < TW && y0 < CH) s_bg[y0 * TW + x0 + k] = c;
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * e;
        if (e2 >= dy) { e += dy; x0 += sx; }
        if (e2 <= dx) { e += dx; y0 += sy; }
    }
}

static void build_bg(void)
{
    for (int y = 0; y < CH; y++)
        for (int x = 0; x < TW; x++) {
            uint8_t c = y > 150 ? C_GRASS : C_NIGHT;
            // a few stars, always the same
            uint32_t h = (uint32_t)(x * 73856093u ^ y * 19349663u);
            if (y < 110 && (h % 211) == 0) c = (h & 1) ? BV_RGB(2, 2, 2) : BV_RGB(3, 3, 2);
            s_bg[y * TW + x] = c;
        }
    // trees along the sides
    for (int i = 0; i < 6; i++) {
        int tx = i < 3 ? 10 : 136, ty = 52 + (i % 3) * 22;
        for (int k = 0; k < 9; k++) bg_line(tx - k / 2, ty + k, tx + k / 2, ty + k, BV_RGB(0, 2, 0));
    }
    for (int i = 0; i < NWALLS; i++)
        bg_line((int)s_walls[i].x0, (int)s_walls[i].y0, (int)s_walls[i].x1, (int)s_walls[i].y1,
                s_walls[i].kick > 0 ? C_FIRE : C_WALL);
    // the drain: a little stream
    for (int x = 62; x < 88; x++) s_bg[184 * TW + x] = BV_RGB(0, 1, 3);
}

static void draw_bumper(int i)
{
    const bumper_t *b = &s_bump[i];
    disc(cv, CW, (int)b->x, (int)b->y, (int)b->r, s_bump_flash[i] ? C_FLAME : C_FIRE);
    disc(cv, CW, (int)b->x, (int)b->y, (int)b->r - 3, s_bump_flash[i] ? C_FLIP : C_FLAME);
    // logs under the fire
    for (int k = -5; k <= 5; k++) { px_set((int)b->x + k, (int)b->y + 6 + (k & 1), BV_RGB(1, 0, 0)); }
}

static void draw_flipper(const flipper_t *f)
{
    float tx, ty;
    flip_tip(f, &tx, &ty);
    for (int t = -2; t <= 2; t++) {
        int o = t < 0 ? -t : t;
        os->line((int)f->px, (int)f->py + t, (int)tx, (int)ty + t / 2, o == 2 ? C_FLIP2 : C_FLIP);
    }
    disc(cv, CW, (int)f->px, (int)f->py, 3, C_FLIP2);
}

static void draw_table(void)
{
    for (int y = 0; y < CH; y++) for (int x = 0; x < TW; x++) cv[y * CW + x] = s_bg[y * TW + x];
    for (int i = 0; i < 3; i++) {
        draw_bumper(i);
        os->fill((int)s_lane_x[i] - 2, 30, 5, 3, s_lane[i] ? C_LIT : C_OFF);
        int ty = (int)s_tent_y[i];
        for (int k = 0; k < 6; k++) os->fill((int)s_tent_x - k, ty - 3 + k, 2 * k + 1, 1, s_tent[i] ? C_TENTL : C_TENT);
    }
    // plunger spring
    int py = 183 + (int)(s_power * 0.02f);
    os->fill(145, py, 8, 3, BV_RGB(3, 2, 0));
    draw_flipper(&s_flip[0]);
    draw_flipper(&s_flip[1]);
    if (s_in_play || s_on_plunger) {
        disc(cv, CW, (int)bx, (int)by, 3, C_BALL);
        px_set((int)bx - 1, (int)by - 1, BV_RGB(3, 3, 3));
        px_set((int)bx + 1, (int)by + 1, C_BALL2);
        px_set((int)bx + 2, (int)by, C_BALL2);
    }
    if (s_paused || s_over) {
        const char *m = s_over ? "Game over - N" : "Paused";
        int w = os->text_width(m, BV_FONT_BOLD);
        os->fill((TW - w) / 2 - 4, 120, w + 8, 16, C_PANEL);
        os->text((TW - w) / 2, 122, m, BV_FONT_BOLD, C_FLAME);
    }
}

static void put_num(char *s, uint32_t v)
{
    char d[12]; int n = 0;
    do { d[n++] = '0' + v % 10; v /= 10; } while (v);
    while (n) *s++ = d[--n];
    *s = 0;
}

static void draw_panel(void)
{
    char buf[24];
    os->fill(TW, 0, CW - TW, CH, C_PANEL);
    os->fill(TW, 0, 2, CH, C_WALL);
    os->text(TW + 8, 4, "Campfire", BV_FONT_BOLD, C_FLAME);
    os->text(TW + 8, 18, "Pinball", BV_FONT_BOLD, C_FIRE);
    os->text(TW + 8, 40, "Score", BV_FONT_UI, C_DIM);
    put_num(buf, s_score);
    os->text(TW + 8, 52, buf, BV_FONT_BOLD, C_TEXT);
    os->text(TW + 8, 70, "Ball", BV_FONT_UI, C_DIM);
    put_num(buf, (uint32_t)(s_balls > 0 ? 4 - s_balls : 3));
    os->text(TW + 50, 70, buf, BV_FONT_BOLD, C_TEXT);
    os->text(TW + 70, 70, "x", BV_FONT_UI, C_DIM);
    put_num(buf, (uint32_t)s_mult);
    os->text(TW + 78, 70, buf, BV_FONT_BOLD, C_FLAME);
    os->text(TW + 8, 88, "Best", BV_FONT_UI, C_DIM);
    put_num(buf, s_best);
    os->text(TW + 8, 100, buf, BV_FONT_BOLD, C_TEXT);
    os->text(TW + 8, 124, "B left  A right", BV_FONT_UI, C_DIM);
    os->text(TW + 8, 138, "Y  hold, launch", BV_FONT_UI, C_DIM);
    os->text(TW + 8, 152, "N new  P pause", BV_FONT_UI, C_DIM);
    os->text(TW + 8, 166, "Esc  quit", BV_FONT_UI, C_DIM);
}

// ---------------------------------------------------------------- game

static void add_score(uint32_t v) { s_score += v * (uint32_t)s_mult; s_panel_dirty = true; }

static void new_ball(void)
{
    bx = 149; by = 178; bvx = bvy = 0;
    s_on_plunger = true; s_in_play = false; s_power = 0;
}

static void new_game(void)
{
    s_score = 0; s_balls = 3; s_mult = 1; s_over = false; s_paused = false;
    for (int i = 0; i < 3; i++) { s_lane[i] = false; s_tent[i] = false; }
    new_ball();
    s_panel_dirty = true;
}

static void lose_ball(void)
{
    s_in_play = false;
    if (--s_balls <= 0) {
        s_over = true;
        if (s_score > s_best) { s_best = s_score; os->file_write("/System/pinball.dat", &s_best, sizeof(s_best)); }
    } else {
        s_mult = 1;
        new_ball();
    }
    s_panel_dirty = true;
}

// push the ball out of a segment (capsule of radius rad) and bounce; surf = surface velocity
static bool collide_seg(float x0, float y0, float x1, float y1, float rad, float bounce, float kick, float svx, float svy)
{
    float ex = x1 - x0, ey = y1 - y0, l2 = ex * ex + ey * ey;
    float t = l2 > 0 ? ((bx - x0) * ex + (by - y0) * ey) / l2 : 0;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    float cx = x0 + ex * t, cy = y0 + ey * t, dx = bx - cx, dy = by - cy, d2 = dx * dx + dy * dy;
    float min = BALL_R + rad;
    if (d2 >= min * min) return false;
    float d = fsqrt(d2);
    float nx, ny;
    if (d < 0.001f) { nx = -ey; ny = ex; float l = fsqrt(l2); nx /= l; ny /= l; d = 0; }
    else { nx = dx / d; ny = dy / d; }
    bx += nx * (min - d); by += ny * (min - d);
    float rvx = bvx - svx, rvy = bvy - svy, vn = rvx * nx + rvy * ny;
    if (vn < 0) {
        rvx -= (1 + bounce) * vn * nx;
        rvy -= (1 + bounce) * vn * ny;
        if (kick > 0 && vn < -30) { rvx += nx * kick; rvy += ny * kick; }
        bvx = rvx + svx; bvy = rvy + svy;
        return true;
    }
    return false;
}

static void step_flippers(float dt)
{
    for (int i = 0; i < 2; i++) {
        flipper_t *f = &s_flip[i];
        bool held = i == 0 ? s_key_l : s_key_r;
        float target = held ? f->up : f->rest, speed = held ? 28.0f : 14.0f;
        float old = f->ang;
        if (f->ang > target) { f->ang -= speed * dt; if (f->ang < target) f->ang = target; }
        else if (f->ang < target) { f->ang += speed * dt; if (f->ang > target) f->ang = target; }
        f->w = (f->ang - old) / dt;          // rad/s, negative while going up
    }
}

static void physics(float dt)
{
    step_flippers(dt);
    if (!s_in_play) return;
    bvy += GRAVITY * dt;
    bx += bvx * dt; by += bvy * dt;
    for (int i = 0; i < NWALLS; i++) {
        const seg_t *w = &s_walls[i];
        if (collide_seg(w->x0, w->y0, w->x1, w->y1, 0.5f, w->bounce, w->kick, 0, 0) && w->kick > 0) add_score(10);
    }
    for (int i = 0; i < 3; i++) {
        const bumper_t *b = &s_bump[i];
        float dx = bx - b->x, dy = by - b->y, d2 = dx * dx + dy * dy, min = b->r + BALL_R;
        if (d2 < min * min && d2 > 0.0001f) {
            float d = fsqrt(d2), nx = dx / d, ny = dy / d;
            bx = b->x + nx * min; by = b->y + ny * min;
            float vn = bvx * nx + bvy * ny;
            if (vn < 0) { bvx -= 1.6f * vn * nx; bvy -= 1.6f * vn * ny; }
            bvx += nx * 190; bvy += ny * 190;
            s_bump_flash[i] = 6;
            add_score(100);
        }
    }
    for (int i = 0; i < 3; i++)
        if (collide_seg(s_tent_x, s_tent_y[i] - 4, s_tent_x, s_tent_y[i] + 4, 1, 0.5f, 0, 0, 0) && !s_tent[i]) {
            s_tent[i] = true;
            add_score(500);
            if (s_tent[0] && s_tent[1] && s_tent[2]) { add_score(5000); s_tent[0] = s_tent[1] = s_tent[2] = false; }
        }
    for (int i = 0; i < 2; i++) {
        flipper_t *f = &s_flip[i];
        float tx, ty;
        flip_tip(f, &tx, &ty);
        // surface speed at the closest point: w x r (w is about the pivot, sign by side)
        float ex = tx - f->px, ey = ty - f->py, l2 = ex * ex + ey * ey;
        float t = ((bx - f->px) * ex + (by - f->py) * ey) / l2;
        if (t < 0) t = 0;
        if (t > 1) t = 1;
        float rx = ex * t, ry = ey * t, w = f->left ? f->w : -f->w;
        float svx = -w * ry, svy = w * rx;
        collide_seg(f->px, f->py, tx, ty, 2.5f, 0.3f, 0, svx, svy);
    }
    // top lanes
    if (by < 24)
        for (int i = 0; i < 3; i++)
            if (bx > s_lane_x[i] - 6 && bx < s_lane_x[i] + 6 && !s_lane[i]) {
                s_lane[i] = true;
                add_score(250);
                if (s_lane[0] && s_lane[1] && s_lane[2]) {
                    if (s_mult < 5) s_mult++;
                    s_lane[0] = s_lane[1] = s_lane[2] = false;
                    add_score(1000);
                }
            }
    float sp2 = bvx * bvx + bvy * bvy;
    if (sp2 > MAX_SPEED * MAX_SPEED) { float k = MAX_SPEED / fsqrt(sp2); bvx *= k; bvy *= k; }
    // back on the plunger, or down the drain
    if (bx > 142 && by > 172 && sp2 < 400) { new_ball(); return; }
    if (by > CH + 6) lose_ball();
}

static void launch(void)
{
    if (!s_on_plunger) return;
    s_on_plunger = false;
    s_in_play = true;
    bvx = 0;
    bvy = -(260 + s_power * 4.2f);
    s_power = 0;
}

static bool key(uint8_t k, bool down)
{
    switch (k) {
    case BV_K_SPACE: case BV_K_LEFT: case 0x1D: s_key_l = down; return true;             // Space (B), Left, Z
    case 0xE0: case 0xE4: case BV_K_RIGHT: case 0x38: s_key_r = down; return true;       // Ctrl (A), Right, /
    case BV_K_ENTER: case BV_K_DOWN:
        if (!down && s_key_plunger) launch();
        s_key_plunger = down;
        return true;
    }
    return false;
}

int app_main(const bevel_api_t *api, const char *arg)
{
    os = api;
    if (os->win_open("Campfire Pinball", CW, CH) != 0) return 1;
    int cw, ch;
    cv = os->canvas(&cw, &ch);
    if (!cv || cw < CW || ch < CH) return 1;
    if (os->file_read("/System/pinball.dat", &s_best, sizeof(s_best)) != sizeof(s_best)) s_best = 0;
    build_bg();
    new_game();
    draw_table();
    draw_panel();
    os->flush();
    s_panel_dirty = false;
    uint32_t next = os->ticks_ms();
    int ox = (int)bx, oy = (int)by;
    for (;;) {
        bv_event_t e;
        int wait = (int)(next - os->ticks_ms());
        if (wait < 0) wait = 0;
        while (os->event(&e, wait)) {
            wait = 0;
            if (e.type == BV_CLOSE) return 0;
            if (e.type == BV_KEY_DOWN || e.type == BV_KEY_UP) {
                bool down = e.type == BV_KEY_DOWN;
                if (e.repeat) continue;
                if (key(e.key, down)) continue;
                if (!down) continue;
                if (e.key == BV_K_ESC) return 0;
                if (e.key == BV_K_N || e.key == 0x3B) { new_game(); s_full = true; }
                if (e.key == BV_K_P && !s_over) s_paused = !s_paused;
            }
            if (e.type == BV_MOUSE_DOWN || e.type == BV_MOUSE_UP) {   // mouse buttons work as flippers too
                bool down = e.type == BV_MOUSE_DOWN;
                if (e.button == 2) s_key_l = down;     // B on the badge: the left flipper
                if (e.button == 1) s_key_r = down;     // A on the badge: the right flipper
            }
        }
        uint32_t now = os->ticks_ms();
        if ((int32_t)(now - next) < 0) continue;
        next += 16;
        if ((int32_t)(now - next) > 100) next = now + 16;   // fell behind: do not try to catch up

        if (!s_paused && !s_over) {
            if (s_on_plunger && s_key_plunger && s_power < 100) s_power += 2.5f;
            for (int k = 0; k < STEPS; k++) physics(DT);
            for (int i = 0; i < 3; i++) if (s_bump_flash[i]) s_bump_flash[i]--;
            // stopped somewhere for 2 s: a little nudge (not while a raised flipper holds the ball)
            if (s_in_play && bvx * bvx + bvy * bvy < 100 && !s_key_l && !s_key_r) {
                s_still_ms += 16;
                if (s_still_ms > 2000) { bvy = -120; bvx = bx < 74 ? 50 : -50; s_still_ms = 0; }
            } else s_still_ms = 0;
        }
        draw_table();
        // flush what may have changed: the ball's old and new places, the flippers, the lights
        int nx = (int)bx, ny = (int)by;
        int x0 = (ox < nx ? ox : nx) - 5, y0 = (oy < ny ? oy : ny) - 5;
        int x1 = (ox > nx ? ox : nx) + 6, y1 = (oy > ny ? oy : ny) + 6;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > TW) x1 = TW;
        if (y1 > CH) y1 = CH;
        if (x1 > x0 && y1 > y0) os->flush_rect(x0, y0, x1 - x0, y1 - y0);
        os->flush_rect(28, 140, 92, 46);          // both flippers
        os->flush_rect(40, 26, 76, 66);           // bumpers and lane lights
        os->flush_rect(126, 60, 18, 40);          // tents
        os->flush_rect(142, 176, 16, 10);         // plunger
        if (s_paused || s_over) os->flush_rect(0, 116, TW, 24);
        if (s_full) { draw_panel(); os->flush(); s_full = false; s_panel_dirty = false; }
        ox = nx; oy = ny;
        if (s_panel_dirty) { draw_panel(); os->flush_rect(TW, 0, CW - TW, CH); s_panel_dirty = false; }
    }
}
