// The Communicator's six colour buttons (F1-F6) as launchers. A button opens its program unless
// the window in front uses that key itself (F2 renames in Files, F5 refreshes...), and the LANA
// module's LED and the badge's five LEDs take the button's colour for a moment. Chosen in the "Communicator" window,
// saved with the other settings (button1=Help ... button6=Sound Recorder). The same window sets the
// keyboard backlight (comm_backlight=0..100), written again each time the Communicator is found,
// and the brightness of its green LED D8 when it shows Caps Lock (comm_caps_led=0..255).
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "wm.h"
#include "apps.h"
#include "os.h"
#include "launchers.h"
#include "badge_hw.h"

void badge_comm_led(uint8_t r, uint8_t g, uint8_t b);   // badge_input.c
void badge_comm_led_idle(void);
void badge_comm_backlight(int pct);
void badge_comm_backlight_keep(int pct);
int badge_comm_backlight_get(void);
void badge_comm_caps_led(int level);
void badge_comm_caps_preview(bool on);
void badge_comm_firmware_text(char *out, int n);
bool settings_save(void);                                // app_misc.c

// Colours as the Communicator firmware shows them for Fn + F1..F6
const launcher_colour_t launcher_colours[LAUNCHERS] = {
    {"Red", 0xff, 0x00, 0x00, C_RED},
    {"Orange", 0xff, 44, 0x00, C_ORANGE},
    {"Yellow", 0xff, 0xff, 0x00, C_YELLOW},
    {"Green", 0x00, 0xff, 0x00, C_GREEN},
    {"Blue", 0x00, 0x00, 0xff, C_BLUE},
    {"Purple", 0x80, 0x00, 0x80, C_PURPLE},
};

static char s_app[LAUNCHERS][24] = {"Help", "Files", "Editor", "Terminal", "Browser", "Sound Recorder"};
static int s_led_timer = -1;
static int s_backlight = -1;                             // saved setting, -1: leave it alone
static int s_caps_led = 255;                             // D8 brightness while Caps Lock is on
static uint8_t s_saved[HW_LEDS][3];                      // the badge LEDs before a flash

const char *launcher_app(int i) { return i >= 0 && i < LAUNCHERS ? s_app[i] : ""; }

static bool known_app(const char *name)
{
    if (!name[0]) return true;                               // "(nothing)"
    for (int i = 0; i < os_app_count; i++) if (!strcmp(os_apps[i].name, name)) return true;
    return false;
}

void launcher_set_app(int i, const char *name)
{
    if (i < 0 || i >= LAUNCHERS || !known_app(name)) return;
    strlcpy(s_app[i], name, sizeof(s_app[i]));
}

static void led_back(void *arg)
{
    s_led_timer = -1;
    badge_comm_led_idle();
    for (int i = 0; i < HW_LEDS; i++) hw_led_set(i, s_saved[i][0], s_saved[i][1], s_saved[i][2]);
    hw_led_show();
}

void launcher_flash(int i)
{
    if (i < 0 || i >= LAUNCHERS) return;
    const launcher_colour_t *c = &launcher_colours[i];
    badge_comm_led(c->r, c->g, c->b);
    if (s_led_timer >= 0) timer_del(s_led_timer);
    else for (int k = 0; k < HW_LEDS; k++) hw_led_get(k, &s_saved[k][0], &s_saved[k][1], &s_saved[k][2]);
    for (int k = 0; k < HW_LEDS; k++) hw_led_set(k, c->r, c->g, c->b);   // the badge's five LEDs too
    hw_led_show();
    s_led_timer = timer_add(1500, false, led_back, NULL);
}

bool launcher_key(const event_t *e)
{
    if (!e->down || e->repeat || (e->mods & (MOD_CTRL | MOD_ALT | MOD_GUI))) return false;
    if (e->key < K_F1 || e->key > K_F6) return false;
    int i = e->key - K_F1;
    if (!s_app[i][0]) return false;
    if (menu_is_open()) menu_close_all();
    launcher_flash(i);
    app_launch_name(s_app[i], NULL);
    return true;
}

// ---------------------------------------------------------------- settings file

bool launchers_setting(const char *key, const char *val)
{
    if (!strcmp(key, "comm_caps_led")) {
        int v = atoi(val);
        if (v >= 0 && v <= 255) { s_caps_led = v; badge_comm_caps_led(v); }
        return true;
    }
    if (!strcmp(key, "comm_backlight")) {
        int v = atoi(val);
        if (v >= 0 && v <= 100) { s_backlight = v; badge_comm_backlight_keep(v); }
        return true;
    }
    if (strncmp(key, "button", 6) || key[6] < '1' || key[6] > '0' + LAUNCHERS || key[7]) return false;
    launcher_set_app(key[6] - '1', val);
    return true;
}

void launchers_save(FILE *f)
{
    for (int i = 0; i < LAUNCHERS; i++) fprintf(f, "button%d=%s\n", i + 1, s_app[i]);
    if (s_backlight >= 0) fprintf(f, "comm_backlight=%d\n", s_backlight);
    fprintf(f, "comm_caps_led=%d\n", s_caps_led);
}

// ---------------------------------------------------------------- "Communicator" window

static window_t *s_win;
static widget_t *s_btns, *s_apps, *s_bl_slider, *s_bl_label, *s_caps_slider, *s_caps_label;
static int s_old_bl, s_old_cur, s_old_caps, s_preview_timer = -1;
static char s_old[LAUNCHERS][24];
static int s_choices[64], s_nchoices;                    // os_apps indexes, -1 = (nothing)

static void btns_get(widget_t *lv, int i, lv_item_t *it)
{
    static char key[LAUNCHERS][4];
    snprintf(key[i], sizeof(key[i]), "F%d", i + 1);
    it->text = launcher_colours[i].name;
    it->col[0] = key[i];
    it->col[1] = s_app[i][0] ? s_app[i] : "(nothing)";
}

static void apps_get(widget_t *lv, int i, lv_item_t *it)
{
    int a = s_choices[i];
    it->text = a < 0 ? "(nothing)" : os_apps[a].name;
    it->icon = a < 0 ? NULL : os_apps[a].icon16;
}

static void show_choice(void)
{
    int b = ui_listview_sel(s_btns);
    if (b < 0) return;
    for (int i = 0; i < s_nchoices; i++) {
        const char *n = s_choices[i] < 0 ? "" : os_apps[s_choices[i]].name;
        if (!strcmp(n, s_app[b])) { ui_listview_select(s_apps, i); return; }
    }
}

static void on_button(widget_t *w, int code)
{
    show_choice();
    launcher_flash(ui_listview_sel(s_btns));
}

static void on_app(widget_t *w, int code)
{
    int b = ui_listview_sel(s_btns), a = ui_listview_sel(s_apps);
    if (b < 0 || a < 0) return;
    launcher_set_app(b, s_choices[a] < 0 ? "" : os_apps[s_choices[a]].name);
    ui_invalidate(s_btns);
}

static void bl_label(void)
{
    char t[40];
    if (badge_comm_backlight_get() < 0) snprintf(t, sizeof(t), "Backlight (not connected):");
    else snprintf(t, sizeof(t), "Backlight %d%%:", ui_slider_get(s_bl_slider) * 20);
    ui_set_text(s_bl_label, t);
}

static void on_backlight(widget_t *w, int code)
{
    int v = ui_slider_get(s_bl_slider) * 20;
    s_backlight = v;
    badge_comm_backlight_keep(v);
    bl_label();
}

static void caps_label(void)
{
    char t[40];
    snprintf(t, sizeof(t), "Caps Lock LED %d%%:", ui_slider_get(s_caps_slider) * 20);
    ui_set_text(s_caps_label, t);
}

static void preview_end(void *arg) { s_preview_timer = -1; badge_comm_caps_preview(false); }

static void on_caps(widget_t *w, int code)
{
    s_caps_led = ui_slider_get(s_caps_slider) * 51;           // 0, 20% ... 100% of 255
    badge_comm_caps_led(s_caps_led);
    badge_comm_caps_preview(true);                           // light D8 a moment to show it
    if (s_preview_timer >= 0) timer_del(s_preview_timer);
    s_preview_timer = timer_add(1500, false, preview_end, NULL);
    caps_label();
}

static void on_ok(widget_t *w, int code)
{
    if (!settings_save()) msgbox(s_win, "Communicator", "The choice is in use but could not be saved to the drive.", MB_WARN, MB_OK);
    wm_destroy(s_win);
}

static void on_cancel(widget_t *w, int code)
{
    memcpy(s_app, s_old, sizeof(s_app));
    s_caps_led = s_old_caps;
    badge_comm_caps_led(s_old_caps);
    if (s_backlight != s_old_bl) {
        s_backlight = s_old_bl;
        badge_comm_backlight_keep(s_old_bl);
        if (s_old_bl < 0 && badge_comm_backlight_get() >= 0) badge_comm_backlight(s_old_cur);
    }
    wm_destroy(s_win);
}

static widget_t *s_fw_label;
static int s_fw_timer = -1;

// the firmware version, and whether it is connected at all (it can be plugged in meanwhile)
static void fw_label(void *arg)
{
    char t[48];
    badge_comm_firmware_text(t, sizeof(t));
    bool two = strchr(t, '\n') != NULL;                     // "(update needed)" on a second line
    ui_set_rect(s_fw_label, 6, two ? 157 : 164, 120, two ? 28 : 14);
    ui_set_text(s_fw_label, t);
    bl_label();
}

static bool on_close(window_t *w) { on_cancel(NULL, 0); return false; }
static void on_destroy(window_t *w)
{
    if (s_fw_timer >= 0) { timer_del(s_fw_timer); s_fw_timer = -1; }
    if (s_preview_timer >= 0) { timer_del(s_preview_timer); s_preview_timer = -1; }
    badge_comm_caps_preview(false);
    s_win = NULL;
}

void app_buttons(const char *arg)
{
    if (s_win) { wm_activate(s_win); return; }
    memcpy(s_old, s_app, sizeof(s_app));
    s_old_bl = s_backlight;
    s_old_caps = s_caps_led;
    s_old_cur = badge_comm_backlight_get();
    s_nchoices = 0;
    s_choices[s_nchoices++] = -1;
    for (int i = 0; i < os_app_count && s_nchoices < 64; i++)
        if (!(os_apps[i].flags & APP_HIDDEN) && strcmp(os_apps[i].name, "Communicator")) s_choices[s_nchoices++] = i;

    window_t *w = wm_create("Communicator", 284, 186, WIN_DIALOG);
    w->icon = &icon16_settings;
    s_win = w;
    ui_label(w, 6, 4, 272, 14, "Each &colour button opens:");
    s_btns = ui_listview(w, 6, 20, 150, 90, btns_get);
    static const char *const titles[] = {"Button", "Key", "Opens"};
    static const int widths[] = {46, 24, 76};
    ui_listview_columns(s_btns, 3, titles, widths);
    ui_listview_set_count(s_btns, LAUNCHERS);
    s_btns->on_action = on_button;
    s_apps = ui_listview(w, 162, 20, 116, 90, apps_get);
    ui_listview_set_count(s_apps, s_nchoices);
    s_apps->on_action = on_app;
    int cur = s_backlight >= 0 ? s_backlight : badge_comm_backlight_get();
    s_bl_label = ui_label(w, 6, 118, 130, 14, "");
    s_bl_slider = ui_slider(w, 136, 112, 142, 0, 5, cur > 0 ? (cur + 10) / 20 : 0);
    s_bl_slider->on_action = on_backlight;
    bl_label();
    s_caps_label = ui_label(w, 6, 140, 130, 14, "");
    s_caps_slider = ui_slider(w, 136, 134, 142, 0, 5, (s_caps_led + 25) / 51);
    s_caps_slider->on_action = on_caps;
    caps_label();
    s_fw_label = ui_label(w, 6, 164, 120, 14, "");
    fw_label(NULL);
    s_fw_timer = timer_add(1000, true, fw_label, NULL);
    widget_t *ok = ui_button(w, 128, 160, 72, 22, "OK", on_ok);
    widget_t *ca = ui_button(w, 206, 160, 72, 22, "Cancel", on_cancel);
    w->def_btn = ok; w->cancel_btn = ca;
    w->on_close = on_close;
    w->on_destroy = on_destroy;
    ui_listview_select(s_btns, 0);
    show_choice();
    w->focus = s_btns;
    wm_show(w);
}
