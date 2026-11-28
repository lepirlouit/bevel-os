// Mines for Bevel OS: find the mines on a grid without stepping on one.
// Mouse: left button opens a square, right button marks it with a flag; a left click on an open
// number whose flags are all placed opens its neighbours. Keyboard: arrows move, Space or Enter
// opens, Ctrl or F flags, 1 / 2 / 3 pick the board size, N or F2 starts again, Esc leaves.
// On the Fri3d badge in keys mode: joystick moves, B (Space) opens, A (Ctrl) flags.
// The first square opened is never a mine. Fits the badge's 296x240 panel.
#include "bevel.h"

#define CELL 16
#define TOP 26
#define CW 256                 // canvas: the widest board is 16 x 10
#define CH (TOP + 10 * CELL)
#define MAXW 16
#define MAXH 10

#define C_FACE  BV_RGB(2, 2, 2)
#define C_OPEN  BV_RGB(3, 3, 3)
#define C_LINE  BV_RGB(2, 2, 2)
#define C_BLACK BV_RGB(0, 0, 0)
#define C_RED   BV_RGB(3, 0, 0)
#define C_YEL   BV_RGB(3, 3, 0)
#define C_LCD   BV_RGB(1, 0, 0)

static const bevel_api_t *os;
static const struct { int w, h, mines; const char *name; } s_levels[3] = {
    {9, 9, 10, "Small"}, {12, 10, 19, "Medium"}, {16, 10, 30, "Large"}};
static int level = 0, gw, gh, nmines;
static int ox, oy;                      // top-left of the board on the canvas
static uint8_t mine[MAXH][MAXW], open_[MAXH][MAXW], flag[MAXH][MAXW], adj[MAXH][MAXW];
static int placed, state;               // state: 0 playing, 1 won, 2 lost
static int cx, cy, show_cursor;
static int nflags, nopen, boom_x = -1, boom_y = -1;
static uint32_t t_start, t_end;

static const uint8_t num_color[9] = {0, BV_RGB(0, 0, 3), BV_RGB(0, 2, 0), BV_RGB(3, 0, 0), BV_RGB(0, 0, 2),
                                     BV_RGB(2, 0, 0), BV_RGB(0, 2, 2), BV_RGB(0, 0, 0), BV_RGB(1, 1, 1)};

static void draw_flag(int x, int y)
{
    os->fill(x + 8, y + 3, 2, 9, C_BLACK);          // pole
    os->fill(x + 5, y + 12, 8, 2, C_BLACK);         // foot
    for (int r = 0; r < 7; r++) {                   // pennant pointing left
        int w = 5 - (r < 3 ? 3 - r : r - 3);
        os->fill(x + 8 - w, y + 3 + r, w, 1, C_RED);
    }
}

static void draw_mine(int x, int y)
{
    os->fill(x + 5, y + 4, 6, 8, C_BLACK);
    os->fill(x + 4, y + 5, 8, 6, C_BLACK);
    os->fill(x + 7, y + 2, 2, 12, C_BLACK);
    os->fill(x + 2, y + 7, 12, 2, C_BLACK);
    os->fill(x + 6, y + 6, 2, 2, BV_RGB(3, 3, 3));  // shine
}

static void cell(int i, int j)
{
    int x = ox + i * CELL, y = oy + j * CELL;
    if (open_[j][i] || (state == 2 && mine[j][i] && !flag[j][i])) {
        os->fill(x, y, CELL, CELL, (i == boom_x && j == boom_y) ? C_RED : C_OPEN);
        os->fill(x, y, CELL, 1, C_LINE);
        os->fill(x, y, 1, CELL, C_LINE);
        if (mine[j][i]) draw_mine(x, y);
        else if (adj[j][i]) {
            char s[2] = {(char)('0' + adj[j][i]), 0};
            os->text(x + (CELL - os->text_width(s, BV_FONT_BOLD)) / 2, y + 2, s, BV_FONT_BOLD, num_color[adj[j][i]]);
        }
    } else {
        os->fill(x, y, CELL, CELL, C_FACE);
        os->bevel(x, y, CELL, CELL, 1);
        if (flag[j][i]) {
            draw_flag(x, y);
            if (state == 2 && !mine[j][i]) { os->line(x + 2, y + 2, x + 13, y + 13, C_BLACK); os->line(x + 13, y + 2, x + 2, y + 13, C_BLACK); }
        }
    }
    if (show_cursor && i == cx && j == cy && state == 0) os->frame(x + 1, y + 1, CELL - 2, CELL - 2, C_YEL);
    os->flush_rect(x, y, CELL, CELL);
}

static void counter(int x, int v)
{
    char s[8];
    if (v < 0) v = 0;
    if (v > 999) v = 999;
    s[0] = '0' + v / 100; s[1] = '0' + v / 10 % 10; s[2] = '0' + v % 10; s[3] = 0;
    os->fill(x, 4, 34, 18, C_LCD);
    os->bevel(x, 4, 34, 18, 0);
    os->text(x + (34 - os->text_width(s, BV_FONT_MONO)) / 2, 6, s, BV_FONT_MONO, C_RED);
}

static int elapsed(void)
{
    if (!placed) return 0;
    uint32_t end = state ? t_end : os->ticks_ms();
    return (int)((end - t_start) / 1000);
}

static void face(void)
{
    int x = CW / 2 - 11, y = 2;
    os->fill(x, y, 22, 22, C_FACE);
    os->bevel(x, y, 22, 22, 1);
    os->fill(x + 5, y + 4, 12, 14, C_YEL);
    os->fill(x + 4, y + 5, 14, 12, C_YEL);
    if (state == 2) {               // crossed eyes
        os->line(x + 7, y + 7, x + 9, y + 9, C_BLACK); os->line(x + 9, y + 7, x + 7, y + 9, C_BLACK);
        os->line(x + 12, y + 7, x + 14, y + 9, C_BLACK); os->line(x + 14, y + 7, x + 12, y + 9, C_BLACK);
        os->fill(x + 8, y + 13, 6, 1, C_BLACK);
    } else if (state == 1) {        // sunglasses
        os->fill(x + 6, y + 7, 10, 3, C_BLACK);
        os->fill(x + 8, y + 13, 6, 1, C_BLACK); os->pixel(x + 7, y + 12, C_BLACK); os->pixel(x + 14, y + 12, C_BLACK);
    } else {
        os->fill(x + 8, y + 7, 2, 2, C_BLACK); os->fill(x + 12, y + 7, 2, 2, C_BLACK);
        os->fill(x + 8, y + 13, 6, 1, C_BLACK); os->pixel(x + 7, y + 12, C_BLACK); os->pixel(x + 14, y + 12, C_BLACK);
    }
    os->flush_rect(x, y, 22, 22);
}

static void header(void)
{
    os->fill(0, 0, CW, TOP, C_FACE);
    counter(4, nmines - nflags);
    counter(CW - 38, elapsed());
    os->text(44, 7, s_levels[level].name, BV_FONT_UI, C_BLACK);
    face();
    os->flush_rect(0, 0, CW, TOP);
}

static void new_game(void)
{
    gw = s_levels[level].w; gh = s_levels[level].h; nmines = s_levels[level].mines;
    ox = (CW - gw * CELL) / 2; oy = TOP;
    for (int j = 0; j < MAXH; j++) for (int i = 0; i < MAXW; i++) mine[j][i] = open_[j][i] = flag[j][i] = adj[j][i] = 0;
    placed = 0; state = 0; nflags = 0; nopen = 0; boom_x = boom_y = -1;
    if (cx >= gw) cx = gw - 1;
    if (cy >= gh) cy = gh - 1;
    os->clear(C_FACE);
    header();
    for (int j = 0; j < gh; j++) for (int i = 0; i < gw; i++) cell(i, j);
    os->flush();
}

// mines go in after the first click, away from it and its neighbours
static void place(int sx, int sy)
{
    int n = 0;
    while (n < nmines) {
        int i = os->random() % gw, j = os->random() % gh;
        if (mine[j][i] || (i >= sx - 1 && i <= sx + 1 && j >= sy - 1 && j <= sy + 1)) continue;
        mine[j][i] = 1;
        n++;
    }
    for (int j = 0; j < gh; j++)
        for (int i = 0; i < gw; i++) {
            int c = 0;
            for (int dj = -1; dj <= 1; dj++)
                for (int di = -1; di <= 1; di++) {
                    int a = i + di, b = j + dj;
                    if (a >= 0 && b >= 0 && a < gw && b < gh && mine[b][a]) c++;
                }
            adj[j][i] = c;
        }
    placed = 1;
    t_start = os->ticks_ms();
}

static void finish(int won)
{
    state = won ? 1 : 2;
    t_end = os->ticks_ms();
    for (int j = 0; j < gh; j++)
        for (int i = 0; i < gw; i++) {
            if (won && mine[j][i] && !flag[j][i]) { flag[j][i] = 1; nflags++; }
            cell(i, j);
        }
    header();
}

// open one square; empty squares open their neighbours (iteratively, no deep recursion)
static void open_at(int i, int j)
{
    static uint8_t stack[MAXW * MAXH][2];
    int sp = 0;
    if (open_[j][i] || flag[j][i]) return;
    if (mine[j][i]) { boom_x = i; boom_y = j; open_[j][i] = 1; finish(0); return; }
    stack[sp][0] = i; stack[sp][1] = j; sp++;
    open_[j][i] = 1; nopen++;
    while (sp) {
        sp--;
        int a = stack[sp][0], b = stack[sp][1];
        cell(a, b);
        if (adj[b][a]) continue;
        for (int dj = -1; dj <= 1; dj++)
            for (int di = -1; di <= 1; di++) {
                int x = a + di, y = b + dj;
                if (x < 0 || y < 0 || x >= gw || y >= gh || open_[y][x] || flag[y][x] || mine[y][x]) continue;
                open_[y][x] = 1; nopen++;
                stack[sp][0] = x; stack[sp][1] = y; sp++;
            }
    }
    if (nopen == gw * gh - nmines) finish(1);
}

static void reveal(int i, int j)
{
    if (state) return;
    if (!placed) place(i, j);
    if (open_[j][i] && adj[j][i]) {
        // chord: all flags around are placed, open the rest
        int f = 0;
        for (int dj = -1; dj <= 1; dj++)
            for (int di = -1; di <= 1; di++) {
                int x = i + di, y = j + dj;
                if (x >= 0 && y >= 0 && x < gw && y < gh && flag[y][x]) f++;
            }
        if (f != adj[j][i]) return;
        for (int dj = -1; dj <= 1 && !state; dj++)
            for (int di = -1; di <= 1 && !state; di++) {
                int x = i + di, y = j + dj;
                if (x >= 0 && y >= 0 && x < gw && y < gh) open_at(x, y);
            }
        return;
    }
    open_at(i, j);
}

static void toggle_flag(int i, int j)
{
    if (state || open_[j][i]) return;
    flag[j][i] = !flag[j][i];
    nflags += flag[j][i] ? 1 : -1;
    cell(i, j);
    counter(4, nmines - nflags);
    os->flush_rect(4, 4, 34, 18);
}

static void move_cursor(int dx, int dy)
{
    int px = cx, py = cy;
    show_cursor = 1;
    cx = (cx + dx + gw) % gw;
    cy = (cy + dy + gh) % gh;
    cell(px, py);
    cell(cx, cy);
}

int app_main(const bevel_api_t *api, const char *arg)
{
    os = api;
    if (os->win_open("Mines", CW, CH) != 0) return 1;
    new_game();
    int last_sec = -1;
    for (;;) {
        bv_event_t e;
        if (!os->event(&e, 250)) {
            if (placed && !state && elapsed() != last_sec) {
                last_sec = elapsed();
                counter(CW - 38, last_sec);
                os->flush_rect(CW - 38, 4, 34, 18);
            }
            continue;
        }
        if (e.type == BV_CLOSE) return 0;
        if (e.type == BV_MOUSE_DOWN) {
            int i = (e.x - ox) / CELL, j = (e.y - oy) / CELL;
            if (e.y < TOP) {
                if (e.x >= CW / 2 - 11 && e.x < CW / 2 + 11) new_game();
                else if (e.x >= 40 && e.x < CW / 2 - 14) { level = (level + 1) % 3; new_game(); }
                continue;
            }
            if (e.x < ox || i < 0 || j < 0 || i >= gw || j >= gh) continue;
            if (show_cursor) { show_cursor = 0; cell(cx, cy); }
            cx = i; cy = j;
            if (e.button == 2) toggle_flag(i, j);
            else reveal(i, j);
            continue;
        }
        if (e.type != BV_KEY_DOWN) continue;
        switch (e.key) {
        case BV_K_RIGHT: move_cursor(1, 0); break;
        case BV_K_LEFT: move_cursor(-1, 0); break;
        case BV_K_DOWN: move_cursor(0, 1); break;
        case BV_K_UP: move_cursor(0, -1); break;
        case BV_K_SPACE: case BV_K_ENTER: if (!e.repeat) { show_cursor = 1; reveal(cx, cy); cell(cx, cy); } break;
        case 0xE0: case 0xE4: case 0x09: if (!e.repeat) { show_cursor = 1; toggle_flag(cx, cy); } break;  // Ctrl, F
        case BV_K_N: case 0x3B: new_game(); break;                                                    // N, F2
        case 0x1E: case 0x1F: case 0x20: level = e.key - 0x1E; new_game(); break;                     // 1 2 3
        case BV_K_ESC: return 0;
        }
    }
}
