// SSH client: an xterm-style terminal (VT100 plus the usual xterm extensions, 256 colours, UTF-8,
// the alternate screen) over libssh2 with mbedTLS. Logs in with a key file from /System/ssh, a
// password or keyboard-interactive; the servers' keys are kept in /System/known_hosts (OpenSSH
// format) and a changed key refuses the connection.
//
// The connection runs in its own task. It feeds the terminal under s->lock; the GUI repaints from
// a timer when the screen changed, and keys go back through s->tx. Questions to the user (an unknown
// host, the password) are asked in the GUI task with ev_call_sync while the connection task waits.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "mbedtls/base64.h"
#include <libssh2.h>
#include "apps.h"
#include "os.h"
#include "theme.h"
#include "input.h"
#include "net.h"
#include "term_font.h"

#define TAG "ssh"
#define TC_MAX 80       // columns kept in memory
#define TR_MAX 48       // rows kept in memory
#define SB_MAX 300      // scrollback lines
#define TX_MAX 2048
#define INI DISK_ROOT "/System/ssh.ini"
#define KNOWN DISK_ROOT "/System/known_hosts"
#define KEYDIR DISK_ROOT "/System/ssh"

enum { A_BOLD = 1, A_UNDER = 2, A_REV = 4 };
typedef struct { uint16_t ch; uint8_t fg, bg, at; } cell_t;

enum { P_GROUND, P_ESC, P_CSI, P_OSC, P_OSC_ESC, P_CHARSET, P_HASH, P_IGNORE_STR };
enum { ST_IDLE, ST_BUSY, ST_OPEN };

typedef struct {
    SemaphoreHandle_t lock;
    window_t *win;
    widget_t *canvas;
    int timer;
    int font;

    // screen (under lock)
    int cols, rows;
    cell_t *buf[2];             // TR_MAX * TC_MAX: main and alternate screen
    cell_t *scr;
    bool alt;
    int cx, cy;
    bool wrapnext;
    int top, bot;               // scroll region, inclusive
    uint8_t fg, bg, at;
    struct { int cx, cy; uint8_t fg, bg, at; bool dec; } saved;
    bool autowrap, appcursor, showcursor, dec[2];
    int gl;                     // charset in use: 0 = G0, 1 = G1 (SO/SI)
    cell_t *sb;                 // scrollback ring
    int sb_head, sb_count, view;
    uint16_t lastch;

    // parser
    int pst, npar;
    int par[16];
    char priv, inter;
    uint32_t utf;
    int utf_left;
    char osc[64];
    int osc_len;
    char title[64];
    bool title_dirty;

    // to the server (under lock)
    uint8_t tx[TX_MAX];
    int tx_len;

    volatile bool dirty, quit, resized;
    volatile int state;
    bool task_running;          // under lock

    char host[64], user[33];
    int port;
    char pass[96];
} ssh_t;

static uint8_t s_pal[256];
static bool s_lib_ready;

#define CELL(s, x, y) ((s)->scr[(y) * TC_MAX + (x)])

// ---------------------------------------------------------------- colours and glyphs

static uint8_t to2(int v) { return (v + 42) / 85; }

static void pal_init(void)
{
    static const uint8_t base[16][3] = {
        {0, 0, 0}, {205, 0, 0}, {0, 205, 0}, {205, 205, 0}, {0, 0, 238}, {205, 0, 205}, {0, 205, 205}, {229, 229, 229},
        {127, 127, 127}, {255, 0, 0}, {0, 255, 0}, {255, 255, 0}, {92, 92, 255}, {255, 0, 255}, {0, 255, 255}, {255, 255, 255}};
    static const uint8_t lv[6] = {0, 95, 135, 175, 215, 255};
    for (int i = 0; i < 16; i++) s_pal[i] = RGB222(to2(base[i][0]), to2(base[i][1]), to2(base[i][2]));
    for (int i = 0; i < 216; i++) s_pal[16 + i] = RGB222(to2(lv[i / 36]), to2(lv[i / 6 % 6]), to2(lv[i % 6]));
    for (int i = 0; i < 24; i++) { int v = to2(8 + 10 * i); s_pal[232 + i] = RGB222(v, v, v); }
    // the dark blue of the 16 colours is hard to read on black: lift it
    s_pal[4] = RGB222(0, 1, 3);
}

static uint8_t rgb_index(int r, int g, int b)
{
    int r6 = (r * 5 + 127) / 255, g6 = (g * 5 + 127) / 255, b6 = (b * 5 + 127) / 255;
    return 16 + 36 * r6 + 6 * g6 + b6;
}

static int glyph_index(uint16_t cp)
{
    if (cp >= 0x20 && cp < 0x7F) return cp - 0x20;
    int lo = 0, hi = TERM_FONT_N - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (term_font_cp[m] == cp) return m;
        if (term_font_cp[m] < cp) lo = m + 1; else hi = m - 1;
    }
    return '?' - 0x20;
}

// DEC special graphics (ESC ( 0), 0x5f..0x7e
static const uint16_t s_dec[32] = {
    0x0020, 0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0, 0x00B1, 0x2424, 0x240B, 0x2518, 0x2510, 0x250C,
    0x2514, 0x253C, 0x23BA, 0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534, 0x252C, 0x2502, 0x2264, 0x2265,
    0x03C0, 0x2260, 0x00A3, 0x00B7};

// ---------------------------------------------------------------- screen operations (lock held)

static cell_t blank(ssh_t *s) { cell_t c = {' ', s->fg, s->bg, 0}; return c; }

static void clear_cells(ssh_t *s, int x0, int y, int x1)   // [x0, x1)
{
    cell_t b = blank(s);
    for (int x = x0; x < x1; x++) CELL(s, x, y) = b;
}

static void clear_lines(ssh_t *s, int y0, int y1)   // [y0, y1)
{
    for (int y = y0; y < y1; y++) clear_cells(s, 0, y, TC_MAX);
}

static void scroll_up(ssh_t *s, int top, int bot, int n)
{
    if (n > bot - top + 1) n = bot - top + 1;
    if (n <= 0) return;
    if (!s->alt && top == 0) {
        for (int i = 0; i < n; i++) {
            memcpy(&s->sb[s->sb_head * TC_MAX], &CELL(s, 0, i), TC_MAX * sizeof(cell_t));
            s->sb_head = (s->sb_head + 1) % SB_MAX;
            if (s->sb_count < SB_MAX) s->sb_count++;
            if (s->view && s->view < s->sb_count) s->view++;
        }
    }
    memmove(&CELL(s, 0, top), &CELL(s, 0, top + n), (bot - top + 1 - n) * TC_MAX * sizeof(cell_t));
    clear_lines(s, bot - n + 1, bot + 1);
}

static void scroll_down(ssh_t *s, int top, int bot, int n)
{
    if (n > bot - top + 1) n = bot - top + 1;
    if (n <= 0) return;
    memmove(&CELL(s, 0, top + n), &CELL(s, 0, top), (bot - top + 1 - n) * TC_MAX * sizeof(cell_t));
    clear_lines(s, top, top + n);
}

static void linefeed(ssh_t *s)
{
    if (s->cy == s->bot) scroll_up(s, s->top, s->bot, 1);
    else if (s->cy < s->rows - 1) s->cy++;
}

static void clamp_cursor(ssh_t *s)
{
    if (s->cx < 0) s->cx = 0;
    if (s->cx >= s->cols) s->cx = s->cols - 1;
    if (s->cy < 0) s->cy = 0;
    if (s->cy >= s->rows) s->cy = s->rows - 1;
    s->wrapnext = false;
}

static void put_char(ssh_t *s, uint16_t ch)
{
    if (s->wrapnext) {
        s->wrapnext = false;
        if (s->autowrap) { s->cx = 0; linefeed(s); }
    }
    cell_t *c = &CELL(s, s->cx, s->cy);
    c->ch = ch; c->fg = s->fg; c->bg = s->bg; c->at = s->at;
    s->lastch = ch;
    if (s->cx >= s->cols - 1) s->wrapnext = true;
    else s->cx++;
}

static void tx_push(ssh_t *s, const void *d, int n)
{
    if (s->tx_len + n > TX_MAX) n = TX_MAX - s->tx_len;
    if (n <= 0) return;
    memcpy(s->tx + s->tx_len, d, n);
    s->tx_len += n;
}

static void tx_printf(ssh_t *s, const char *fmt, ...)
{
    char b[48];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    tx_push(s, b, n);
}

static void save_cursor(ssh_t *s)
{
    s->saved.cx = s->cx; s->saved.cy = s->cy;
    s->saved.fg = s->fg; s->saved.bg = s->bg; s->saved.at = s->at; s->saved.dec = s->dec[0];
}

static void restore_cursor(ssh_t *s)
{
    s->cx = s->saved.cx; s->cy = s->saved.cy;
    s->fg = s->saved.fg; s->bg = s->saved.bg; s->at = s->saved.at; s->dec[0] = s->saved.dec;
    clamp_cursor(s);
}

static void set_alt(ssh_t *s, bool on, bool clear)
{
    if (on == s->alt) return;
    s->alt = on;
    s->scr = s->buf[on];
    s->view = 0;
    if (on && clear) clear_lines(s, 0, TR_MAX);
}

static void term_reset(ssh_t *s)
{
    s->alt = false; s->scr = s->buf[0];
    s->fg = 7; s->bg = 0; s->at = 0;
    s->cx = s->cy = 0; s->wrapnext = false;
    s->top = 0; s->bot = s->rows - 1;
    s->autowrap = true; s->appcursor = false; s->showcursor = true;
    s->dec[0] = s->dec[1] = false; s->gl = 0;
    s->pst = P_GROUND;
    save_cursor(s);
    clear_lines(s, 0, TR_MAX);
    s->scr = s->buf[1]; clear_lines(s, 0, TR_MAX); s->scr = s->buf[0];
}

static void sgr(ssh_t *s)
{
    if (s->npar == 0) { s->npar = 1; s->par[0] = 0; }
    for (int i = 0; i < s->npar; i++) {
        int p = s->par[i];
        if (p == 0) { s->fg = 7; s->bg = 0; s->at = 0; }
        else if (p == 1) s->at |= A_BOLD;
        else if (p == 4) s->at |= A_UNDER;
        else if (p == 7) s->at |= A_REV;
        else if (p == 22) s->at &= ~A_BOLD;
        else if (p == 24) s->at &= ~A_UNDER;
        else if (p == 27) s->at &= ~A_REV;
        else if (p >= 30 && p <= 37) s->fg = p - 30;
        else if (p == 39) s->fg = 7;
        else if (p >= 40 && p <= 47) s->bg = p - 40;
        else if (p == 49) s->bg = 0;
        else if (p >= 90 && p <= 97) s->fg = p - 90 + 8;
        else if (p >= 100 && p <= 107) s->bg = p - 100 + 8;
        else if (p == 38 || p == 48) {
            uint8_t c;
            if (i + 2 < s->npar && s->par[i + 1] == 5) { c = s->par[i + 2]; i += 2; }
            else if (i + 4 < s->npar && s->par[i + 1] == 2) { c = rgb_index(s->par[i + 2], s->par[i + 3], s->par[i + 4]); i += 4; }
            else break;
            if (p == 38) s->fg = c; else s->bg = c;
        }
    }
}

static void dec_mode(ssh_t *s, bool on)
{
    for (int i = 0; i < s->npar; i++) {
        switch (s->par[i]) {
        case 1: s->appcursor = on; break;
        case 7: s->autowrap = on; break;
        case 25: s->showcursor = on; break;
        case 47: case 1047: set_alt(s, on, on); break;
        case 1048: if (on) save_cursor(s); else restore_cursor(s); break;
        case 1049:
            if (on) { save_cursor(s); set_alt(s, true, true); }
            else { set_alt(s, false, false); restore_cursor(s); }
            break;
        }
    }
}

static int P(ssh_t *s, int i, int def) { return (i < s->npar && s->par[i] > 0) ? s->par[i] : def; }

static void csi(ssh_t *s, char f)
{
    if (s->priv == '?') {
        if (f == 'h') dec_mode(s, true);
        else if (f == 'l') dec_mode(s, false);
        return;
    }
    if (s->priv == '>') {
        if (f == 'c') tx_printf(s, "\033[>0;10;1c");
        return;
    }
    if (s->priv || s->inter) return;
    int n = P(s, 0, 1);
    switch (f) {
    case 'A': s->cy -= n; if (s->cy < s->top && s->cy + n >= s->top) s->cy = s->top; clamp_cursor(s); break;
    case 'B': case 'e': s->cy += n; if (s->cy > s->bot && s->cy - n <= s->bot) s->cy = s->bot; clamp_cursor(s); break;
    case 'C': case 'a': s->cx += n; clamp_cursor(s); break;
    case 'D': s->cx -= n; clamp_cursor(s); break;
    case 'E': s->cy += n; s->cx = 0; clamp_cursor(s); break;
    case 'F': s->cy -= n; s->cx = 0; clamp_cursor(s); break;
    case 'G': case '`': s->cx = n - 1; clamp_cursor(s); break;
    case 'd': s->cy = n - 1; clamp_cursor(s); break;
    case 'H': case 'f': s->cy = P(s, 0, 1) - 1; s->cx = P(s, 1, 1) - 1; clamp_cursor(s); break;
    case 'I': for (int i = 0; i < n; i++) { s->cx = (s->cx / 8 + 1) * 8; } clamp_cursor(s); break;
    case 'Z': for (int i = 0; i < n; i++) { s->cx = s->cx ? (s->cx - 1) / 8 * 8 : 0; } clamp_cursor(s); break;
    case 'J': {
        int m = s->npar ? s->par[0] : 0;
        if (m == 0) { clear_cells(s, s->cx, s->cy, TC_MAX); clear_lines(s, s->cy + 1, TR_MAX); }
        else if (m == 1) { clear_lines(s, 0, s->cy); clear_cells(s, 0, s->cy, s->cx + 1); }
        else if (m == 2) clear_lines(s, 0, TR_MAX);
        else if (m == 3 && !s->alt) { s->sb_count = 0; s->view = 0; }
        s->wrapnext = false;
        break;
    }
    case 'K': {
        int m = s->npar ? s->par[0] : 0;
        if (m == 0) clear_cells(s, s->cx, s->cy, TC_MAX);
        else if (m == 1) clear_cells(s, 0, s->cy, s->cx + 1);
        else clear_cells(s, 0, s->cy, TC_MAX);
        s->wrapnext = false;
        break;
    }
    case 'L': if (s->cy >= s->top && s->cy <= s->bot) scroll_down(s, s->cy, s->bot, n); s->cx = 0; break;
    case 'M': if (s->cy >= s->top && s->cy <= s->bot) scroll_up(s, s->cy, s->bot, n); s->cx = 0; break;
    case 'S': scroll_up(s, s->top, s->bot, n); break;
    case 'T': scroll_down(s, s->top, s->bot, n); break;
    case '@': {
        if (n > s->cols - s->cx) n = s->cols - s->cx;
        memmove(&CELL(s, s->cx + n, s->cy), &CELL(s, s->cx, s->cy), (s->cols - s->cx - n) * sizeof(cell_t));
        clear_cells(s, s->cx, s->cy, s->cx + n);
        s->wrapnext = false;
        break;
    }
    case 'P': {
        if (n > s->cols - s->cx) n = s->cols - s->cx;
        memmove(&CELL(s, s->cx, s->cy), &CELL(s, s->cx + n, s->cy), (s->cols - s->cx - n) * sizeof(cell_t));
        clear_cells(s, s->cols - n, s->cy, s->cols);
        s->wrapnext = false;
        break;
    }
    case 'X': { int e = s->cx + n; if (e > s->cols) e = s->cols; clear_cells(s, s->cx, s->cy, e); s->wrapnext = false; break; }
    case 'b': for (int i = 0; i < n && i < 1000; i++) put_char(s, s->lastch ? s->lastch : ' '); break;
    case 'm': sgr(s); break;
    case 'r': {
        int t = P(s, 0, 1) - 1, b = P(s, 1, s->rows) - 1;
        if (b >= s->rows) b = s->rows - 1;
        if (t < b) { s->top = t; s->bot = b; s->cx = 0; s->cy = 0; s->wrapnext = false; }
        break;
    }
    case 's': save_cursor(s); break;
    case 'u': restore_cursor(s); break;
    case 'n':
        if (s->npar && s->par[0] == 6) tx_printf(s, "\033[%d;%dR", s->cy + 1, s->cx + 1);
        else if (s->npar && s->par[0] == 5) tx_printf(s, "\033[0n");
        break;
    case 'c': tx_printf(s, "\033[?1;2c"); break;
    }
}

static void osc_done(ssh_t *s)
{
    s->osc[s->osc_len] = 0;
    if ((s->osc[0] == '0' || s->osc[0] == '2') && s->osc[1] == ';') {
        strlcpy(s->title, s->osc + 2, sizeof(s->title));
        s->title_dirty = true;
    }
}

static void esc(ssh_t *s, char c)
{
    s->pst = P_GROUND;
    switch (c) {
    case '[': s->pst = P_CSI; s->npar = 0; s->par[0] = 0; s->priv = 0; s->inter = 0; break;
    case ']': s->pst = P_OSC; s->osc_len = 0; break;
    case 'P': case '_': case '^': case 'X': s->pst = P_IGNORE_STR; break;
    case '(': s->inter = 0; s->pst = P_CHARSET; break;
    case ')': s->inter = 1; s->pst = P_CHARSET; break;
    case '*': case '+': s->inter = 2; s->pst = P_CHARSET; break;
    case '#': s->pst = P_HASH; break;
    case '7': save_cursor(s); break;
    case '8': restore_cursor(s); break;
    case 'D': linefeed(s); break;
    case 'E': s->cx = 0; linefeed(s); break;
    case 'M':
        if (s->cy == s->top) scroll_down(s, s->top, s->bot, 1);
        else if (s->cy > 0) s->cy--;
        s->wrapnext = false;
        break;
    case 'c': term_reset(s); break;
    }
}

static void control(ssh_t *s, uint8_t c)
{
    switch (c) {
    case 7: break;
    case 8: if (s->cx > 0) s->cx--; s->wrapnext = false; break;
    case 9: s->cx = (s->cx / 8 + 1) * 8; if (s->cx >= s->cols) s->cx = s->cols - 1; break;
    case 10: case 11: case 12: linefeed(s); break;
    case 13: s->cx = 0; s->wrapnext = false; break;
    case 14: s->gl = 1; break;
    case 15: s->gl = 0; break;
    case 27: s->pst = P_ESC; break;
    }
}

static void feed(ssh_t *s, const uint8_t *d, int n)
{
    for (int i = 0; i < n; i++) {
        uint8_t c = d[i];
        switch (s->pst) {
        case P_ESC:
            if (c < 0x20) { control(s, c); break; }
            esc(s, c);
            continue;
        case P_CSI:
            if (c >= '0' && c <= '9') {
                if (s->npar == 0) s->npar = 1;
                if (s->par[s->npar - 1] < 10000) s->par[s->npar - 1] = s->par[s->npar - 1] * 10 + c - '0';
            } else if (c == ';' || c == ':') {
                if (s->npar == 0) s->npar = 1;
                if (s->npar < 16) s->par[s->npar++] = 0;
            } else if (c >= '<' && c <= '?') s->priv = c;
            else if (c >= 0x20 && c <= 0x2F) s->inter = c;
            else if (c >= 0x40 && c <= 0x7E) { csi(s, c); s->pst = P_GROUND; }
            else if (c < 0x20) control(s, c);
            continue;
        case P_OSC:
            if (c == 7) { osc_done(s); s->pst = P_GROUND; }
            else if (c == 27) s->pst = P_OSC_ESC;
            else if (s->osc_len < (int)sizeof(s->osc) - 1) s->osc[s->osc_len++] = c;
            continue;
        case P_OSC_ESC:
            osc_done(s);
            s->pst = P_GROUND;
            if (c != '\\') { s->pst = P_ESC; esc(s, c); }
            continue;
        case P_IGNORE_STR:
            if (c == 7) s->pst = P_GROUND;
            else if (c == 27) s->pst = P_HASH;   // swallows the '\' of ST
            continue;
        case P_CHARSET:
            if (s->inter < 2) s->dec[(int)s->inter] = c == '0';
            s->pst = P_GROUND;
            continue;
        case P_HASH:
            if (c == '8') {   // DECALN: fill with E
                for (int y = 0; y < s->rows; y++) for (int x = 0; x < s->cols; x++) { cell_t e = {'E', 7, 0, 0}; CELL(s, x, y) = e; }
            }
            s->pst = P_GROUND;
            continue;
        }
        // ground
        if (s->utf_left) {
            if ((c & 0xC0) == 0x80) {
                s->utf = (s->utf << 6) | (c & 0x3F);
                if (--s->utf_left == 0) put_char(s, s->utf > 0xFFFF ? '?' : s->utf);   // no glyph: drawn as ?
                continue;
            }
            s->utf_left = 0;
            put_char(s, '?');
        }
        if (c < 0x20 || c == 0x7F) { if (c != 0x7F) control(s, c); continue; }
        if (c < 0x80) {
            if (s->dec[s->gl] && c >= 0x5F && c <= 0x7E) put_char(s, s_dec[c - 0x5F]);
            else put_char(s, c);
        } else if ((c & 0xE0) == 0xC0) { s->utf = c & 0x1F; s->utf_left = 1; }
        else if ((c & 0xF0) == 0xE0) { s->utf = c & 0x0F; s->utf_left = 2; }
        else if ((c & 0xF8) == 0xF0) { s->utf = c & 0x07; s->utf_left = 3; }
        else put_char(s, '?');
    }
    s->dirty = true;
}

// A line from the client itself (status, errors), in its own colour.
static void say(ssh_t *s, const char *fmt, ...)
{
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    xSemaphoreTake(s->lock, portMAX_DELAY);
    if (s->alt) set_alt(s, false, false);
    uint8_t fg = s->fg, bg = s->bg, at = s->at;
    s->fg = 14; s->bg = 0; s->at = 0;
    if (s->cx || s->wrapnext) { s->cx = 0; s->wrapnext = false; linefeed(s); }
    feed(s, (const uint8_t *)b, strlen(b));
    s->cx = 0; s->wrapnext = false; linefeed(s);
    s->fg = fg; s->bg = bg; s->at = at;
    xSemaphoreGive(s->lock);
}

// ---------------------------------------------------------------- settings

static const char *const s_font_names[TERM_FONTS] = {"small", "medium", "large"};

static void ini_load(ssh_t *s)
{
    s->port = 22;
    s->font = 0;
    FILE *f = fopen(INI, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *v = strchr(line, '=');
        if (!v) continue;
        *v++ = 0;
        if (!strcmp(line, "host")) strlcpy(s->host, v, sizeof(s->host));
        else if (!strcmp(line, "user")) strlcpy(s->user, v, sizeof(s->user));
        else if (!strcmp(line, "port")) s->port = atoi(v) > 0 ? atoi(v) : 22;
        else if (!strcmp(line, "font")) {
            for (int i = 0; i < TERM_FONTS; i++) if (!strcmp(v, s_font_names[i])) s->font = i;
        }
    }
    fclose(f);
}

static void ini_save(ssh_t *s)
{
    FILE *f = fopen(INI, "w");
    if (!f) return;
    fprintf(f, "host=%s\nport=%d\nuser=%s\nfont=%s\n", s->host, s->port, s->user, s_font_names[s->font]);
    fclose(f);
}

// ---------------------------------------------------------------- questions asked in the GUI task

typedef struct {
    ssh_t *s;
    LIBSSH2_SESSION *ses;
    bool ok;
} ask_t;

static window_t *alive(ssh_t *s)
{
    return s->win && wm_valid(s->win) && !(s->win->flags & WIN_DEAD) ? s->win : NULL;
}

static const char *key_name(int type, int *mask)
{
    switch (type) {
    case LIBSSH2_HOSTKEY_TYPE_RSA: *mask = LIBSSH2_KNOWNHOST_KEY_SSHRSA; return "RSA";
    case LIBSSH2_HOSTKEY_TYPE_DSS: *mask = LIBSSH2_KNOWNHOST_KEY_SSHDSS; return "DSA";
    case LIBSSH2_HOSTKEY_TYPE_ECDSA_256: *mask = LIBSSH2_KNOWNHOST_KEY_ECDSA_256; return "ECDSA";
    case LIBSSH2_HOSTKEY_TYPE_ECDSA_384: *mask = LIBSSH2_KNOWNHOST_KEY_ECDSA_384; return "ECDSA";
    case LIBSSH2_HOSTKEY_TYPE_ECDSA_521: *mask = LIBSSH2_KNOWNHOST_KEY_ECDSA_521; return "ECDSA";
    case LIBSSH2_HOSTKEY_TYPE_ED25519: *mask = LIBSSH2_KNOWNHOST_KEY_ED25519; return "ED25519";
    }
    *mask = LIBSSH2_KNOWNHOST_KEY_UNKNOWN;
    return "unknown";
}

// Runs in the GUI task: compares the server's key with /System/known_hosts, asks about a new one.
static void ask_hostkey(void *arg)
{
    ask_t *a = arg;
    ssh_t *s = a->s;
    a->ok = false;
    window_t *w = alive(s);
    if (!w) return;
    size_t len;
    int type;
    const char *key = libssh2_session_hostkey(a->ses, &len, &type);
    if (!key) { msgbox(w, "SSH", "The server sent no host key.", MB_ERROR, MB_OK); return; }
    int mask;
    const char *kname = key_name(type, &mask);
    LIBSSH2_KNOWNHOSTS *kh = libssh2_knownhost_init(a->ses);
    if (!kh) return;
    libssh2_knownhost_readfile(kh, KNOWN, LIBSSH2_KNOWNHOST_FILE_OPENSSH);
    struct libssh2_knownhost *found = NULL;
    int r = libssh2_knownhost_checkp(kh, s->host, s->port, key, len,
                                     LIBSSH2_KNOWNHOST_TYPE_PLAIN | LIBSSH2_KNOWNHOST_KEYENC_RAW, &found);
    char fp[64] = "?";
    const unsigned char *h = (const unsigned char *)libssh2_hostkey_hash(a->ses, LIBSSH2_HOSTKEY_HASH_SHA256);
    if (h) {
        size_t olen = 0;
        mbedtls_base64_encode((unsigned char *)fp, sizeof(fp), &olen, h, 32);
        while (olen && fp[olen - 1] == '=') olen--;
        fp[olen] = 0;
    }
    char msg[400];
    if (r == LIBSSH2_KNOWNHOST_CHECK_MATCH) {
        a->ok = true;
    } else if (r == LIBSSH2_KNOWNHOST_CHECK_MISMATCH) {
        snprintf(msg, sizeof(msg), "The key of %s has CHANGED since the last connection. Someone may be "
                 "listening in, so the connection is refused.\n\n%s key SHA256:%s\n\nIf the server was "
                 "reinstalled, remove its line from /System/known_hosts.", s->host, kname, fp);
        msgbox(w, "SSH: host key changed", msg, MB_ERROR, MB_OK);
    } else {
        snprintf(msg, sizeof(msg), "First connection to %s. Its %s key is:\n\nSHA256:%s\n\nTrust this server "
                 "and remember its key?", s->host, kname, fp);
        if (msgbox(w, "SSH: new host", msg, MB_ASK, MB_YESNO) == ID_YES) {
            char name[80];
            if (s->port == 22) strlcpy(name, s->host, sizeof(name));
            else snprintf(name, sizeof(name), "[%s]:%d", s->host, s->port);
            if (libssh2_knownhost_addc(kh, name, NULL, key, len, NULL, 0,
                                       LIBSSH2_KNOWNHOST_TYPE_PLAIN | LIBSSH2_KNOWNHOST_KEYENC_RAW | mask, NULL) == 0)
                libssh2_knownhost_writefile(kh, KNOWN, LIBSSH2_KNOWNHOST_FILE_OPENSSH);
            a->ok = true;
        }
    }
    libssh2_knownhost_free(kh);
}

static void ask_password(void *arg)
{
    ask_t *a = arg;
    ssh_t *s = a->s;
    a->ok = false;
    window_t *w = alive(s);
    if (!w) return;
    char prompt[120];
    snprintf(prompt, sizeof(prompt), "Password for %s@%s:", s->user, s->host);
    s->pass[0] = 0;
    a->ok = inputbox_password(w, "SSH", prompt, s->pass, sizeof(s->pass));
}

// ---------------------------------------------------------------- the connection

static void kbd_cb(const char *name, int name_len, const char *instr, int instr_len, int num_prompts,
                   const LIBSSH2_USERAUTH_KBDINT_PROMPT *prompts, LIBSSH2_USERAUTH_KBDINT_RESPONSE *responses,
                   void **abstract)
{
    ssh_t *s = *abstract;
    for (int i = 0; i < num_prompts; i++) {
        responses[i].text = strdup(s->pass);
        responses[i].length = strlen(s->pass);
    }
}

static int tcp_connect(ssh_t *s)
{
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res = NULL;
    char port[8];
    snprintf(port, sizeof(port), "%d", s->port);
    if (getaddrinfo(s->host, port, &hints, &res) != 0 || !res) { say(s, "Unknown host %s.", s->host); return -1; }
    int fd = socket(res->ai_family, res->ai_socktype, 0);
    if (fd < 0) { freeaddrinfo(res); say(s, "No free socket."); return -1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    int r = connect(fd, res->ai_addr, res->ai_addrlen);
    freeaddrinfo(res);
    if (r < 0 && errno == EINPROGRESS) {
        for (int i = 0; i < 100 && !s->quit; i++) {   // 10 s
            fd_set wf;
            FD_ZERO(&wf); FD_SET(fd, &wf);
            struct timeval tv = {0, 100000};
            r = select(fd + 1, NULL, &wf, NULL, &tv);
            if (r != 0) break;
        }
        int err = 0;
        socklen_t el = sizeof(err);
        if (r > 0) getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el);
        r = (r > 0 && !err) ? 0 : -1;
        if (r < 0) errno = r == 0 ? ETIMEDOUT : (err ? err : ETIMEDOUT);
    }
    if (r < 0) { say(s, "Cannot reach %s port %d (%s).", s->host, s->port, strerror(errno)); close(fd); return -1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) & ~O_NONBLOCK);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    return fd;
}

static bool has(const char *list, const char *m) { return list && strstr(list, m); }

static bool authenticate(ssh_t *s, LIBSSH2_SESSION *ses)
{
    const char *methods = libssh2_userauth_list(ses, s->user, strlen(s->user));
    if (!methods) return libssh2_userauth_authenticated(ses);
    if (has(methods, "publickey")) {
        static const char *const keys[] = {"id_ecdsa", "id_rsa"};
        for (int i = 0; i < 2; i++) {
            char path[64];
            struct stat st;
            snprintf(path, sizeof(path), KEYDIR "/%s", keys[i]);
            if (stat(path, &st) != 0) continue;
            say(s, "Trying the key %s...", keys[i]);
            if (libssh2_userauth_publickey_fromfile(ses, s->user, NULL, path, NULL) == 0) return true;
        }
    }
    bool pw = has(methods, "password"), kbd = has(methods, "keyboard-interactive");
    if (!pw && !kbd) { say(s, "The server accepts none of our ways to log in (%s).", methods); return false; }
    for (int tries = 0; tries < 3 && !s->quit; tries++) {
        ask_t a = {s, ses, false};
        ev_call_sync(ask_password, &a);
        if (!a.ok) return false;
        int r = -1;
        if (pw) r = libssh2_userauth_password(ses, s->user, s->pass);
        if (r != 0 && kbd) r = libssh2_userauth_keyboard_interactive(ses, s->user, kbd_cb);   // *abstract is s
        memset(s->pass, 0, sizeof(s->pass));
        if (r == 0) return true;
        say(s, "Access denied.");
    }
    return false;
}

static void session(ssh_t *s)
{
    net_status_t ns;
    net_status(&ns);
    if (ns.state != NET_CONNECTED) { say(s, "No network: connect to Wi-Fi first (Settings > Network)."); return; }
    if (!s_lib_ready) { libssh2_init(0); s_lib_ready = true; }
    say(s, "Connecting to %s port %d...", s->host, s->port);
    int fd = tcp_connect(s);
    if (fd < 0) return;
    LIBSSH2_SESSION *ses = libssh2_session_init_ex(NULL, NULL, NULL, s);
    LIBSSH2_CHANNEL *ch = NULL;
    libssh2_session_set_timeout(ses, 20000);
    if (libssh2_session_handshake(ses, fd) != 0) {
        char *e = NULL;
        libssh2_session_last_error(ses, &e, NULL, 0);
        say(s, "SSH handshake failed: %s", e ? e : "?");
        goto out;
    }
    ask_t a = {s, ses, false};
    ev_call_sync(ask_hostkey, &a);
    if (!a.ok) { say(s, "Host not trusted."); goto out; }
    if (!authenticate(s, ses)) { say(s, "Not logged in."); goto out; }
    ch = libssh2_channel_open_session(ses);
    if (!ch) { say(s, "The server refused a session."); goto out; }
    xSemaphoreTake(s->lock, portMAX_DELAY);
    int cols = s->cols, rows = s->rows;
    s->resized = false;
    xSemaphoreGive(s->lock);
    if (libssh2_channel_request_pty_ex(ch, "xterm-256color", 14, NULL, 0, cols, rows, 0, 0) != 0 ||
        libssh2_channel_shell(ch) != 0) {
        say(s, "The server refused a terminal.");
        goto out;
    }
    s->state = ST_OPEN;
    libssh2_keepalive_config(ses, 1, 60);
    libssh2_session_set_blocking(ses, 0);
    uint8_t buf[1024], out[256];
    int pending = 0;   // bytes of out[] not yet accepted by the server
    while (!s->quit) {
        bool busy = false;
        for (int k = 0; k < 8; k++) {
            ssize_t n = libssh2_channel_read(ch, (char *)buf, sizeof(buf));
            if (n == LIBSSH2_ERROR_EAGAIN || n == 0) {
                n = libssh2_channel_read_stderr(ch, (char *)buf, sizeof(buf));
                if (n == LIBSSH2_ERROR_EAGAIN || n == 0) break;
            }
            if (n < 0) goto lost;
            xSemaphoreTake(s->lock, portMAX_DELAY);
            if (s->view) s->view = 0;
            feed(s, buf, n);
            xSemaphoreGive(s->lock);
            busy = true;
        }
        if (libssh2_channel_eof(ch)) break;
        if (s->resized) {
            xSemaphoreTake(s->lock, portMAX_DELAY);
            cols = s->cols; rows = s->rows;
            s->resized = false;
            xSemaphoreGive(s->lock);
            if (libssh2_channel_request_pty_size(ch, cols, rows) == LIBSSH2_ERROR_EAGAIN) s->resized = true;
        }
        if (!pending) {
            xSemaphoreTake(s->lock, portMAX_DELAY);
            pending = s->tx_len < (int)sizeof(out) ? s->tx_len : (int)sizeof(out);
            memcpy(out, s->tx, pending);
            memmove(s->tx, s->tx + pending, s->tx_len - pending);
            s->tx_len -= pending;
            xSemaphoreGive(s->lock);
        }
        if (pending) {
            ssize_t w = libssh2_channel_write(ch, (const char *)out, pending);
            if (w > 0) { memmove(out, out + w, pending - w); pending -= w; busy = true; }
            else if (w != LIBSSH2_ERROR_EAGAIN) goto lost;
        }
        int next;
        libssh2_keepalive_send(ses, &next);
        if (!busy) {
            fd_set rf;
            FD_ZERO(&rf); FD_SET(fd, &rf);
            struct timeval tv = {0, 20000};
            select(fd + 1, &rf, NULL, NULL, &tv);
        }
    }
    if (!s->quit) say(s, "[Connection closed. Enter connects again.]");
    goto out;
lost:
    if (!s->quit) {
        char *e = NULL;
        libssh2_session_last_error(ses, &e, NULL, 0);
        say(s, "[Connection lost: %s. Enter connects again.]", e ? e : "?");
    }
out:
    if (ch) {
        libssh2_session_set_blocking(ses, 1);
        libssh2_session_set_timeout(ses, 2000);
        libssh2_channel_close(ch);
        libssh2_channel_free(ch);
    }
    libssh2_session_set_blocking(ses, 1);
    libssh2_session_set_timeout(ses, 2000);
    libssh2_session_disconnect(ses, "bye");
    libssh2_session_free(ses);
    close(fd);
    memset(s->pass, 0, sizeof(s->pass));
}

static void ssh_free(ssh_t *s)
{
    vSemaphoreDelete(s->lock);
    heap_caps_free(s->buf[0]);
    heap_caps_free(s->buf[1]);
    heap_caps_free(s->sb);
    free(s);
}

static void ssh_task(void *arg)
{
    ssh_t *s = arg;
    session(s);
    s->state = ST_IDLE;
    s->dirty = true;
    xSemaphoreTake(s->lock, portMAX_DELAY);
    s->task_running = false;
    bool q = s->quit;
    xSemaphoreGive(s->lock);
    if (q) ssh_free(s);
    vTaskDelete(NULL);
}

static void start(ssh_t *s)
{
    if (s->state != ST_IDLE) return;
    s->state = ST_BUSY;
    s->task_running = true;
    if (xTaskCreatePinnedToCore(ssh_task, "ssh", 16384, s, 3, NULL, SYS_CORE) != pdPASS) {
        s->task_running = false;
        s->state = ST_IDLE;
        say(s, "Not enough memory to connect.");
    }
}

// ---------------------------------------------------------------- the window

static void draw_cell(gfx_t *g, int x, int y, const term_font_t *f, int gi, uint8_t fgc, uint8_t bgc, bool under)
{
    const uint8_t *rows = f->rows + gi * f->h;
    int wx0 = x + g->ox, wy0 = y + g->oy;
    for (int r = 0; r < f->h; r++) {
        int wy = wy0 + r;
        if (wy < g->cy0 || wy >= g->cy1) continue;
        uint8_t bits = (under && r == f->h - 1) ? 0xFF : rows[r];
        uint8_t *p = g->px + (wy - g->sy) * g->stride - g->sx;
        for (int c = 0; c < f->w; c++) {
            int wx = wx0 + c;
            if (wx < g->cx0 || wx >= g->cx1) continue;
            p[wx] = (bits & (0x80 >> c)) ? fgc : bgc;
        }
    }
}

// The quadrant blocks U+2596..U+259F are not in the X11 fonts: drawn as filled quarters of the cell.
// Bits: 1 upper left, 2 upper right, 4 lower left, 8 lower right.
static const uint8_t s_quad[10] = {4, 8, 1, 13, 9, 7, 11, 2, 6, 14};

static void draw_quad(gfx_t *g, int x, int y, const term_font_t *f, int mask, uint8_t fgc, uint8_t bgc)
{
    int hw = (f->w + 1) / 2, hh = (f->h + 1) / 2;
    gfx_fill(g, x, y, hw, hh, mask & 1 ? fgc : bgc);
    gfx_fill(g, x + hw, y, f->w - hw, hh, mask & 2 ? fgc : bgc);
    gfx_fill(g, x, y + hh, hw, f->h - hh, mask & 4 ? fgc : bgc);
    gfx_fill(g, x + hw, y + hh, f->w - hw, f->h - hh, mask & 8 ? fgc : bgc);
}

static void term_paint(widget_t *w, gfx_t *g)
{
    ssh_t *s = w->win->user;
    gfx_fill(g, 0, 0, w->r.w, w->r.h, C_BLACK);
    if (!s) return;
    const term_font_t *f = &term_fonts[s->font];
    xSemaphoreTake(s->lock, portMAX_DELAY);
    int view = s->alt ? 0 : s->view;
    bool focused = ui_focused(w);
    for (int y = 0; y < s->rows; y++) {
        if (!gfx_visible(g, 0, y * f->h, s->cols * f->w, f->h)) continue;
        int line = y - view;
        const cell_t *row;
        if (line < 0) {
            int k = -line;
            if (k > s->sb_count) continue;
            row = &s->sb[((s->sb_head - k) % SB_MAX + SB_MAX) % SB_MAX * TC_MAX];
        } else row = &s->scr[line * TC_MAX];
        for (int x = 0; x < s->cols; x++) {
            const cell_t *c = &row[x];
            int fi = c->fg, bi = c->bg;
            if ((c->at & A_BOLD) && fi < 8) fi += 8;
            uint8_t fgc = s_pal[fi], bgc = s_pal[bi];
            if (c->at & A_REV) { uint8_t t = fgc; fgc = bgc; bgc = t; }
            bool cur = line == s->cy && x == s->cx && s->showcursor && view == 0;
            if (cur && focused && ui_caret_on()) { uint8_t t = fgc; fgc = bgc; bgc = t; }
            if (c->ch >= 0x2596 && c->ch <= 0x259F) draw_quad(g, x * f->w, y * f->h, f, s_quad[c->ch - 0x2596], fgc, bgc);
            else draw_cell(g, x * f->w, y * f->h, f, glyph_index(c->ch), fgc, bgc, c->at & A_UNDER);
            if (cur && !focused) gfx_frame(g, x * f->w, y * f->h, f->w, f->h, s_pal[7]);
        }
    }
    if (view) {
        char b[24];
        snprintf(b, sizeof(b), " -%d ", view);
        int tw = gfx_text_w(b, -1, FONT_UI);
        gfx_fill(g, w->r.w - tw - 2, 0, tw + 2, FONT_UI_H + 2, C_YELLOW);
        gfx_text(g, w->r.w - tw - 1, 1, b, -1, FONT_UI, C_BLACK);
    }
    xSemaphoreGive(s->lock);
}

static void layout(ssh_t *s)
{
    window_t *w = s->win;
    int cw = wm_client_w(w), ch = wm_client_h(w);
    ui_set_rect(s->canvas, 0, 0, cw, ch);
    const term_font_t *f = &term_fonts[s->font];
    int cols = cw / f->w, rows = ch / f->h;
    if (cols > TC_MAX) cols = TC_MAX;
    if (rows > TR_MAX) rows = TR_MAX;
    if (cols < 10) cols = 10;
    if (rows < 3) rows = 3;
    xSemaphoreTake(s->lock, portMAX_DELAY);
    if (cols != s->cols || rows != s->rows) {
        if (rows < s->rows && s->cy >= rows) {
            // keep the cursor line on screen: the lines above go up (into the scrollback)
            int n = s->cy - rows + 1;
            scroll_up(s, 0, s->rows - 1, n);
            s->cy -= n;
        }
        s->cols = cols; s->rows = rows;
        s->top = 0; s->bot = rows - 1;
        clamp_cursor(s);
        s->resized = true;
    }
    s->dirty = true;
    xSemaphoreGive(s->lock);
}

static void scroll_view(ssh_t *s, int d)
{
    xSemaphoreTake(s->lock, portMAX_DELAY);
    if (!s->alt) {
        s->view += d;
        if (s->view > s->sb_count) s->view = s->sb_count;
        if (s->view < 0) s->view = 0;
    }
    s->dirty = true;
    xSemaphoreGive(s->lock);
}

static void send_str(ssh_t *s, const char *str)
{
    xSemaphoreTake(s->lock, portMAX_DELAY);
    tx_push(s, str, strlen(str));
    if (s->view) { s->view = 0; s->dirty = true; }
    xSemaphoreGive(s->lock);
}

static void paste(ssh_t *s)
{
    int n;
    const char *c = clip_get(&n);
    if (!c || s->state != ST_OPEN) return;
    xSemaphoreTake(s->lock, portMAX_DELAY);
    for (int i = 0; i < n; i++) { char ch = c[i] == '\n' ? '\r' : c[i]; tx_push(s, &ch, 1); }
    xSemaphoreGive(s->lock);
}

enum { CMD_PASTE = 1, CMD_FONT0, CMD_FONT1, CMD_FONT2, CMD_FULL, CMD_CONNECT, CMD_DISCONNECT };
static void menu_cmd(void *ctx, int cmd);
static void popup(ssh_t *s, int x, int y)
{
    static menu_item_t items[] = {
        {.label = "&Paste\tCtrl+Shift+V", .cmd = CMD_PASTE},
        {.label = "-"},
        {.label = "&Small text (4x6)", .cmd = CMD_FONT0},
        {.label = "&Medium text (5x8)", .cmd = CMD_FONT1},
        {.label = "&Large text (6x10)", .cmd = CMD_FONT2},
        {.label = "&Full screen\tAlt+Enter", .cmd = CMD_FULL},
        {.label = "-"},
        {.label = "&Connect...", .cmd = CMD_CONNECT},
        {.label = "&Disconnect", .cmd = CMD_DISCONNECT},
        {.label = NULL}};
    for (int i = 0; i < TERM_FONTS; i++) items[2 + i].flags = s->font == i ? MI_RADIO | MI_CHECKED : MI_RADIO;
    items[0].flags = s->state == ST_OPEN ? 0 : MI_DISABLED;
    items[5].flags = (s->win->flags & WIN_FULLSCREEN) ? MI_CHECKED : 0;
    items[7].flags = s->state == ST_IDLE ? 0 : MI_DISABLED;
    items[8].flags = s->state == ST_OPEN ? 0 : MI_DISABLED;
    menu_popup(items, x, y, false, menu_cmd, s);
}

static bool term_key(widget_t *w, const event_t *e)
{
    ssh_t *s = w->win->user;
    if (!e->down) return false;
    uint8_t m = e->mods;
    if (e->key == K_MENU) { rect_t r; wm_client_rect(w->win, &r); popup(s, r.x + 8, r.y + 8); return true; }
    if ((m & MOD_SHIFT) && (e->key == K_PGUP || e->key == K_PGDN)) {
        const term_font_t *f = &term_fonts[s->font];
        scroll_view(s, (e->key == K_PGUP ? 1 : -1) * (w->r.h / f->h / 2));
        return true;
    }
    if ((m & MOD_CTRL) && (m & MOD_SHIFT) && e->key == K_V) { paste(s); return true; }
    if ((m & MOD_ALT) && (e->key == K_ENTER || e->key == K_KP_ENTER)) { menu_cmd(s, CMD_FULL); return true; }
    if (s->state != ST_OPEN) {
        if (s->state == ST_IDLE && (e->key == K_ENTER || e->key == K_KP_ENTER)) menu_cmd(s, CMD_CONNECT);
        return true;
    }
    const char *seq = NULL;
    bool app = s->appcursor;
    switch (e->key) {
    case K_UP: seq = app ? "\033OA" : "\033[A"; break;
    case K_DOWN: seq = app ? "\033OB" : "\033[B"; break;
    case K_RIGHT: seq = app ? "\033OC" : "\033[C"; break;
    case K_LEFT: seq = app ? "\033OD" : "\033[D"; break;
    case K_HOME: seq = app ? "\033OH" : "\033[H"; break;
    case K_END: seq = app ? "\033OF" : "\033[F"; break;
    case K_INS: seq = "\033[2~"; break;
    case K_DEL: seq = "\033[3~"; break;
    case K_PGUP: seq = "\033[5~"; break;
    case K_PGDN: seq = "\033[6~"; break;
    case K_F1: seq = "\033OP"; break;
    case K_F2: seq = "\033OQ"; break;
    case K_F3: seq = "\033OR"; break;
    case K_F4: seq = "\033OS"; break;
    case K_F5: seq = "\033[15~"; break;
    case K_F6: seq = "\033[17~"; break;
    case K_F7: seq = "\033[18~"; break;
    case K_F8: seq = "\033[19~"; break;
    case K_F9: seq = "\033[20~"; break;
    case K_F10: seq = "\033[21~"; break;
    case K_F11: seq = "\033[23~"; break;
    case K_F12: seq = "\033[24~"; break;
    case K_ENTER: case K_KP_ENTER: seq = "\r"; break;
    case K_BKSP: seq = (m & MOD_ALT) ? "\033\177" : "\177"; break;
    case K_TAB: seq = (m & MOD_SHIFT) ? "\033[Z" : "\t"; break;
    case K_ESC: seq = "\033"; break;
    }
    if (seq) {
        // modified cursor keys: ESC [ 1 ; mod X
        if ((m & (MOD_CTRL | MOD_SHIFT | MOD_ALT)) && e->key >= K_RIGHT && e->key <= K_UP) {
            char b[12];
            int mod = 1 + ((m & MOD_SHIFT) ? 1 : 0) + ((m & MOD_ALT) ? 2 : 0) + ((m & MOD_CTRL) ? 4 : 0);
            snprintf(b, sizeof(b), "\033[1;%d%c", mod, seq[2]);
            send_str(s, b);
        } else send_str(s, seq);
        return true;
    }
    char c = e->ch;
    if (m & (MOD_CTRL | MOD_ALT)) c = input_usage_to_char(e->key, m & MOD_SHIFT);
    if (!c) return false;
    if (m & MOD_CTRL) {
        if (c >= 'a' && c <= 'z') c -= 'a' - 1;
        else if (c >= '@' && c <= '_') c -= '@';
        else if (c == ' ' || c == '2') c = 0;
        else if (c == '/' || c == '-') c = 0x1F;
        else return false;
    }
    char b[3];
    int n = 0;
    if (m & MOD_ALT) b[n++] = 27;
    b[n++] = c;
    xSemaphoreTake(s->lock, portMAX_DELAY);
    tx_push(s, b, n);
    if (s->view) { s->view = 0; s->dirty = true; }
    xSemaphoreGive(s->lock);
    return true;
}

static void term_mouse(widget_t *w, int type, int x, int y, int btn, int clicks)
{
    ssh_t *s = w->win->user;
    if (type == EV_WHEEL) scroll_view(s, btn * 3);
    else if (type == EV_MOUSE_DOWN && btn == BTN_RIGHT) {
        rect_t r;
        wm_client_rect(w->win, &r);
        popup(s, r.x + x, r.y + y);
    } else if (type == EV_MOUSE_DOWN) ui_focus(w);
}

static const canvas_ops_t term_ops = {term_paint, term_key, term_mouse};

static void tick(void *arg)
{
    ssh_t *s = arg;
    if (s->title_dirty && s->win) {
        s->title_dirty = false;
        char t[64];
        xSemaphoreTake(s->lock, portMAX_DELAY);
        snprintf(t, sizeof(t), "SSH - %s", s->title);
        xSemaphoreGive(s->lock);
        wm_set_title(s->win, t);
    }
    if (s->dirty) { s->dirty = false; ui_invalidate(s->canvas); }
}

typedef struct { widget_t *host, *port, *user; ssh_t *s; } conn_dlg_t;

static void conn_btn(widget_t *w, int code)
{
    conn_dlg_t *c = w->win->user;
    if (w->id == ID_OK) {
        const char *h = ui_textfield_get(c->host);
        int p = atoi(ui_textfield_get(c->port));
        const char *u = ui_textfield_get(c->user);
        if (!h[0] || !u[0] || p <= 0 || p > 65535) {
            msgbox(w->win, "SSH", "Give a host, a user name and a port (1 to 65535).", MB_WARN, MB_OK);
            return;
        }
        strlcpy(c->s->host, h, sizeof(c->s->host));
        strlcpy(c->s->user, u, sizeof(c->s->user));
        c->s->port = p;
    }
    wm_end_modal(w->win, w->id);
}

static bool connect_dialog(ssh_t *s)
{
    window_t *d = wm_create("SSH: connect to", 250, 122, WIN_DIALOG);
    d->owner = s->win;
    conn_dlg_t c = {.s = s};
    d->user = &c;
    char port[8];
    snprintf(port, sizeof(port), "%d", s->port);
    ui_label(d, 8, 12, 50, 14, "&Host:");
    c.host = ui_textfield(d, 60, 8, 182, s->host, sizeof(s->host) - 1);
    ui_label(d, 8, 38, 50, 14, "&User:");
    c.user = ui_textfield(d, 60, 34, 110, s->user, sizeof(s->user) - 1);
    ui_label(d, 176, 38, 30, 14, "P&ort:");
    c.port = ui_textfield(d, 206, 34, 36, port, 5);
    ui_label(d, 8, 62, 234, 14, "Keys: put id_ecdsa or id_rsa in /System/ssh");
    widget_t *ok = ui_button(d, 92, 90, 72, 22, "Connect", conn_btn);
    ok->id = ID_OK;
    widget_t *ca = ui_button(d, 170, 90, 72, 22, "Cancel", conn_btn);
    ca->id = ID_CANCEL;
    d->def_btn = ok; d->cancel_btn = ca;
    d->focus = s->host[0] && s->user[0] ? ok : c.host;
    if (!s->host[0]) ui_textfield_select_all(c.host);
    bool r = wm_run_modal(d) == ID_OK;
    if (r) ini_save(s);
    return r;
}

static void menu_cmd(void *ctx, int cmd)
{
    ssh_t *s = ctx;
    if (!alive(s)) return;
    switch (cmd) {
    case CMD_PASTE: paste(s); break;
    case CMD_FONT0: case CMD_FONT1: case CMD_FONT2:
        s->font = cmd - CMD_FONT0;
        layout(s);
        ini_save(s);
        break;
    case CMD_FULL: {
        window_t *w = s->win;
        bool on = !(w->flags & WIN_FULLSCREEN);
        wm_fullscreen(w, on);
        if (!on) wm_maximize(w, true);   // back to how it opened
        wm_activate(w);
        layout(s);
        break;
    }
    case CMD_CONNECT:
        if (s->state == ST_IDLE && connect_dialog(s) && alive(s)) {
            char t[96];
            snprintf(t, sizeof(t), "SSH - %s@%s", s->user, s->host);
            wm_set_title(s->win, t);
            start(s);
        }
        break;
    case CMD_DISCONNECT:
        if (s->state == ST_OPEN) send_str(s, "\004");   // ^D: most shells log out
        break;
    }
}

static void on_resize(window_t *w) { if (w->user) layout(w->user); }

static void on_destroy(window_t *w)
{
    ssh_t *s = w->user;
    if (!s) return;
    timer_del(s->timer);
    w->user = NULL;
    xSemaphoreTake(s->lock, portMAX_DELAY);
    s->quit = true;
    s->win = NULL;
    bool running = s->task_running;
    xSemaphoreGive(s->lock);
    if (!running) ssh_free(s);
}

static void first_connect(void *arg)
{
    ssh_t *s = arg;
    if (alive(s)) menu_cmd(s, CMD_CONNECT);
}

void app_ssh(const char *arg)
{
    if (!s_pal[15]) pal_init();
    ssh_t *s = calloc(1, sizeof(ssh_t));
    if (!s) return;
    s->lock = xSemaphoreCreateMutex();
    s->buf[0] = heap_caps_calloc(TR_MAX * TC_MAX, sizeof(cell_t), MALLOC_CAP_SPIRAM);
    s->buf[1] = heap_caps_calloc(TR_MAX * TC_MAX, sizeof(cell_t), MALLOC_CAP_SPIRAM);
    s->sb = heap_caps_calloc(SB_MAX * TC_MAX, sizeof(cell_t), MALLOC_CAP_SPIRAM);
    if (!s->lock || !s->buf[0] || !s->buf[1] || !s->sb) {
        if (s->lock) vSemaphoreDelete(s->lock);
        heap_caps_free(s->buf[0]); heap_caps_free(s->buf[1]); heap_caps_free(s->sb); free(s);
        msgbox(NULL, "SSH", "Not enough memory.", MB_ERROR, MB_OK);
        return;
    }
    ini_load(s);
    if (arg && arg[0]) {   // user@host[:port]
        char tmp[100];
        strlcpy(tmp, arg, sizeof(tmp));
        char *h = strchr(tmp, '@');
        if (h) { *h++ = 0; strlcpy(s->user, tmp, sizeof(s->user)); } else h = tmp;
        char *p = strrchr(h, ':');
        if (p) { *p++ = 0; s->port = atoi(p) > 0 ? atoi(p) : 22; }
        strlcpy(s->host, h, sizeof(s->host));
    }
    s->rows = 24; s->cols = 80;
    term_reset(s);
    window_t *w = wm_create("SSH", 300, 180, WIN_RESIZABLE | WIN_GUI_ESC);   // ANY is Esc (vi...)
    w->icon = &icon16_terminal;
    w->user = s;
    w->min_w = 160; w->min_h = 80;
    s->win = w;
    s->canvas = ui_canvas(w, 0, 0, 300, 180, &term_ops, true);
    s->canvas->flags |= WF_WANT_CHARS | WF_WANT_ENTER | WF_WANT_ESC | WF_WANT_TAB | WF_WANT_ARROWS | WF_CARET;
    s->canvas->flags &= ~WF_WANT_KEYUP;
    w->on_resize = on_resize;
    w->on_destroy = on_destroy;
    w->focus = s->canvas;
    wm_show(w);
    wm_maximize(w, true);
    layout(s);
    xSemaphoreTake(s->lock, portMAX_DELAY);
    term_reset(s);
    xSemaphoreGive(s->lock);
    say(s, "SSH client. Right-click or the Menu key: text size, paste, connect.");
    say(s, "Alt+Enter: full screen. Shift+PgUp/PgDn scroll back. The ANY key is Esc, Ctrl+Esc opens the Bevel menu.");
    s->timer = timer_add(40, true, tick, s);
    ev_call(first_connect, s);   // after this window is up
}
