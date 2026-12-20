// Settings (saved to the drive), the picture viewer (BMP and PNG, dithered) and the terminal.
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/stat.h>
#include "wm.h"
#include "apps.h"
#include "os.h"
#include "comp.h"
#include "fsutil.h"
#include "image.h"
#include "esp_heap_caps.h"
#include "launchers.h"

// ================================================================ settings

#define SETTINGS_FILE DISK_ROOT "/System/settings.ini"

static const struct { const char *name; uint8_t color; } s_colors[] = {
    {"Hill (picture)", SHELL_WALLPAPER},
    {"Teal", RGB222(0, 2, 2)}, {"Navy", RGB222(0, 0, 2)}, {"Slate", RGB222(1, 1, 2)}, {"Forest", RGB222(0, 1, 0)},
    {"Plum", RGB222(1, 0, 1)}, {"Maroon", RGB222(1, 0, 0)}, {"Olive", RGB222(1, 1, 0)}, {"Storm", RGB222(0, 1, 1)},
    {"Grey", RGB222(1, 1, 1)}, {"Black", RGB222(0, 0, 0)}, {"Sky", RGB222(1, 2, 3)}, {"Sand", RGB222(2, 2, 1)},
};
#define NCOLORS ((int)(sizeof(s_colors) / sizeof(s_colors[0])))

void settings_load(void)
{
    int n;
    char *s = fs_read_all(SETTINGS_FILE, &n);
    if (!s) return;
    for (char *line = strtok(s, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        if (launchers_setting(line, eq + 1)) continue;
        int v = atoi(eq + 1);
        if (!strcmp(line, "desktop") && ((v >= 0 && v < 64) || v == SHELL_WALLPAPER)) shell_desktop_color = v;
        else if (!strcmp(line, "mouse_speed") && v >= 1 && v <= 10) input_mouse_speed = v;
        else if (!strcmp(line, "repeat_delay") && v >= 100 && v <= 1000) input_repeat_delay = v;
        else if (!strcmp(line, "repeat_rate") && v >= 2 && v <= 50) input_repeat_rate = v;
    }
    free(s);
}

bool settings_save(void)
{
    // temp file + rename: an unplugged cable never leaves half a settings file
    FILE *f = fopen(SETTINGS_FILE ".tmp", "wb");
    if (!f) return false;
    fprintf(f, "desktop=%d\nmouse_speed=%d\nrepeat_delay=%d\nrepeat_rate=%d\n", shell_desktop_color, input_mouse_speed,
            input_repeat_delay, input_repeat_rate);
    launchers_save(f);
    if (fclose(f) != 0) return false;
    unlink(SETTINGS_FILE);
    return rename(SETTINGS_FILE ".tmp", SETTINGS_FILE) == 0;
}

static window_t *s_set;
static struct { widget_t *colors, *speed, *delay, *rate, *test; uint8_t old_color; int old_speed, old_delay, old_rate; } s_sd;

static void colors_get(widget_t *lv, int i, lv_item_t *it) { it->text = s_colors[i].name; }

static void set_apply(widget_t *w, int code)
{
    int i = ui_listview_sel(s_sd.colors);
    if (i >= 0 && s_colors[i].color != shell_desktop_color) { shell_desktop_color = s_colors[i].color; comp_invalidate_all(); }
    input_mouse_speed = ui_slider_get(s_sd.speed);
    input_repeat_delay = 100 + ui_slider_get(s_sd.delay) * 100;
    input_repeat_rate = ui_slider_get(s_sd.rate) * 5;
    // preview swatch
    for (widget_t *x = s_set->widgets; x; x = x->next) if (!strcmp(x->cls->name, "canvas")) ui_invalidate(x);
}

static void swatch_paint(widget_t *w, gfx_t *g)
{
    if (shell_desktop_color == SHELL_WALLPAPER && wallpaper_ready()) wallpaper_preview(g, 0, 0, w->r.w, w->r.h);
    else gfx_fill(g, 0, 0, w->r.w, w->r.h, shell_desktop_color == SHELL_WALLPAPER ? C_TEAL : shell_desktop_color);
    ui_draw_sunken(g, 0, 0, w->r.w, w->r.h);
    gfx_bitmap(g, (w->r.w - 32) / 2, 5, &icon32_folder);
}
static const canvas_ops_t swatch_ops = {swatch_paint, NULL, NULL};

static void set_ok(widget_t *b, int code)
{
    set_apply(b, 0);
    if (!settings_save()) msgbox(b->win, "Settings", "The settings are in use but could not be saved to the drive.", MB_WARN, MB_OK);
    wm_destroy(s_set);
}

static void set_cancel(widget_t *b, int code)
{
    shell_desktop_color = s_sd.old_color;
    input_mouse_speed = s_sd.old_speed;
    input_repeat_delay = s_sd.old_delay;
    input_repeat_rate = s_sd.old_rate;
    comp_invalidate_all();
    wm_destroy(s_set);
}

static bool set_close(window_t *w) { set_cancel(NULL, 0); return false; }
static void set_buttons(widget_t *b, int code) { app_buttons(NULL); }
static void set_destroy(window_t *w) { s_set = NULL; }

void app_settings(const char *arg)
{
    if (s_set) { wm_activate(s_set); return; }
    window_t *w = wm_create("Settings", 284, 186, WIN_DIALOG);
    w->icon = &icon16_settings;
    s_set = w;
    s_sd.old_color = shell_desktop_color; s_sd.old_speed = input_mouse_speed;
    s_sd.old_delay = input_repeat_delay; s_sd.old_rate = input_repeat_rate;

    ui_groupbox(w, 4, 2, 276, 76, "Desktop");
    ui_label(w, 12, 16, 100, 14, "&Picture or colour:");
    s_sd.colors = ui_listview(w, 12, 30, 140, 42, colors_get);
    ui_listview_set_count(s_sd.colors, NCOLORS);
    for (int i = 0; i < NCOLORS; i++) if (s_colors[i].color == shell_desktop_color) ui_listview_select(s_sd.colors, i);
    s_sd.colors->on_action = set_apply;
    ui_canvas(w, 158, 30, 114, 42, &swatch_ops, false);

    ui_groupbox(w, 4, 80, 276, 78, "Pointer and keys");
    ui_label(w, 12, 98, 90, 14, "Pointer &speed:");
    s_sd.speed = ui_slider(w, 104, 92, 168, 1, 10, input_mouse_speed);
    s_sd.speed->on_action = set_apply;
    ui_label(w, 12, 118, 90, 14, "Repeat &delay:");
    s_sd.delay = ui_slider(w, 104, 112, 168, 1, 8, (input_repeat_delay - 100) / 100);
    s_sd.delay->on_action = set_apply;
    ui_label(w, 12, 138, 90, 14, "Repeat &rate:");
    s_sd.rate = ui_slider(w, 104, 132, 168, 1, 8, input_repeat_rate / 5);
    s_sd.rate->on_action = set_apply;

    ui_button(w, 4, 162, 110, 22, "Colour &buttons...", set_buttons);
    widget_t *ok = ui_button(w, 128, 162, 72, 22, "OK", set_ok);
    widget_t *ca = ui_button(w, 206, 162, 74, 22, "Cancel", set_cancel);
    w->def_btn = ok; w->cancel_btn = ca;
    w->on_close = set_close;
    w->on_destroy = set_destroy;
    w->focus = s_sd.colors;
    wm_show(w);
}

// ================================================================ picture viewer

typedef struct {
    window_t *win;
    widget_t *canvas;
    uint8_t *px;
    int w, h, zoom, sx, sy;
    bool drag;
    int dx, dy;
} viewer_t;

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }

// Load a BMP and convert it to RGB222 with Floyd-Steinberg dithering. Returns NULL and sets *err.
uint8_t *bmp_load(const char *path, int *out_w, int *out_h, const char **err)
{
    FILE *f = fopen(path, "rb");
    *err = "The file could not be opened.";
    if (!f) return NULL;
    uint8_t hdr[54];
    uint8_t *out = NULL, *row = NULL, *rgb = NULL;
    int16_t *e0 = NULL, *e1 = NULL;
    uint8_t pal[256][4];
    *err = "This is not a BMP picture.";
    if (fread(hdr, 1, 54, f) != 54 || hdr[0] != 'B' || hdr[1] != 'M') goto done;
    uint32_t data_off = rd32(hdr + 10), hsize = rd32(hdr + 14);
    int w = (int32_t)rd32(hdr + 18), h = (int32_t)rd32(hdr + 22);
    int bpp = rd16(hdr + 28);
    uint32_t comp = rd32(hdr + 30);
    bool flip = h > 0;
    if (h < 0) h = -h;
    *err = "This kind of BMP is not supported (only uncompressed 1, 4, 8, 24 and 32 bit).";
    if ((comp != 0 && !(comp == 3 && bpp == 32)) || (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 24 && bpp != 32)) goto done;
    *err = "The picture is too large (the limit is 2048 x 2048).";
    if (w <= 0 || h <= 0 || w > 2048 || h > 2048) goto done;
    if (bpp <= 8) {
        int ncol = rd32(hdr + 46);
        if (ncol <= 0 || ncol > 256) ncol = 1 << bpp;
        fseek(f, 14 + hsize, SEEK_SET);
        memset(pal, 0, sizeof(pal));
        if (fread(pal, 4, ncol, f) != (size_t)ncol) { *err = "The picture file is damaged."; goto done; }
    }
    int stride = ((w * bpp + 31) / 32) * 4;
    *err = "Not enough memory for this picture.";
    out = heap_caps_malloc(w * h, MALLOC_CAP_SPIRAM);
    row = heap_caps_malloc(stride, MALLOC_CAP_SPIRAM);
    rgb = heap_caps_malloc(w * 3, MALLOC_CAP_SPIRAM);
    e0 = heap_caps_calloc((w + 2) * 3, sizeof(int16_t), MALLOC_CAP_SPIRAM);
    e1 = heap_caps_calloc((w + 2) * 3, sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!out || !row || !rgb || !e0 || !e1) { free(out); out = NULL; goto done; }
    for (int y = 0; y < h; y++) {
        // rows are stored bottom-up; read them in display order so the dither runs top-down
        int file_row = flip ? h - 1 - y : y;
        fseek(f, data_off + (long)file_row * stride, SEEK_SET);
        if (fread(row, 1, stride, f) != (size_t)stride) { *err = "The picture file is damaged."; free(out); out = NULL; goto done; }
        memset(e1, 0, (w + 2) * 3 * sizeof(int16_t));
        for (int x = 0; x < w; x++) {
            uint8_t *c = rgb + x * 3;
            if (bpp >= 24) { const uint8_t *p = row + x * (bpp / 8); c[0] = p[2]; c[1] = p[1]; c[2] = p[0]; }
            else {
                int idx = bpp == 8 ? row[x] : bpp == 4 ? (row[x >> 1] >> ((x & 1) ? 0 : 4)) & 15 : (row[x >> 3] >> (7 - (x & 7))) & 1;
                c[0] = pal[idx][2]; c[1] = pal[idx][1]; c[2] = pal[idx][0];
            }
        }
        img_dither_row(rgb, w, out + y * w, e0, e1);
        int16_t *t = e0; e0 = e1; e1 = t;
    }
    *out_w = w; *out_h = h;
    *err = NULL;
done:
    free(row); free(rgb); free(e0); free(e1);
    fclose(f);
    return out;
}

uint8_t *img_load(const char *path, int *out_w, int *out_h, const char **err)
{
    uint8_t magic[4] = {0};
    FILE *f = fopen(path, "rb");
    if (f) { fread(magic, 1, 4, f); fclose(f); }
    if (magic[0] == 0x89 && magic[1] == 'P' && magic[2] == 'N' && magic[3] == 'G') return png_load(path, out_w, out_h, err);
    return bmp_load(path, out_w, out_h, err);
}

static void view_clamp(viewer_t *v)
{
    int vw = v->canvas->r.w / v->zoom, vh = v->canvas->r.h / v->zoom;
    if (v->sx > v->w - vw) v->sx = v->w - vw;
    if (v->sy > v->h - vh) v->sy = v->h - vh;
    if (v->sx < 0) v->sx = 0;
    if (v->sy < 0) v->sy = 0;
}

static void view_paint(widget_t *w, gfx_t *g)
{
    viewer_t *v = w->win->user;
    int z = v->zoom;
    int iw = v->w * z, ih = v->h * z;
    int ox = iw < w->r.w ? (w->r.w - iw) / 2 : -v->sx * z;
    int oy = ih < w->r.h ? (w->r.h - ih) / 2 : -v->sy * z;
    if (iw < w->r.w || ih < w->r.h) gfx_fill(g, 0, 0, w->r.w, w->r.h, C_DKGREY);
    if (z == 1) { gfx_blit(g, ox, oy, v->w, v->h, v->px, v->w); return; }
    // zoomed: expand one source row at a time, only the rows inside the clip
    uint8_t line[VGA_W];
    int y_first = (g->cy0 - g->oy - oy) / z, y_last = (g->cy1 - 1 - g->oy - oy) / z;
    int x_first = (g->cx0 - g->ox - ox) / z, x_last = (g->cx1 - 1 - g->ox - ox) / z;
    if (y_first < 0) y_first = 0;
    if (x_first < 0) x_first = 0;
    if (y_last >= v->h) y_last = v->h - 1;
    if (x_last >= v->w) x_last = v->w - 1;
    if (x_last < x_first) return;
    int n = (x_last - x_first + 1) * z;
    if (n > VGA_W) n = VGA_W;
    for (int y = y_first; y <= y_last; y++) {
        const uint8_t *s = v->px + y * v->w + x_first;
        for (int i = 0; i < n; i++) line[i] = s[i / z];
        for (int k = 0; k < z; k++) gfx_blit(g, ox + x_first * z, oy + y * z + k, n, 1, line, n);
    }
}

static void view_zoom(viewer_t *v, int z)
{
    if (z < 1) z = 1;
    if (z > 4) z = 4;
    if (z == v->zoom) return;
    // keep the centre in place
    int cx = v->sx + v->canvas->r.w / v->zoom / 2, cy = v->sy + v->canvas->r.h / v->zoom / 2;
    v->zoom = z;
    v->sx = cx - v->canvas->r.w / z / 2;
    v->sy = cy - v->canvas->r.h / z / 2;
    view_clamp(v);
    ui_invalidate(v->canvas);
}

static bool view_key(widget_t *w, const event_t *e)
{
    viewer_t *v = w->win->user;
    if (!e->down) return false;
    int step = (e->mods & MOD_CTRL) ? 1 : 24;
    switch (e->key) {
    case K_LEFT: v->sx -= step; break;
    case K_RIGHT: v->sx += step; break;
    case K_UP: v->sy -= step; break;
    case K_DOWN: v->sy += step; break;
    case K_PGUP: v->sy -= w->r.h / v->zoom; break;
    case K_PGDN: v->sy += w->r.h / v->zoom; break;
    case K_HOME: v->sx = v->sy = 0; break;
    case K_END: v->sx = v->w; v->sy = v->h; break;
    case K_ESC: wm_close(w->win); return true;
    default:
        if (e->ch == '+' || e->ch == '=') { view_zoom(v, v->zoom + 1); return true; }
        if (e->ch == '-') { view_zoom(v, v->zoom - 1); return true; }
        return false;
    }
    view_clamp(v);
    ui_invalidate(w);
    return true;
}

static void view_mouse(widget_t *w, int type, int x, int y, int btn, int clicks)
{
    viewer_t *v = w->win->user;
    if (type == EV_MOUSE_DOWN && btn == BTN_LEFT) {
        if (clicks == 2) { view_zoom(v, v->zoom >= 4 ? 1 : v->zoom + 1); return; }
        v->drag = true; v->dx = x; v->dy = y;
    } else if (type == EV_MOUSE_MOVE && v->drag) {
        int mx = (v->dx - x) / v->zoom, my = (v->dy - y) / v->zoom;
        if (mx || my) { v->sx += mx; v->sy += my; v->dx -= mx * v->zoom; v->dy -= my * v->zoom; view_clamp(v); ui_invalidate(w); }
    } else if (type == EV_MOUSE_UP) v->drag = false;
    else if (type == EV_WHEEL) { v->sy -= btn * 24; view_clamp(v); ui_invalidate(w); }
}
static const canvas_ops_t view_ops = {view_paint, view_key, view_mouse};

static void view_resize(window_t *w)
{
    viewer_t *v = w->user;
    ui_set_rect(v->canvas, 0, 0, wm_client_w(w), wm_client_h(w));
    view_clamp(v);
}
static void view_destroy(window_t *w) { viewer_t *v = w->user; free(v->px); free(v); }

void app_viewer(const char *arg)
{
    char path[300] = "";
    if (arg && arg[0]) strlcpy(path, arg, sizeof(path));
    else {
        strcpy(path, DISK_ROOT "/Pictures/x");
        if (!file_dialog(NULL, false, "Open Picture", path, sizeof(path))) return;
    }
    const char *err;
    int iw, ih;
    wm_busy(true);
    uint8_t *px = img_load(path, &iw, &ih, &err);
    wm_busy(false);
    if (!px) { msgbox(NULL, "Picture Viewer", err, MB_ERROR, MB_OK); return; }
    viewer_t *v = calloc(1, sizeof(viewer_t));
    v->px = px; v->w = iw; v->h = ih; v->zoom = 1;
    int cw = iw < 160 ? 160 : iw > 600 ? 600 : iw, ch = ih < 100 ? 100 : ih > 400 ? 400 : ih;
    char title[96];
    snprintf(title, sizeof(title), "%s (%d x %d) - Picture Viewer", fs_basename(path), iw, ih);
    window_t *w = wm_create(title, cw, ch, WIN_RESIZABLE);
    w->icon = &icon16_image;
    w->user = v;
    v->win = w;
    v->canvas = ui_canvas(w, 0, 0, cw, ch, &view_ops, true);
    w->on_resize = view_resize;
    w->on_destroy = view_destroy;
    wm_show(w);
}

// ================================================================ terminal

#define T_COLS 35   // 72 x 22 on the 640x480 VGA original
#define T_ROWS 11
#define T_HIST 200
typedef struct {
    window_t *win;
    widget_t *canvas;
    char (*lines)[T_COLS + 1];
    int head, count;        // ring of T_HIST lines
    int scroll;             // lines scrolled back
    char input[160];
    int ilen;
    char cwd[256];
    char last[160];
} term_t;

static void term_newline(term_t *t)
{
    t->head = (t->head + 1) % T_HIST;
    t->lines[t->head][0] = 0;
    if (t->count < T_HIST) t->count++;
}

static void term_puts(term_t *t, const char *s)
{
    char *line = t->lines[t->head];
    int n = strlen(line);
    for (; *s; s++) {
        if (*s == '\r') continue;
        if (*s == '\n') { term_newline(t); line = t->lines[t->head]; n = 0; continue; }
        if (n >= T_COLS) { term_newline(t); line = t->lines[t->head]; n = 0; }
        line[n++] = *s == '\t' ? ' ' : *s;
        line[n] = 0;
    }
}

static void term_printf(term_t *t, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    term_puts(t, buf);
}

static void term_path(term_t *t, const char *arg, char *out, int n)
{
    char tmp[300];
    if (!arg || !arg[0]) { strlcpy(out, t->cwd, n); return; }
    if (arg[0] == '/') snprintf(tmp, sizeof(tmp), "%s%s", DISK_ROOT, arg);
    else fs_join(tmp, sizeof(tmp), t->cwd, arg);
    // resolve . and ..
    char *parts[32];
    int np = 0;
    for (char *p = strtok(tmp + strlen(DISK_ROOT), "/"); p && np < 32; p = strtok(NULL, "/")) {
        if (!strcmp(p, ".")) continue;
        if (!strcmp(p, "..")) { if (np) np--; continue; }
        parts[np++] = p;
    }
    strlcpy(out, DISK_ROOT, n);
    for (int i = 0; i < np; i++) { strlcat(out, "/", n); strlcat(out, parts[i], n); }
}

static const char *term_show(const char *path) { return path[strlen(DISK_ROOT)] ? path + strlen(DISK_ROOT) : "/"; }

static void term_exec(term_t *t, char *line)
{
    char *argv[4] = {0};
    int argc = 0;
    for (char *p = line; *p && argc < 4;) {
        while (*p == ' ') p++;
        if (!*p) break;
        if (*p == '"') { argv[argc++] = ++p; while (*p && *p != '"') p++; }
        else { argv[argc++] = p; if (argc == 4) break; while (*p && *p != ' ') p++; }
        if (*p) *p++ = 0;
    }
    if (!argc) return;
    const char *c = argv[0];
    char a[300], b[300];
    if (!strcmp(c, "help")) {
        term_puts(t, "ls [dir]    list a folder        cd <dir>   change folder\n"
                     "cat <file>  show a text file     pwd        show the current folder\n"
                     "mkdir <d>   make a folder        rm <name>  delete a file or folder\n"
                     "cp <a> <b>  copy                 mv <a> <b> move or rename\n"
                     "edit <f>    open in the editor   run <app>  start a program\n"
                     "open <f>    open with its app    echo <txt> print text\n"
                     "mem         memory in use        df         drive space\n"
                     "ver         version              uptime     time since power-on\n"
                     "clear       clear the screen     exit       close the terminal\n");
    } else if (!strcmp(c, "ls") || !strcmp(c, "dir")) {
        term_path(t, argv[1], a, sizeof(a));
        fs_entry_t *list;
        int n = fs_list(a, &list);
        if (n < 0) { term_printf(t, "ls: no such folder: %s\n", argv[1] ? argv[1] : ""); return; }
        for (int i = 0; i < n; i++) {
            char sz[24] = "<folder>";
            if (!list[i].is_dir) os_fmt_size(sz, sizeof(sz), list[i].size);
            term_printf(t, "%12s  %s\n", sz, list[i].name);
        }
        term_printf(t, "%d item%s\n", n, n == 1 ? "" : "s");
        free(list);
    } else if (!strcmp(c, "cd")) {
        term_path(t, argv[1] ? argv[1] : "/", a, sizeof(a));
        if (fs_is_dir(a)) strlcpy(t->cwd, a, sizeof(t->cwd)); else term_printf(t, "cd: no such folder: %s\n", argv[1]);
    } else if (!strcmp(c, "pwd")) {
        term_printf(t, "%s\n", term_show(t->cwd));
    } else if (!strcmp(c, "cat") || !strcmp(c, "type")) {
        if (!argv[1]) { term_puts(t, "cat: which file?\n"); return; }
        term_path(t, argv[1], a, sizeof(a));
        int n;
        char *s = fs_is_dir(a) ? NULL : fs_read_all(a, &n);
        if (!s) { term_printf(t, "cat: cannot read %s\n", argv[1]); return; }
        if (n > 16000) { s[16000] = 0; }
        for (int i = 0; s[i]; i++) if ((unsigned char)s[i] < 32 && s[i] != '\n' && s[i] != '\t' && s[i] != '\r') s[i] = '.';
        term_puts(t, s);
        if (n && s[n > 16000 ? 15999 : n - 1] != '\n') term_puts(t, "\n");
        free(s);
    } else if (!strcmp(c, "mkdir")) {
        if (!argv[1]) { term_puts(t, "mkdir: which name?\n"); return; }
        term_path(t, argv[1], a, sizeof(a));
        if (mkdir(a, 0777) != 0) term_printf(t, "mkdir: cannot create %s\n", argv[1]);
    } else if (!strcmp(c, "rm") || !strcmp(c, "del") || !strcmp(c, "rmdir")) {
        if (!argv[1]) { term_puts(t, "rm: which name?\n"); return; }
        term_path(t, argv[1], a, sizeof(a));
        if (!strcmp(a, DISK_ROOT) || !fs_exists(a)) term_printf(t, "rm: no such file: %s\n", argv[1]);
        else if (!fs_delete(a)) term_printf(t, "rm: cannot delete %s\n", argv[1]);
    } else if (!strcmp(c, "cp") || !strcmp(c, "mv")) {
        if (!argv[1] || !argv[2]) { term_printf(t, "%s: needs a source and a destination\n", c); return; }
        term_path(t, argv[1], a, sizeof(a));
        term_path(t, argv[2], b, sizeof(b));
        if (fs_is_dir(b)) { char tmp[300]; fs_join(tmp, sizeof(tmp), b, fs_basename(a)); strlcpy(b, tmp, sizeof(b)); }
        if (!fs_exists(a)) term_printf(t, "%s: no such file: %s\n", c, argv[1]);
        else if (c[0] == 'c' ? !fs_copy(a, b) : rename(a, b) != 0) term_printf(t, "%s: failed\n", c);
    } else if (!strcmp(c, "edit")) {
        term_path(t, argv[1], a, sizeof(a));
        app_editor(argv[1] ? a : NULL);
    } else if (!strcmp(c, "open") || !strcmp(c, "run")) {
        if (!argv[1]) { term_printf(t, "%s: which file?\n", c); return; }
        term_path(t, argv[1], a, sizeof(a));
        if (!fs_exists(a) && c[0] == 'r') { snprintf(b, sizeof(b), DISK_ROOT "/Apps/%s", argv[1]); strlcpy(a, b, sizeof(a)); if (!fs_exists(a)) strlcat(a, ".elf", sizeof(a)); }
        if (!fs_exists(a)) term_printf(t, "%s: no such file: %s\n", c, argv[1]);
        else if (fs_is_dir(a)) app_files(a);
        else os_open_file(t->win, a);
    } else if (!strcmp(c, "echo")) {
        for (int i = 1; i < argc; i++) term_printf(t, "%s%s", argv[i], i < argc - 1 ? " " : "");
        term_puts(t, "\n");
    } else if (!strcmp(c, "mem")) {
        term_printf(t, "internal RAM: %u KB free of %u KB (largest block %u KB)\n",
                    (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024), (unsigned)(heap_caps_get_total_size(MALLOC_CAP_INTERNAL) / 1024),
                    (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
        term_printf(t, "PSRAM:        %u KB free of %u KB\n", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
                    (unsigned)(heap_caps_get_total_size(MALLOC_CAP_SPIRAM) / 1024));
    } else if (!strcmp(c, "df")) {
        os_sd_summary(a, sizeof(a));
        term_printf(t, "%s\n", a);
    } else if (!strcmp(c, "ver")) {
        term_puts(t, OS_NAME " " OS_VERSION " on ESP32-S3\n");
    } else if (!strcmp(c, "uptime")) {
        uint32_t s = os_uptime_ms() / 1000;
        term_printf(t, "%u:%02u:%02u\n", (unsigned)(s / 3600), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
    } else if (!strcmp(c, "clear") || !strcmp(c, "cls")) {
        t->count = 1; t->lines[t->head][0] = 0;
    } else if (!strcmp(c, "exit")) {
        wm_close(t->win);
    } else {
        term_printf(t, "%s: unknown command. Type help for the list.\n", c);
    }
}

static void term_paint(widget_t *w, gfx_t *g)
{
    term_t *t = w->win->user;
    gfx_fill(g, 0, 0, w->r.w, w->r.h, C_BLACK);
    int rows = (w->r.h - 4) / 16;
    // the prompt line is drawn after the history
    char prompt[300];
    snprintf(prompt, sizeof(prompt), "%s> %.*s", term_show(t->cwd), t->ilen, t->input);
    int plen = strlen(prompt);
    int prows = t->scroll ? 0 : plen / T_COLS + 1;
    int hist = t->lines[t->head][0] ? t->count : t->count - 1;  // finished lines
    int show = rows - prows;
    int first = hist - show - t->scroll;
    if (first < 0) first = 0;
    int y = 2;
    for (int i = first; i < hist - t->scroll && i < first + show; i++, y += 16) {
        int idx = (t->head - (t->count - 1) + i + T_HIST * 2) % T_HIST;
        gfx_text(g, 4, y, t->lines[idx], -1, FONT_MONO, RGB222(2, 2, 2));
    }
    if (!t->scroll) {
        for (int off = 0; off <= plen; off += T_COLS, y += 16) {
            int n = plen - off > T_COLS ? T_COLS : plen - off;
            gfx_text(g, 4, y, prompt + off, n, FONT_MONO, C_GREEN);
            if (off + T_COLS > plen && ui_focused(w) && ui_caret_on()) gfx_fill(g, 4 + n * 8, y + 13, 8, 2, C_GREEN);
        }
    }
}

static bool term_key(widget_t *w, const event_t *e)
{
    term_t *t = w->win->user;
    if (!e->down || (e->mods & MOD_ALT)) return false;
    if (e->mods & MOD_CTRL) {
        if (e->key == K_V) { int n; const char *c = clip_get(&n); for (int i = 0; i < n && t->ilen < (int)sizeof(t->input) - 1 && c[i] >= 32; i++) t->input[t->ilen++] = c[i]; }
        else if (e->key == K_L) { t->count = 1; t->lines[t->head][0] = 0; }
        else return false;
        ui_invalidate(w);
        return true;
    }
    switch (e->key) {
    case K_ENTER: case K_KP_ENTER: {
        t->input[t->ilen] = 0;
        t->scroll = 0;
        term_printf(t, "%s> %s\n", term_show(t->cwd), t->input);
        char cmd[160];
        strcpy(cmd, t->input);
        if (t->ilen) strcpy(t->last, t->input);
        t->ilen = 0;
        window_t *win = w->win;
        term_exec(t, cmd);
        if (!wm_valid(win) || (win->flags & WIN_DEAD)) return true;
        break;
    }
    case K_BKSP: if (t->ilen) t->ilen--; break;
    case K_UP: strcpy(t->input, t->last); t->ilen = strlen(t->input); break;
    case K_DOWN: t->ilen = 0; break;
    case K_PGUP: t->scroll += 10; if (t->scroll > t->count - 5) t->scroll = t->count > 5 ? t->count - 5 : 0; break;
    case K_PGDN: t->scroll -= 10; if (t->scroll < 0) t->scroll = 0; break;
    case K_ESC: t->ilen = 0; break;
    default:
        if (e->ch >= 32 && e->ch < 127 && t->ilen < (int)sizeof(t->input) - 1) { t->input[t->ilen++] = e->ch; t->scroll = 0; }
        else return false;
    }
    ui_invalidate(w);
    return true;
}

static void term_mouse(widget_t *w, int type, int x, int y, int btn, int clicks)
{
    term_t *t = w->win->user;
    if (type != EV_WHEEL) return;
    t->scroll += btn * 3;
    if (t->scroll < 0) t->scroll = 0;
    if (t->scroll > t->count - 5) t->scroll = t->count > 5 ? t->count - 5 : 0;
    ui_invalidate(w);
}
static const canvas_ops_t term_ops = {term_paint, term_key, term_mouse};

static void term_resize(window_t *w)
{
    term_t *t = w->user;
    ui_set_rect(t->canvas, 0, 0, wm_client_w(w), wm_client_h(w));
}
static void term_destroy(window_t *w) { term_t *t = w->user; free(t->lines); free(t); }

void app_terminal(const char *arg)
{
    term_t *t = calloc(1, sizeof(term_t));
    t->lines = heap_caps_calloc(T_HIST, T_COLS + 1, MALLOC_CAP_SPIRAM);
    t->count = 1;
    strcpy(t->cwd, DISK_ROOT);
    window_t *w = wm_create("Terminal", T_COLS * 8 + 8, T_ROWS * 16 + 4, WIN_RESIZABLE);
    w->icon = &icon16_terminal;
    w->user = t;
    t->win = w;
    t->canvas = ui_canvas(w, 0, 0, T_COLS * 8 + 8, T_ROWS * 16 + 4, &term_ops, true);
    t->canvas->flags |= WF_WANT_CHARS | WF_WANT_ENTER | WF_WANT_ESC | WF_CARET;
    t->canvas->flags &= ~WF_WANT_KEYUP;
    w->on_resize = term_resize;
    w->on_destroy = term_destroy;
    w->min_w = 300; w->min_h = 120;
    term_puts(t, OS_NAME " terminal. Type help for the commands.\n");
    wm_show(w);
}
