// Badge: the Fri3d badge's LEDs and sensors in one window, sized for its 296x240 panel.
// Top: a bubble level driven by the accelerometer, and live readings (acceleration, rotation,
// temperature, battery, IR, joystick). Bottom: the five RGB LEDs (click one to change its
// colour), an animated rainbow, brightness, the status LED and the buzzer.
#include <stdio.h>
#include <string.h>
#include "apps.h"
#include "os.h"
#include "badge_hw.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static window_t *s_win;
static widget_t *s_level, *s_info, *s_swatch, *s_bright, *s_status, *s_rainbow_btn;
static int s_timer;
static bool s_rainbow;
static int s_phase;
static hw_imu_t s_imu;
static bool s_imu_ok;
static hw_battery_t s_bat;
static bool s_bat_ok;
static uint32_t s_ir_last, s_ir_rate;

// colours a click cycles through (RGB 0..255) and their closest RGB222 for the swatch
static const uint8_t s_cols[][3] = {
    {0, 0, 0}, {255, 0, 0}, {255, 96, 0}, {255, 220, 0}, {0, 255, 0}, {0, 200, 255}, {0, 0, 255}, {180, 0, 255}, {255, 255, 255},
};
#define NCOLS ((int)(sizeof(s_cols) / sizeof(s_cols[0])))
static int s_pick[HW_LEDS] = {1, 3, 4, 5, 7};

static uint8_t to222(uint8_t r, uint8_t g, uint8_t b) { return RGB222((r + 42) / 85, (g + 42) / 85, (b + 42) / 85); }

static void hsv(int h, uint8_t *r, uint8_t *g, uint8_t *b)   // h 0..1535, full saturation and value
{
    int x = h % 256, s = h / 256 % 6;
    int up = x, down = 255 - x;
    switch (s) {
    case 0: *r = 255; *g = up; *b = 0; break;
    case 1: *r = down; *g = 255; *b = 0; break;
    case 2: *r = 0; *g = 255; *b = up; break;
    case 3: *r = 0; *g = down; *b = 255; break;
    case 4: *r = up; *g = 0; *b = 255; break;
    default: *r = 255; *g = 0; *b = down; break;
    }
}

static void apply_leds(void)
{
    for (int i = 0; i < HW_LEDS; i++) {
        if (s_rainbow) {
            uint8_t r, g, b;
            hsv((s_phase + i * 307) % 1536, &r, &g, &b);
            hw_led_set(i, r, g, b);
        } else {
            hw_led_set(i, s_cols[s_pick[i]][0], s_cols[s_pick[i]][1], s_cols[s_pick[i]][2]);
        }
    }
    hw_led_show();
    if (s_swatch) ui_invalidate(s_swatch);
}

// ---------------------------------------------------------------- bubble level

static void level_paint(widget_t *w, gfx_t *g)
{
    int W = w->r.w, H = w->r.h, cx = W / 2, cy = H / 2, R = W / 2 - 4;
    gfx_fill(g, 0, 0, W, H, C_BLACK);
    ui_draw_sunken(g, 0, 0, W, H);
    // rings (midpoint circles) and cross hair
    for (int rr = R; rr >= R / 2; rr -= R / 2) {
        int x = rr, y = 0, err = 1 - rr;
        while (x >= y) {
            static const int8_t sx[8] = {1, 1, -1, -1, 1, 1, -1, -1}, sy[8] = {1, -1, 1, -1, 1, -1, 1, -1};
            for (int k = 0; k < 8; k++) {
                int px = k < 4 ? x : y, py = k < 4 ? y : x;
                gfx_pixel(g, cx + sx[k] * px, cy + sy[k] * py, C_DKGREY);
            }
            y++;
            if (err < 0) err += 2 * y + 1; else { x--; err += 2 * (y - x) + 1; }
        }
    }
    gfx_hline(g, cx - R, cy, 2 * R + 1, C_DKGREY);
    gfx_vline(g, cx, cy - R, 2 * R + 1, C_DKGREY);
    if (!s_imu_ok) {
        gfx_text(g, cx - gfx_text_w("no sensor", -1, FONT_UI) / 2, cy - 6, "no sensor", -1, FONT_UI, C_GREY);
        return;
    }
    // the bubble goes to the high side: opposite to the gravity's x/y components
    int bx = -s_imu.acc_mg[0] * R / 1000, by = s_imu.acc_mg[1] * R / 1000;
    if (bx > R - 5) bx = R - 5;
    if (bx < -R + 5) bx = -R + 5;
    if (by > R - 5) by = R - 5;
    if (by < -R + 5) by = -R + 5;
    bool flat = bx > -6 && bx < 6 && by > -6 && by < 6;
    uint8_t c = flat ? C_GREEN : C_YELLOW;
    gfx_fill(g, cx + bx - 3, cy + by - 5, 7, 11, c);
    gfx_fill(g, cx + bx - 5, cy + by - 3, 11, 7, c);
    gfx_pixel(g, cx + bx - 2, cy + by - 2, C_WHITE);
}
static const canvas_ops_t level_ops = {level_paint, NULL, NULL};

// ---------------------------------------------------------------- readings

static void info_paint(widget_t *w, gfx_t *g)
{
    char l[64];
    int y = 2;
    gfx_fill(g, 0, 0, w->r.w, w->r.h, C_FACE);
#define LINE(...) do { snprintf(l, sizeof(l), __VA_ARGS__); gfx_text(g, 2, y, l, -1, FONT_UI, C_TEXT); y += 14; } while (0)
    if (s_imu_ok) {
        LINE("Tilt: %+d.%02d %+d.%02d %+d.%02d g", s_imu.acc_mg[0] / 1000, abs(s_imu.acc_mg[0]) % 1000 / 10,
             s_imu.acc_mg[1] / 1000, abs(s_imu.acc_mg[1]) % 1000 / 10, s_imu.acc_mg[2] / 1000, abs(s_imu.acc_mg[2]) % 1000 / 10);
        LINE("Spin: %+d %+d %+d deg/s", s_imu.gyro_dps[0], s_imu.gyro_dps[1], s_imu.gyro_dps[2]);
        LINE("Chip temperature: %d.%d C", s_imu.temp_c10 / 10, abs(s_imu.temp_c10) % 10);
    } else {
        LINE("Motion sensor: not found");
        y += 28;
    }
    if (s_bat_ok) {
        if (s_bat.usb) LINE("Battery: %d.%02d V (USB)", s_bat.mv / 1000, s_bat.mv % 1000 / 10);
        else LINE("Battery: %d.%02d V, %d%%", s_bat.mv / 1000, s_bat.mv % 1000 / 10, s_bat.percent);
    } else LINE("Battery: (busy: Wi-Fi is on)");
    LINE("Infrared: %s", s_ir_rate > 20 ? "signal!" : "quiet");
#undef LINE
}
static const canvas_ops_t info_ops = {info_paint, NULL, NULL};

// ---------------------------------------------------------------- LED swatches

#define SW 26
#define SW_GAP 30
static void swatch_paint(widget_t *w, gfx_t *g)
{
    gfx_fill(g, 0, 0, w->r.w, w->r.h, C_FACE);
    for (int i = 0; i < HW_LEDS; i++) {
        uint8_t r, gg, b;
        hw_led_get(i, &r, &gg, &b);
        int x = i * SW_GAP;
        ui_draw_sunken(g, x, 0, SW, SW);
        gfx_fill(g, x + 2, 2, SW - 4, SW - 4, to222(r, gg, b));
    }
    if (ui_focused(w)) gfx_dotted(g, 0, 0, HW_LEDS * SW_GAP - (SW_GAP - SW), SW, C_BLACK);
}

static void next_colour(int i)
{
    if (i < 0 || i >= HW_LEDS) return;
    s_rainbow = false;
    ui_set_text(s_rainbow_btn, "&Rainbow");
    s_pick[i] = (s_pick[i] + 1) % NCOLS;
    apply_leds();
}

static void swatch_mouse(widget_t *w, int type, int x, int y, int btn, int clicks)
{
    if (type != EV_MOUSE_DOWN) return;
    if (x % SW_GAP < SW) next_colour(x / SW_GAP);
}

static bool swatch_key(widget_t *w, const event_t *e)
{
    if (!e->down) return false;
    if (e->key >= K_1 && e->key <= K_5) { next_colour(e->key - K_1); return true; }
    return false;
}
static const canvas_ops_t swatch_ops = {swatch_paint, swatch_key, swatch_mouse};

// ---------------------------------------------------------------- buttons, timer

static void on_rainbow(widget_t *w, int code)
{
    s_rainbow = !s_rainbow;
    ui_set_text(w, s_rainbow ? "&Stop" : "&Rainbow");
    apply_leds();
}

static void on_off(widget_t *w, int code)
{
    s_rainbow = false;
    ui_set_text(s_rainbow_btn, "&Rainbow");
    for (int i = 0; i < HW_LEDS; i++) s_pick[i] = 0;
    apply_leds();
}

static void on_beep(widget_t *w, int code)
{
    static int n;
    static const int notes[] = {523, 659, 784, 1047};   // C E G C
    hw_beep(notes[n++ % 4], 120);
}

static void tick(void *arg)
{
    if (!s_win) return;
    s_imu_ok = hw_imu_read(&s_imu);
    static int slow;
    if (slow++ % 10 == 0) {   // once a second
        s_bat_ok = hw_battery_read(&s_bat);
        uint32_t e = hw_ir_edges();
        s_ir_rate = e - s_ir_last;
        s_ir_last = e;
    }
    int br = ui_slider_get(s_bright) * 10;
    bool changed = br != hw_led_get_brightness();
    hw_led_brightness(br);
    if (ui_checked(s_status) != hw_status_led_get()) hw_status_led(ui_checked(s_status));
    if (s_rainbow) { s_phase = (s_phase + 24) % 1536; changed = true; }
    if (changed) apply_leds();
    ui_invalidate(s_level);
    if (slow % 3 == 0) ui_invalidate(s_info);
}

static void on_destroy(window_t *w)
{
    timer_del(s_timer);
    s_win = NULL;
}

void app_badge(const char *arg)
{
    if (s_win) { wm_activate(s_win); return; }
    window_t *w = wm_create("Badge", 284, 186, 0);
    w->icon = &icon16_computer;
    s_win = w;
    s_level = ui_canvas(w, 4, 4, 80, 80, &level_ops, false);
    s_info = ui_canvas(w, 90, 4, 190, 80, &info_ops, false);
    ui_groupbox(w, 4, 88, 276, 96, "LEDs");
    s_swatch = ui_canvas(w, 14, 106, HW_LEDS * SW_GAP - (SW_GAP - SW), SW, &swatch_ops, true);
    ui_label(w, 170, 104, 100, 14, "&Brightness:");
    s_bright = ui_slider(w, 166, 118, 106, 1, 10, hw_led_get_brightness() / 10 ? hw_led_get_brightness() / 10 : 4);
    s_rainbow_btn = ui_button(w, 12, 142, 70, 22, s_rainbow ? "&Stop" : "&Rainbow", on_rainbow);
    ui_button(w, 86, 142, 50, 22, "&Off", on_off);
    ui_button(w, 140, 142, 54, 22, "B&eep", on_beep);
    s_status = ui_checkbox(w, 200, 146, 76, "S&tatus", hw_status_led_get());
    ui_label(w, 12, 166, 260, 14, "Click a LED (or keys 1-5) to change its colour.");
    w->on_destroy = on_destroy;
    s_imu_ok = hw_imu_read(&s_imu);
    s_bat_ok = hw_battery_read(&s_bat);
    s_ir_last = hw_ir_edges();
    apply_leds();
    s_timer = timer_add(100, true, tick, NULL);
    wm_show(w);
}

// ---------------------------------------------------------------- Retro-Go

// Retro-Go (the badge's emulator collection) lives in its own app partitions beside Bevel OS:
// "launcher", "retro-core" and "prboom-go" (see partitions.csv). Starting it makes "launcher" the
// boot partition and restarts; its "Boot Fri3d App" (START+MENU) sets "ota_0", Bevel OS, again.
void app_retrogo(const char *arg)
{
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, "launcher");
    esp_app_desc_t desc;
    if (!p || esp_ota_get_partition_description(p, &desc) != ESP_OK) {
        msgbox(NULL, "Retro-Go", "Retro-Go is not installed on this badge. See the README: tools/flash_retrogo.sh.", MB_WARN, MB_OK);
        return;
    }
    if (msgbox(NULL, "Retro-Go", "Restart into Retro-Go? To come back, choose \"Boot Fri3d App\" in its menu (START+MENU).",
               MB_ASK, MB_YESNO) != ID_YES) return;
    ESP_LOGI("retrogo", "selecting the launcher partition");
    if (esp_ota_set_boot_partition(p) != ESP_OK) {
        msgbox(NULL, "Retro-Go", "Could not select Retro-Go's partition.", MB_ERROR, MB_OK);
        return;
    }
    ESP_LOGI("retrogo", "boot partition set; saving settings");
    os_shutdown_prepare();
    ESP_LOGI("retrogo", "unmounting");
    storage_unmount();
    ESP_LOGI("retrogo", "restarting");
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
}
