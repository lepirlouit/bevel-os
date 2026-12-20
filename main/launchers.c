// The Communicator's six colour buttons (F1-F6) as launchers. A button opens its program unless
// the window in front uses that key itself (F2 renames in Files, F5 refreshes...), and the LANA
// module's LED and the badge's five LEDs take the button's colour for a moment. Chosen in the "Colour Buttons" window,
// saved with the other settings (button1=Help ... button6=Sound Recorder).
#include <stdio.h>
#include <string.h>
#include "wm.h"
#include "apps.h"
#include "os.h"
#include "launchers.h"
#include "badge_hw.h"

void badge_comm_led(uint8_t r, uint8_t g, uint8_t b);   // badge_input.c
void badge_comm_led_idle(void);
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
    if (strncmp(key, "button", 6) || key[6] < '1' || key[6] > '0' + LAUNCHERS || key[7]) return false;
    launcher_set_app(key[6] - '1', val);
    return true;
}

void launchers_save(FILE *f)
{
    for (int i = 0; i < LAUNCHERS; i++) fprintf(f, "button%d=%s\n", i + 1, s_app[i]);
}

// ---------------------------------------------------------------- "Colour Buttons" window

static window_t *s_win;
static widget_t *s_btns, *s_apps;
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

static void on_ok(widget_t *w, int code)
{
    if (!settings_save()) msgbox(s_win, "Colour Buttons", "The choice is in use but could not be saved to the drive.", MB_WARN, MB_OK);
    wm_destroy(s_win);
}

static void on_cancel(widget_t *w, int code)
{
    memcpy(s_app, s_old, sizeof(s_app));
    wm_destroy(s_win);
}

static bool on_close(window_t *w) { on_cancel(NULL, 0); return false; }
static void on_destroy(window_t *w) { s_win = NULL; }

void app_buttons(const char *arg)
{
    if (s_win) { wm_activate(s_win); return; }
    memcpy(s_old, s_app, sizeof(s_app));
    s_nchoices = 0;
    s_choices[s_nchoices++] = -1;
    for (int i = 0; i < os_app_count && s_nchoices < 64; i++)
        if (!(os_apps[i].flags & APP_HIDDEN) && strcmp(os_apps[i].name, "Colour Buttons")) s_choices[s_nchoices++] = i;

    window_t *w = wm_create("Colour Buttons", 284, 186, WIN_DIALOG);
    w->icon = &icon16_settings;
    s_win = w;
    ui_label(w, 6, 4, 272, 14, "Each colour button of the Communicator opens:");
    s_btns = ui_listview(w, 6, 20, 150, 136, btns_get);
    static const char *const titles[] = {"Button", "Key", "Opens"};
    static const int widths[] = {46, 24, 76};
    ui_listview_columns(s_btns, 3, titles, widths);
    ui_listview_set_count(s_btns, LAUNCHERS);
    s_btns->on_action = on_button;
    s_apps = ui_listview(w, 162, 20, 116, 136, apps_get);
    ui_listview_set_count(s_apps, s_nchoices);
    s_apps->on_action = on_app;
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
