// Solitaire for Bevel OS: Klondike, one card drawn at a time, unlimited passes through the stock.
// Build the four foundations up from Ace to King by suit; on the seven columns, cards go down in
// alternating colours and only a King may start an empty column.
//
// Mouse: click a card to pick it up (it is framed in yellow), then click where it should go; or
// drag it there. Right-click sends a card to its foundation. Click the stock to turn a card.
// Keyboard: Left/Right choose a pile, Up/Down choose how many cards of a column, Space or Enter
// picks up / puts down (or turns the stock), Ctrl sends the card to its foundation, N or F2
// deals again, Esc drops the selection or leaves. On the Fri3d badge in keys mode: joystick,
// B (Space), A (Ctrl). Sized for the badge's 296x240 panel.
#include "bevel.h"

#define CW 288
#define CH 186
#define CARD_W 36
#define CARD_H 44
#define COL_X(i) (4 + (i) * 40)
#define TOP_Y 4
#define TAB_Y 52
#define DOWN_OFF 3
#define UP_OFF_MAX 12

#define C_FELT   BV_RGB(0, 2, 0)
#define C_FELT_D BV_RGB(0, 1, 0)
#define C_WHITE  BV_RGB(3, 3, 3)
#define C_BLACK  BV_RGB(0, 0, 0)
#define C_RED    BV_RGB(3, 0, 0)
#define C_SEL    BV_RGB(3, 3, 0)
#define C_CUR    BV_RGB(0, 3, 3)

enum { P_STOCK = 0, P_WASTE = 1, P_F0 = 2, P_T0 = 6, NPILES = 13 };

static const bevel_api_t *os;
static uint8_t stock[52], waste[52], found[4][13], tab[7][20];
static int ns, nw, nf[4], nt[7], tab_up[7];    // tab_up: index of the first face-up card
static int sel_pile = -1, sel_idx;
static int cur = P_T0, cur_idx = -1, show_cur;
static int won;

#define SUIT(c) ((c) / 13)                    // 0 spades, 1 hearts, 2 diamonds, 3 clubs
#define RANK(c) ((c) % 13)                    // 0 = Ace .. 12 = King
#define RED(c) (SUIT(c) == 1 || SUIT(c) == 2)

static const char s_suits[4][7][8] = {
    {"...#...", "..###..", ".#####.", "#######", "#######", "...#...", "..###.."},
    {".##.##.", "#######", "#######", ".#####.", "..###..", "...#...", "......."},
    {"...#...", "..###..", ".#####.", "#######", ".#####.", "..###..", "...#..."},
    {"..###..", "..###..", "##.#.##", "#######", "##.#.##", "...#...", "..###.."},
};
static const char *const s_rank[13] = {"A", "2", "3", "4", "5", "6", "7", "8", "9", "10", "J", "Q", "K"};
static uint8_t s_back[CARD_W * CARD_H];

static void suit_glyph(int x, int y, int suit, int scale, int color)
{
    for (int j = 0; j < 7; j++)
        for (int i = 0; i < 7; i++)
            if (s_suits[suit][j][i] == '#') os->fill(x + i * scale, y + j * scale, scale, scale, color);
}

static void build_back(void)
{
    for (int y = 0; y < CARD_H; y++)
        for (int x = 0; x < CARD_W; x++) {
            uint8_t c = ((x + y) & 3) == 0 || ((x - y) & 3) == 0 ? BV_RGB(1, 1, 3) : BV_RGB(0, 0, 2);
            if (x < 3 || y < 3 || x >= CARD_W - 3 || y >= CARD_H - 3) c = C_WHITE;
            if (x == 0 || y == 0 || x == CARD_W - 1 || y == CARD_H - 1) c = C_BLACK;
            s_back[y * CARD_W + x] = c;
        }
    // rounded corners show the felt
    static const int corner[4][2] = {{0, 0}, {CARD_W - 1, 0}, {0, CARD_H - 1}, {CARD_W - 1, CARD_H - 1}};
    for (int k = 0; k < 4; k++) s_back[corner[k][1] * CARD_W + corner[k][0]] = 0xFF;
}

static void card_face(int x, int y, int c)
{
    int col = RED(c) ? C_RED : C_BLACK;
    os->fill(x + 1, y, CARD_W - 2, CARD_H, C_WHITE);
    os->fill(x, y + 1, CARD_W, CARD_H - 2, C_WHITE);
    os->frame(x, y, CARD_W, CARD_H, C_BLACK);
    os->pixel(x, y, C_FELT); os->pixel(x + CARD_W - 1, y, C_FELT);
    os->pixel(x, y + CARD_H - 1, C_FELT); os->pixel(x + CARD_W - 1, y + CARD_H - 1, C_FELT);
    int tw = os->text(x + 3, y + 1, s_rank[RANK(c)], BV_FONT_BOLD, col);
    suit_glyph(x + 5 + tw, y + 3, SUIT(c), 1, col);
    suit_glyph(x + (CARD_W - 14) / 2, y + 19, SUIT(c), 2, col);
    if (RANK(c) >= 10) {   // J, Q, K: the letter again in the bottom corner, framed
        int lw = os->text_width(s_rank[RANK(c)], BV_FONT_BOLD);
        os->text(x + CARD_W - 4 - lw, y + CARD_H - 15, s_rank[RANK(c)], BV_FONT_BOLD, col);
        os->frame(x + 3, y + 16, CARD_W - 6, CARD_H - 19, col);
    }
}

static void card_back(int x, int y) { os->blit(x, y, CARD_W, CARD_H, s_back); }

static void slot(int x, int y)
{
    os->frame(x, y, CARD_W, CARD_H, C_FELT_D);
    os->frame(x + 1, y + 1, CARD_W - 2, CARD_H - 2, C_FELT_D);
}

// vertical offset of card k in column t
static int up_off(int t)
{
    int nup = nt[t] - tab_up[t];
    if (nup <= 1) return UP_OFF_MAX;
    int avail = CH - TAB_Y - CARD_H - 2 - tab_up[t] * DOWN_OFF;
    int o = avail / (nup - 1);
    return o > UP_OFF_MAX ? UP_OFF_MAX : o;
}
static int card_y(int t, int k)
{
    if (k < tab_up[t]) return TAB_Y + k * DOWN_OFF;
    return TAB_Y + tab_up[t] * DOWN_OFF + (k - tab_up[t]) * up_off(t);
}

static void pile_xy(int p, int *x, int *y)
{
    if (p == P_STOCK) { *x = COL_X(0); *y = TOP_Y; }
    else if (p == P_WASTE) { *x = COL_X(1); *y = TOP_Y; }
    else if (p < P_T0) { *x = COL_X(3 + p - P_F0); *y = TOP_Y; }
    else { *x = COL_X(p - P_T0); *y = TAB_Y; }
}

static void highlight(int x, int y, int w, int h, int color)
{
    os->frame(x - 1, y - 1, w + 2, h + 2, color);
    os->frame(x, y, w, h, color);
}

static void redraw(void)
{
    os->clear(C_FELT);
    int x, y;
    pile_xy(P_STOCK, &x, &y);
    if (ns) card_back(x, y); else { slot(x, y); os->frame(x + 10, y + 14, 16, 16, C_FELT_D); }
    pile_xy(P_WASTE, &x, &y);
    if (nw) card_face(x, y, waste[nw - 1]); else slot(x, y);
    for (int f = 0; f < 4; f++) {
        pile_xy(P_F0 + f, &x, &y);
        if (nf[f]) card_face(x, y, found[f][nf[f] - 1]);
        else { slot(x, y); os->text(x + 13, y + 15, "A", BV_FONT_BOLD, C_FELT_D); }
    }
    for (int t = 0; t < 7; t++) {
        x = COL_X(t);
        if (!nt[t]) { slot(x, TAB_Y); continue; }
        for (int k = 0; k < nt[t]; k++) {
            if (k < tab_up[t]) card_back(x, card_y(t, k)); else card_face(x, card_y(t, k), tab[t][k]);
        }
    }
    // selection: the picked-up cards
    if (sel_pile >= 0) {
        pile_xy(sel_pile, &x, &y);
        if (sel_pile >= P_T0) {
            int t = sel_pile - P_T0;
            int y0 = card_y(t, sel_idx), y1 = card_y(t, nt[t] - 1) + CARD_H;
            highlight(x, y0, CARD_W, y1 - y0, C_SEL);
        } else highlight(x, y, CARD_W, CARD_H, C_SEL);
    }
    // keyboard cursor
    if (show_cur) {
        pile_xy(cur, &x, &y);
        if (cur >= P_T0 && nt[cur - P_T0]) {
            int t = cur - P_T0;
            int k = cur_idx < 0 || cur_idx >= nt[t] ? nt[t] - 1 : cur_idx;
            y = card_y(t, k);
            int h = (k == nt[t] - 1 ? CARD_H : card_y(t, k + 1) - y);
            os->frame(x + 2, y + 2, CARD_W - 4, h - 2 > 6 ? h - 2 : 6, C_CUR);
        } else os->frame(x + 2, y + 2, CARD_W - 4, CARD_H - 4, C_CUR);
    }
    if (won) {
        os->fill(CW / 2 - 70, 130, 140, 40, C_WHITE);
        os->frame(CW / 2 - 70, 130, 140, 40, C_BLACK);
        const char *m1 = "You won!", *m2 = "N: deal again";
        os->text(CW / 2 - os->text_width(m1, BV_FONT_BOLD) / 2, 135, m1, BV_FONT_BOLD, C_RED);
        os->text(CW / 2 - os->text_width(m2, BV_FONT_UI) / 2, 152, m2, BV_FONT_UI, C_BLACK);
    }
    os->flush();
}

static void deal(void)
{
    uint8_t d[52];
    for (int i = 0; i < 52; i++) d[i] = i;
    for (int i = 51; i > 0; i--) { int j = os->random() % (i + 1); uint8_t t = d[i]; d[i] = d[j]; d[j] = t; }
    int n = 0;
    for (int t = 0; t < 7; t++) {
        for (int k = 0; k <= t; k++) tab[t][k] = d[n++];
        nt[t] = t + 1;
        tab_up[t] = t;
    }
    ns = 0;
    while (n < 52) stock[ns++] = d[n++];
    nw = 0;
    for (int f = 0; f < 4; f++) nf[f] = 0;
    sel_pile = -1; won = 0; cur_idx = -1;
}

static void turn_stock(void)
{
    sel_pile = -1;
    if (ns) waste[nw++] = stock[--ns];
    else while (nw) stock[ns++] = waste[--nw];
}

// top card of a pile, or -1
static int top(int p)
{
    if (p == P_WASTE) return nw ? waste[nw - 1] : -1;
    if (p >= P_F0 && p < P_T0) return nf[p - P_F0] ? found[p - P_F0][nf[p - P_F0] - 1] : -1;
    if (p >= P_T0) { int t = p - P_T0; return nt[t] ? tab[t][nt[t] - 1] : -1; }
    return -1;
}

static void after_take(int p, int n)
{
    if (p == P_WASTE) nw -= n;
    else if (p < P_T0) nf[p - P_F0] -= n;
    else {
        int t = p - P_T0;
        nt[t] -= n;
        if (nt[t] && tab_up[t] >= nt[t]) tab_up[t] = nt[t] - 1;   // turn the card that is now on top
        if (!nt[t]) tab_up[t] = 0;
    }
}

static void check_won(void)
{
    won = nf[0] == 13 && nf[1] == 13 && nf[2] == 13 && nf[3] == 13;
}

// Move the cards from 'from' starting at 'idx' (tableau) or its top card onto 'to'.
static int try_move(int from, int idx, int to)
{
    if (to == from || to == P_STOCK || to == P_WASTE) return 0;
    int n, first;
    if (from >= P_T0) { int t = from - P_T0; n = nt[t] - idx; first = tab[t][idx]; }
    else { n = 1; first = top(from); }
    if (first < 0 || n <= 0) return 0;
    if (to < P_T0) {
        int f = to - P_F0;
        if (n != 1) return 0;
        if (nf[f] == 0 ? RANK(first) != 0 : (SUIT(found[f][0]) != SUIT(first) || RANK(first) != nf[f])) return 0;
        found[f][nf[f]++] = first;
        after_take(from, 1);
        check_won();
        return 1;
    }
    int t = to - P_T0, tc = top(to);
    if (tc < 0 ? RANK(first) != 12 : (RED(tc) == RED(first) || RANK(first) != RANK(tc) - 1)) return 0;
    if (nt[t] + n > 20) return 0;
    for (int k = 0; k < n; k++) {
        tab[t][nt[t]++] = from >= P_T0 ? tab[from - P_T0][idx + k] : first;
    }
    after_take(from, n);
    return 1;
}

static int to_foundation(int p)
{
    int c = top(p);
    if (c < 0 || p == P_STOCK || (p >= P_F0 && p < P_T0)) return 0;
    int idx = p >= P_T0 ? nt[p - P_T0] - 1 : 0;
    for (int f = 0; f < 4; f++) if (try_move(p, idx, P_F0 + f)) return 1;
    return 0;
}

static int selectable(int p, int idx)
{
    if (p == P_WASTE) return nw > 0;
    if (p >= P_F0 && p < P_T0) return nf[p - P_F0] > 0;
    if (p >= P_T0) { int t = p - P_T0; return idx >= tab_up[t] && idx < nt[t]; }
    return 0;
}

// pile and card index under a canvas point; idx -1 for an empty pile or the top row
static int hit(int x, int y, int *idx)
{
    *idx = -1;
    int c = (x - 4) / 40;
    if (x < 4 || c > 6 || x - COL_X(c) >= CARD_W) return -1;
    if (y >= TOP_Y && y < TOP_Y + CARD_H) {
        if (c == 0) return P_STOCK;
        if (c == 1) return P_WASTE;
        if (c >= 3) return P_F0 + c - 3;
        return -1;
    }
    if (y < TAB_Y) return -1;
    for (int k = nt[c] - 1; k >= 0; k--) {
        if (y >= card_y(c, k) && y < card_y(c, k) + CARD_H) { *idx = k; break; }
    }
    if (*idx < 0 && nt[c] && y >= card_y(c, nt[c] - 1) + CARD_H) return -1;
    return P_T0 + c;
}

// a click (or Space) on pile p, card idx
static void act(int p, int idx)
{
    if (won || p < 0) return;
    if (p == P_STOCK) { turn_stock(); return; }
    if (p < P_T0) idx = 0;
    if (sel_pile >= 0) {
        if (p == sel_pile) {
            if (p >= P_T0 && idx != sel_idx && selectable(p, idx)) sel_idx = idx; else sel_pile = -1;
            return;
        }
        if (try_move(sel_pile, sel_idx, p)) { sel_pile = -1; return; }
    }
    if (selectable(p, p >= P_T0 ? idx : 0)) { sel_pile = p; sel_idx = p >= P_T0 ? idx : 0; }
    else sel_pile = -1;
}

int app_main(const bevel_api_t *api, const char *arg)
{
    os = api;
    if (os->win_open("Solitaire", CW, CH) != 0) return 1;
    build_back();
    deal();
    redraw();
    int drag_pile = -1;
    for (;;) {
        bv_event_t e;
        if (!os->event(&e, -1)) continue;
        if (e.type == BV_CLOSE) return 0;
        if (e.type == BV_MOUSE_DOWN) {
            int idx, p = hit(e.x, e.y, &idx);
            show_cur = 0;
            if (e.button == 2) { if (p >= 0) { sel_pile = -1; to_foundation(p); } }
            else {
                int had = sel_pile;
                act(p, idx);
                drag_pile = (had < 0 && sel_pile >= 0) ? sel_pile : -1;
            }
            redraw();
            continue;
        }
        if (e.type == BV_MOUSE_UP) {
            if (drag_pile >= 0 && sel_pile == drag_pile) {
                int idx, p = hit(e.x, e.y, &idx);
                if (p >= 0 && p != drag_pile && try_move(sel_pile, sel_idx, p)) { sel_pile = -1; redraw(); }
            }
            drag_pile = -1;
            continue;
        }
        if (e.type != BV_KEY_DOWN) continue;
        int t = cur - P_T0;
        switch (e.key) {
        case BV_K_RIGHT: cur = (cur + 1) % NPILES; cur_idx = -1; break;
        case BV_K_LEFT: cur = (cur + NPILES - 1) % NPILES; cur_idx = -1; break;
        case BV_K_UP:
            if (cur >= P_T0 && nt[t]) {
                if (cur_idx < 0) cur_idx = nt[t] - 1;
                if (cur_idx > tab_up[t]) { cur_idx--; break; }
            }
            if (cur >= P_T0) {   // top of the column: up to the top row
                cur = t == 0 ? P_STOCK : t <= 2 ? P_WASTE : P_F0 + t - 3;
                cur_idx = -1;
            }
            break;
        case BV_K_DOWN:
            if (cur < P_T0) { cur = cur < P_F0 ? P_T0 + cur : P_T0 + 3 + cur - P_F0; cur_idx = -1; }
            else if (nt[t] && cur_idx >= 0 && cur_idx < nt[t] - 1) cur_idx++;
            break;
        case BV_K_SPACE: case BV_K_ENTER:
            if (e.repeat) continue;
            act(cur, cur >= P_T0 ? (cur_idx < 0 ? nt[t] - 1 : cur_idx) : 0);
            cur_idx = -1;
            break;
        case 0xE0: case 0xE4:   // Ctrl
            if (e.repeat) continue;
            sel_pile = -1;
            to_foundation(cur);
            break;
        case BV_K_N: case 0x3B: deal(); break;
        case BV_K_ESC:
            if (sel_pile >= 0) { sel_pile = -1; break; }
            return 0;
        default: continue;
        }
        show_cur = 1;
        redraw();
    }
}
