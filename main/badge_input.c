// Input on the Fri3d Camp 2024 badge: joystick, six buttons and the Communicator add-on keyboard.
// Replaces the USB host input of the VGA original; everything ends up in the same input layer
// (input.c), so the window manager cannot tell a badge button from a USB mouse button.
//
// Two joystick modes, switched with START (shown as a toast on the panel):
//   pointer mode (default)            keys mode (games, lists, the editor)
//   joystick  moves the pointer       joystick  arrow keys
//   A         left button             A         Ctrl (Doom: fire)
//   B         right button            B         Space (Doom: use)
//   X  Esc    Y  Enter                X  Esc    Y  Enter
// In both modes:
//   MENU          the Bevel menu (Ctrl+Esc)
//   MENU + A      Alt+Tab (keep MENU held and press A again for the next window)
//   MENU + B      Alt+F4 (close the active window)
//   MENU + START  show the desktop (GUI+D)
//
// The Communicator (I2C address 0x38) sends 8-byte boot-protocol keyboard reports; its current
// firmware serves them at register 3, the first one sent them on any read. Both are handled, and
// the keyboard can be plugged in while the OS runs.
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "input.h"
#include "vga.h"
#include "os.h"
#include "board.h"
#include "wm.h"

static const char *TAG = "badge";

#define TICK_MS 10
#define JOY_DEAD 440          // dead zone, raw ADC counts around the centre (round, not per axis).
                              // Measured: a released stick comes back up to ~400 counts off.
                              // Full deflection is ~1700 counts from the centre.
#define JOY_STILL 60          // readings closer than this count as a stick at rest
#define JOY_RECENTRE_MS 600   // at rest this long: take it as the new centre
#define JOY_CENTRE_MIN 1300   // the centre always stays in this band of raw values
#define JOY_CENTRE_MAX 2500
#define JOY_RELEASE_STEP 80   // deflection falling faster than this per 10 ms = the stick was let go
#define JOY_RELEASE_PCT 90    // ... to below this % of the push's peak (tuned on a recorded trace)
#define JOY_SETTLE_MS 250     // after a release, the pointer waits at most this long for the stick to settle
#define KEY_ON 0.55f        // keys mode: deflection that presses an arrow key
#define KEY_OFF 0.35f       // ... and releases it

enum { B_A, B_B, B_X, B_Y, B_MENU, B_START, NBTN };
static const int s_btn_pin[NBTN] = {PIN_BTN_A, PIN_BTN_B, PIN_BTN_X, PIN_BTN_Y, PIN_BTN_MENU, PIN_BTN_START};
static const char *const s_btn_name[NBTN] = {"A", "B", "X", "Y", "MENU", "START"};

static adc_oneshot_unit_handle_t s_adc;
static int s_joy_cx = 2048, s_joy_cy = 2048;    // centre, measured at start
static int s_raw_x, s_raw_y;
static bool s_btn[NBTN], s_btn_raw_prev[NBTN];
static bool s_keys_mode;
static bool s_arrow[4];                         // right, left, down, up held (keys mode)
static float s_acc_x, s_acc_y;

static i2c_master_bus_handle_t s_i2c;
static i2c_master_dev_handle_t s_kbd;
static bool s_kbd_present, s_kbd_legacy;
static uint8_t s_kbd_last[8];
static int s_kbd_retry;
static uint8_t s_kbd_fw[3];                     // firmware version (register 0x00), 0.0.0 if unknown
static int s_kbd_scl_low;                       // failed looks in a row with SCL held low

// ---------------------------------------------------------------- firmware too old

// The Communicator firmware this OS needs: v1.0.1 (its I2C slave fixes; the LED, backlight and Caps
// Lock registers). The first one (v1.0.0) only sends key reports; the 2024 one ("Lana") has no I2C
// slave at all and holds SCL low.
#define COMM_FW_MIN 0x010001

static void comm_update_msg(void *arg)
{
    char t[320], have[16];
    if (arg) strcpy(have, "2024");
    else snprintf(have, sizeof(have), "v%d.%d.%d", s_kbd_fw[0], s_kbd_fw[1], s_kbd_fw[2]);
    if (!arg && !(s_kbd_fw[0] | s_kbd_fw[1] | s_kbd_fw[2])) strcpy(have, "v1.0.0");    // first firmware: no version
    // (the space in the address lets the text wrap there)
    snprintf(t, sizeof(t), "The Communicator's firmware (%s) is too old: %s It needs v%d.%d.%d or later.\n\n"
             "Unplug it from the badge, hold its BOOT button while plugging it into a computer, then run "
             "\"wchisp flash firmware.bin\" (from github.com/Fri3dCamp/ communicator_2024).",
             have, arg ? "the badge cannot talk to it at all." : "its lights and backlight do not work.",
             COMM_FW_MIN >> 16, COMM_FW_MIN >> 8 & 0xff, COMM_FW_MIN & 0xff);
    msgbox(NULL, "Communicator update needed", t, MB_WARN, MB_OK);
}

// Once per start of the OS: a message box in the GUI task.
static void comm_update_needed(bool no_i2c)
{
    static bool shown;
    if (shown) return;
    shown = true;
    ESP_LOGW(TAG, "Communicator firmware too old%s", no_i2c ? " (2024: SCL held low)" : "");
    ev_call(comm_update_msg, no_i2c ? (void *)1 : NULL);
}

// ---------------------------------------------------------------- joystick

static int adc_read(adc_channel_t ch)
{
    int v = 0;
    adc_oneshot_read(s_adc, ch, &v);
    return v;
}

// Raw reading, the mean of four conversions (the ADC is noisy by a few tens of counts).
static int adc_avg(adc_channel_t ch)
{
    int v = 0;
    for (int i = 0; i < 4; i++) v += adc_read(ch);
    return v / 4;
}

// Deflection in raw counts -> -1..1 outside the dead zone; raw high = +1. The dead zone is in
// absolute counts, because a released stick comes back to within a few hundred counts of the
// centre, whatever the centre is.
static float axis(int raw, int centre)
{
    int d = raw - centre;
    int span = d >= 0 ? 4095 - centre : centre;
    int m = d < 0 ? -d : d;
    if (m <= JOY_DEAD) return 0;
    float v = (float)(m - JOY_DEAD) / (span - JOY_DEAD > 1 ? span - JOY_DEAD : 1);
    if (v > 1) v = 1;
    return d < 0 ? -v : v;
}

// the band of raw values where the centre may be (see recentre)
static inline int band(int v) { return v < JOY_CENTRE_MIN ? JOY_CENTRE_MIN : v > JOY_CENTRE_MAX ? JOY_CENTRE_MAX : v; }

static void joystick_init(void)
{
    adc_oneshot_unit_init_cfg_t ucfg = {.unit_id = ADC_UNIT_1};
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&ucfg, &s_adc));
    adc_oneshot_chan_cfg_t ccfg = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
    ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc, ADC_CHANNEL_0, &ccfg));   // GPIO1, X
    ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc, ADC_CHANNEL_2, &ccfg));   // GPIO3, Y
    vTaskDelay(pdMS_TO_TICKS(20));
    int sx = 0, sy = 0;
    for (int i = 0; i < 32; i++) { sx += adc_read(ADC_CHANNEL_0); sy += adc_read(ADC_CHANNEL_2); }
    s_joy_cx = band(sx / 32); s_joy_cy = band(sy / 32);
    ESP_LOGI(TAG, "joystick centre %d, %d", s_joy_cx, s_joy_cy);
}

// The centre follows the stick when it is at rest: if both readings stay within JOY_STILL counts
// of each other for JOY_RECENTRE_MS inside the band where the stick can rest (measured: 1546-2168;
// a stick held hard over reads below 300 or above 3800), that is where the centre goes: halfway if
// it is near the old centre (the rest spot varies by a few hundred counts), all the way if it is
// far (the old centre was wrong). The centre never leaves that band, so a stick held hard over
// can never become the centre.

static void recentre(int x, int y)
{
    static int ax, ay, n, minx, maxx, miny, maxy;
    bool inside = x >= JOY_CENTRE_MIN && x <= JOY_CENTRE_MAX && y >= JOY_CENTRE_MIN && y <= JOY_CENTRE_MAX;
    if (!inside) { n = 0; return; }
    if (n == 0) { ax = ay = 0; minx = maxx = x; miny = maxy = y; }
    if (x < minx) minx = x;
    if (x > maxx) maxx = x;
    if (y < miny) miny = y;
    if (y > maxy) maxy = y;
    if (maxx - minx > JOY_STILL || maxy - miny > JOY_STILL) { n = 0; return; }
    ax += x; ay += y;
    if (++n >= JOY_RECENTRE_MS / TICK_MS) {
        int rx = ax / n, ry = ay / n;
        bool near = abs(rx - s_joy_cx) < 3 * JOY_DEAD / 2 && abs(ry - s_joy_cy) < 3 * JOY_DEAD / 2;
        s_joy_cx = band(near ? (s_joy_cx + rx) / 2 : rx);
        s_joy_cy = band(near ? (s_joy_cy + ry) / 2 : ry);
        n = 0;
    }
}

static void set_arrow(int i, bool on)
{
    static const uint8_t keys[4] = {K_RIGHT, K_LEFT, K_DOWN, K_UP};
    if (s_arrow[i] == on) return;
    s_arrow[i] = on;
    input_key(keys[i], on);
}

static void arrow_axis(float v, int pos, int neg)
{
    float th_p = s_arrow[pos] ? KEY_OFF : KEY_ON, th_n = s_arrow[neg] ? KEY_OFF : KEY_ON;
    set_arrow(pos, v > th_p);
    set_arrow(neg, v < -th_n);
}

// "joytrace N": record the next N polls (raw, centre, pointer step) for tuning
typedef struct { int16_t x, y, cx, cy; int8_t mx, my; } joy_sample_t;
static joy_sample_t *s_trace;
static volatile int s_trace_n, s_trace_len;
static int s_last_mx, s_last_my;

static void joystick_poll_inner(void);
static void joystick_poll(void)
{
    s_last_mx = s_last_my = 0;
    joystick_poll_inner();
    int i = s_trace_n;
    if (s_trace && i < s_trace_len) {
        s_trace[i] = (joy_sample_t){s_raw_x, s_raw_y, s_joy_cx, s_joy_cy, s_last_mx, s_last_my};
        s_trace_n = i + 1;
    }
}

void badge_joy_trace(int n)
{
    if (n <= 0 || n > 6000) n = 1500;
    joy_sample_t *t = heap_caps_malloc(n * sizeof(joy_sample_t), MALLOC_CAP_SPIRAM);
    if (!t) { serial_printf("no memory\n"); return; }
    s_trace_len = n; s_trace_n = 0; s_trace = t;
    while (s_trace_n < n) vTaskDelay(pdMS_TO_TICKS(50));
    s_trace = NULL;
    serial_printf("@@JOY %d\n", n);
    for (int i = 0; i < n; i++) serial_printf("%d %d %d %d %d %d\n", t[i].x, t[i].y, t[i].cx, t[i].cy, t[i].mx, t[i].my);
    free(t);
}

static void joystick_poll_inner(void)
{
    s_raw_x = adc_avg(ADC_CHANNEL_0);
    s_raw_y = adc_avg(ADC_CHANNEL_2);
    recentre(s_raw_x, s_raw_y);
    int ex = s_raw_x - s_joy_cx, ey = s_raw_y - s_joy_cy;
    int dist = (int)sqrtf((float)(ex * ex + ey * ey));
    // Release. Measured on the badge: let go, the stick springs back to the middle in 40-70 ms,
    // the deflection falling by 100-650 counts every 10 ms, and comes to rest up to ~400 counts
    // from where it rested last time. Easing off by hand is much slower. So a fast fall after a
    // real push stops the pointer at once; it stays still until the stick has settled, and that
    // spot becomes the centre (only if it is near the old one: a quick change of direction must
    // not move the centre).
    static int peak, settle, still, prev_x, prev_y, prev_dist;
    bool hold = false;
    if (settle > 0) {
        still = (abs(s_raw_x - prev_x) < JOY_STILL / 2 && abs(s_raw_y - prev_y) < JOY_STILL / 2) ? still + 1 : 0;
        settle--;
        if (still >= 3) {
            if (dist < 3 * JOY_DEAD / 2) { s_joy_cx = band(s_raw_x); s_joy_cy = band(s_raw_y); }
            settle = 0;
        } else if (dist > 2 * JOY_DEAD && dist > prev_dist) {
            settle = 0;                                   // pushed again
        }
        hold = settle > 0;
    } else if (peak > 2 * JOY_DEAD && prev_dist - dist > JOY_RELEASE_STEP && dist * 100 < peak * JOY_RELEASE_PCT) {
        settle = JOY_SETTLE_MS / TICK_MS;
        still = 0;
        peak = 0;
        hold = true;
    }
    prev_x = s_raw_x; prev_y = s_raw_y; prev_dist = dist;
    ex = s_raw_x - s_joy_cx; ey = s_raw_y - s_joy_cy;
    dist = hold ? 0 : (int)sqrtf((float)(ex * ex + ey * ey));
    if (dist > peak) peak = dist;
    if (dist <= JOY_DEAD) peak = 0;
    // round dead zone: nothing moves while the stick is within JOY_DEAD counts of the centre
    bool rest = dist <= JOY_DEAD;
    float dx = rest ? 0 : axis(s_raw_x, s_joy_cx);
    float dy = rest ? 0 : -axis(s_raw_y, s_joy_cy);    // high = up; the screen's y grows downwards
    if (s_keys_mode) {
        arrow_axis(dx, 0, 1);
        arrow_axis(dy, 2, 3);
        return;
    }
    if (dx == 0 && dy == 0) { s_acc_x = s_acc_y = 0; return; }
    // quadratic response: precise near the centre, about 300 px/s (one screen width a second)
    // at full deflection
    float gain = input_mouse_speed / 5.0f * TICK_MS / 1000.0f;
    s_acc_x += (dx < 0 ? -1 : 1) * (15 + 285 * dx * dx) * gain;
    s_acc_y += (dy < 0 ? -1 : 1) * (15 + 285 * dy * dy) * gain;
    if (dx == 0) s_acc_x = 0;
    if (dy == 0) s_acc_y = 0;
    int mx = (int)s_acc_x, my = (int)s_acc_y;
    if (!mx && !my) return;
    s_acc_x -= mx; s_acc_y -= my;
    s_last_mx = mx; s_last_my = my;
    int x, y;
    vga_cursor_get(&x, &y, NULL);
    input_mouse_abs(x + mx, y + my);
}

// ---------------------------------------------------------------- buttons

static bool s_menu_combo;   // MENU was used as a modifier during this press
static bool s_alt_held;     // MENU + A: Alt is down until MENU is released

static void tap(uint8_t k) { input_key(k, true); input_key(k, false); }

static void set_mode(bool keys)
{
    if (keys == s_keys_mode) return;
    // release whatever the old mode was holding
    for (int i = 0; i < 4; i++) set_arrow(i, false);
    if (s_btn[B_A]) { if (s_keys_mode) input_key(K_LCTRL, false); else input_mouse_buttons(input_buttons() & ~BTN_LEFT); }
    if (s_btn[B_B]) { if (s_keys_mode) input_key(K_SPACE, false); else input_mouse_buttons(input_buttons() & ~BTN_RIGHT); }
    s_keys_mode = keys;
    vga_toast(keys ? "Joystick: arrow keys" : "Joystick: pointer");
}

static void button(int b, bool down)
{
    bool menu = s_btn[B_MENU];
    switch (b) {
    case B_A:
        if (menu) {
            if (down) {
                s_menu_combo = true;
                if (!s_alt_held) { input_key(K_LALT, true); s_alt_held = true; }
                tap(K_TAB);
            }
            return;
        }
        if (s_keys_mode) input_key(K_LCTRL, down);
        else input_mouse_buttons(down ? (input_buttons() | BTN_LEFT) : (input_buttons() & ~BTN_LEFT));
        return;
    case B_B:
        if (menu) {
            if (down) { s_menu_combo = true; input_key(K_LALT, true); tap(K_F4); if (!s_alt_held) input_key(K_LALT, false); }
            return;
        }
        if (s_keys_mode) input_key(K_SPACE, down);
        else input_mouse_buttons(down ? (input_buttons() | BTN_RIGHT) : (input_buttons() & ~BTN_RIGHT));
        return;
    case B_X: input_key(K_ESC, down); return;
    case B_Y: input_key(K_ENTER, down); return;
    case B_START:
        if (menu) {
            if (down) {
                s_menu_combo = true;
                input_key(K_LGUI, true); tap(K_D); input_key(K_LGUI, false);   // show the desktop
            }
            return;
        }
        if (!down) set_mode(!s_keys_mode);
        return;
    case B_MENU:
        if (down) { s_menu_combo = false; return; }
        if (s_alt_held) { input_key(K_LALT, false); s_alt_held = false; }
        else if (!s_menu_combo) { input_key(K_LCTRL, true); tap(K_ESC); input_key(K_LCTRL, false); }
        return;
    }
}

static void buttons_init(void)
{
    for (int i = 0; i < NBTN; i++) {
        gpio_config_t c = {
            .pin_bit_mask = 1ULL << s_btn_pin[i],
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = s_btn_pin[i] == PIN_BTN_START ? GPIO_PULLUP_DISABLE : GPIO_PULLUP_ENABLE,
        };
        gpio_config(&c);
    }
}

static void buttons_poll(void)
{
    // a level must be seen on two polls in a row (10 ms debounce)
    for (int i = 0; i < NBTN; i++) {
        bool raw = gpio_get_level(s_btn_pin[i]) == 0;
        if (raw == s_btn_raw_prev[i] && raw != s_btn[i]) {
            button(i, raw);       // sees the old state of the other buttons, then:
            s_btn[i] = raw;
        }
        s_btn_raw_prev[i] = raw;
    }
}

// ---------------------------------------------------------------- Communicator keyboard

static void kbd_init(void)
{
    i2c_master_bus_config_t bc = {
        .i2c_port = -1,
        .sda_io_num = PIN_I2C_SDA,
        .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    if (i2c_new_master_bus(&bc, &s_i2c) != ESP_OK) { s_i2c = NULL; return; }
    // The Communicator's controller holds SCL low while it prepares a report: with the driver's
    // default SCL wait the transfer ends in a hardware timeout, and a late interrupt of that
    // aborted read then writes through a stale buffer pointer (panic in i2c_isr_receive_handler).
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = COMMUNICATOR_ADDR,
                              .scl_speed_hz = 100000, .scl_wait_us = 20000};
    if (i2c_master_bus_add_device(s_i2c, &dc, &s_kbd) != ESP_OK) s_kbd = NULL;
}

// Every transaction on this bus has a read in it. ESP-IDF 5.5's I2C master keeps a "contains read"
// flag set after a read that failed, and the next transaction without a read (i2c_master_probe,
// a plain transmit) then has its interrupt copy bytes through a null pointer: a panic in
// i2c_isr_receive_handler. So the keyboard is looked for by reading a report, not by probing.
static bool s_kbd_log;                                    // serial command "kbdlog 1"

// The LANA module's RGB LED (register 0x0e: R, G, B). Requests from any task are written by the
// badge task right after a successful report read: the write then carries a read too (see above).
static volatile uint32_t s_led_req = UINT32_MAX;         // 0x00RRGGBB, or none
static uint32_t s_led_idle;                               // its colour when the keyboard was found
void badge_comm_led(uint8_t r, uint8_t g, uint8_t b) { s_led_req = (uint32_t)r << 16 | g << 8 | b; }

// The keyboard backlight (register 0x0c, 0-100 little-endian; Fn+Space steps it by 20). s_bl_want
// is the setting, written again whenever the keyboard is found; s_bl the last value read.
static volatile int s_bl_req = -1, s_bl_want = -1, s_bl = -1;
void badge_comm_backlight(int pct) { if (pct >= 0 && pct <= 100) s_bl_req = pct; }
void badge_comm_backlight_keep(int pct) { s_bl_want = pct; if (pct >= 0) badge_comm_backlight(pct); }
int badge_comm_backlight_get(void) { return s_kbd_present ? s_bl : -1; }
void badge_comm_led_idle(void) { s_led_req = s_led_idle; }

static void kbd_backlight_apply(void)
{
    static int n;
    int v = s_bl_req;
    if (v >= 0) {
        s_bl_req = -1;
        const uint8_t w[3] = {0x0c, v & 0xff, v >> 8};
        uint8_t dummy;
        if (i2c_master_transmit_receive(s_kbd, w, 3, &dummy, 1, 50) == ESP_OK) s_bl = v;
        else i2c_master_bus_reset(s_i2c);
    } else if (++n >= 1000 / TICK_MS) {                   // follow Fn+Space once a second
        n = 0;
        static const uint8_t reg = 0x0c;
        uint8_t b[2];
        if (i2c_master_transmit_receive(s_kbd, &reg, 1, b, 2, 50) == ESP_OK) s_bl = b[0] | b[1] << 8;
        else i2c_master_bus_reset(s_i2c);
    }
}

// D8, the Communicator's green indicator LED (register 0x11, 0-255), shows Caps Lock at a chosen
// brightness; the Communicator settings window lights it for a preview while its slider moves.
static int s_caps_shown = -1;                             // the value last written
static volatile int s_caps_level = 255;
static volatile bool s_caps_preview;
void badge_comm_caps_led(int level) { if (level >= 0 && level <= 255) s_caps_level = level; }
void badge_comm_caps_preview(bool on) { s_caps_preview = on; }

static void kbd_caps_apply(void)
{
    int v = input_caps_lock() || s_caps_preview ? s_caps_level : 0;
    if (v == s_caps_shown) return;
    const uint8_t w[2] = {0x11, v};
    uint8_t dummy;
    if (i2c_master_transmit_receive(s_kbd, w, 2, &dummy, 1, 50) == ESP_OK) s_caps_shown = v;
    else i2c_master_bus_reset(s_i2c);
}

static void kbd_led_apply(void)
{
    uint32_t c = s_led_req;
    if (c == UINT32_MAX) return;
    s_led_req = UINT32_MAX;
    const uint8_t w[4] = {0x0e, c >> 16, c >> 8, c};
    uint8_t dummy;
    if (i2c_master_transmit_receive(s_kbd, w, 4, &dummy, 1, 50) != ESP_OK) i2c_master_bus_reset(s_i2c);
}
void badge_kbd_log(int on) { s_kbd_log = on; serial_printf("kbdlog %s\n", on ? "on" : "off"); }

static esp_err_t kbd_read(uint8_t rep[8], bool legacy)
{
    static const uint8_t reg = 3;                             // key report register
    return legacy ? i2c_master_receive(s_kbd, rep, 8, 50)
                  : i2c_master_transmit_receive(s_kbd, &reg, 1, rep, 8, 50);
}

static void kbd_poll(void)
{
    if (!s_kbd) return;
    uint8_t rep[8];
    if (!s_kbd_present) {
        if (s_kbd_retry-- > 0) return;
        s_kbd_retry = 1000 / TICK_MS;                         // look again in a second
        bool legacy = false;
        if (kbd_read(rep, false) != ESP_OK) {
            i2c_master_bus_reset(s_i2c);
            if (kbd_read(rep, true) != ESP_OK) {
                i2c_master_bus_reset(s_i2c);
                // nothing answers, and SCL stays low: a Communicator with the 2024 firmware
                if (gpio_get_level(PIN_I2C_SCL) == 0) { if (++s_kbd_scl_low == 3) comm_update_needed(true); }
                else s_kbd_scl_low = 0;
                return;
            }
            legacy = true;
        }
        s_kbd_scl_low = 0;
        s_kbd_present = true;
        s_kbd_legacy = legacy;
        memset(s_kbd_last, 0, sizeof(s_kbd_last));
        static const uint8_t led_reg = 0x0e;
        uint8_t rgb[3];
        if (!legacy && i2c_master_transmit_receive(s_kbd, &led_reg, 1, rgb, 3, 50) == ESP_OK)
            s_led_idle = (uint32_t)rgb[0] << 16 | rgb[1] << 8 | rgb[2];
        static const uint8_t ver_reg = 0x00;
        memset(s_kbd_fw, 0, sizeof(s_kbd_fw));
        if (!legacy && i2c_master_transmit_receive(s_kbd, &ver_reg, 1, s_kbd_fw, 3, 50) != ESP_OK) {
            memset(s_kbd_fw, 0, sizeof(s_kbd_fw));
            i2c_master_bus_reset(s_i2c);
        }
        int fw = s_kbd_fw[0] << 16 | s_kbd_fw[1] << 8 | s_kbd_fw[2];
        s_bl = -1;
        s_caps_shown = -1;                                   // show Caps Lock again
        if (s_bl_want >= 0) s_bl_req = s_bl_want;            // the saved backlight setting
        ESP_LOGI(TAG, "Communicator keyboard found, firmware %s%d.%d.%d", legacy ? "first (v1.0.0) " : "v",
                 legacy ? 1 : s_kbd_fw[0], legacy ? 0 : s_kbd_fw[1], legacy ? 0 : s_kbd_fw[2]);
        vga_toast("Communicator keyboard");
        if (legacy || (fw && fw < COMM_FW_MIN)) comm_update_needed(false);
    } else if (kbd_read(rep, s_kbd_legacy) != ESP_OK) {
        i2c_master_bus_reset(s_i2c);                          // free the bus and the driver's state
        s_kbd_present = false;
        static const uint8_t none[6];
        input_kbd_report(0, none, 6);                         // release anything it was holding
        ESP_LOGW(TAG, "Communicator keyboard gone");
        return;
    }
    if (!s_kbd_legacy) { kbd_led_apply(); kbd_backlight_apply(); kbd_caps_apply(); }
    if (!memcmp(rep, s_kbd_last, 8)) return;
    memcpy(s_kbd_last, rep, 8);
    if (s_kbd_log)
        serial_printf("kbd: mod %02x keys %02x %02x %02x %02x %02x %02x\n",
                      rep[0], rep[2], rep[3], rep[4], rep[5], rep[6], rep[7]);
    input_kbd_report(rep[0], rep + 2, 6);
}

// ---------------------------------------------------------------- task

static void badge_task(void *unused)
{
    TickType_t t = xTaskGetTickCount();
    int n = 0;
    for (;;) {
        extern void lcd_watch(void);
        if (++n % 100 == 0) lcd_watch();
        buttons_poll();
        joystick_poll();
        kbd_poll();
        vTaskDelayUntil(&t, pdMS_TO_TICKS(TICK_MS));
    }
}

void badge_input_start(void)
{
    buttons_init();
    joystick_init();
    kbd_init();
    xTaskCreatePinnedToCore(badge_task, "badge_in", 4096, NULL, 7, NULL, SYS_CORE);
}

i2c_master_bus_handle_t badge_i2c_bus(void) { return s_i2c; }
bool badge_joy_keys(void) { return s_keys_mode; }
void badge_joy_set_keys(bool keys) { set_mode(keys); }
// "Firmware v1.0.2" for the Communicator window; "(update needed)" below COMM_FW_MIN.
void badge_comm_firmware_text(char *out, int n)
{
    int fw = s_kbd_fw[0] << 16 | s_kbd_fw[1] << 8 | s_kbd_fw[2];
    if (!s_kbd_present) snprintf(out, n, s_kbd_scl_low >= 3 ? "Firmware 2024\n(update needed)" : "Not connected");
    else if (s_kbd_legacy || !fw) snprintf(out, n, "Firmware v1.0.0\n(update needed)");
    else snprintf(out, n, "Firmware v%d.%d.%d%s", s_kbd_fw[0], s_kbd_fw[1], s_kbd_fw[2], fw < COMM_FW_MIN ? "\n(update needed)" : "");
}

bool badge_communicator_present(void) { return s_kbd_present; }   // its keyboard answers on I2C   // shared with badge_hw.c

// "badge" serial command: raw state, for checking the hardware
void badge_input_status(void)
{
    char b[64] = "";
    for (int i = 0; i < NBTN; i++) if (s_btn[i]) { strlcat(b, " ", sizeof(b)); strlcat(b, s_btn_name[i], sizeof(b)); }
    serial_printf("joystick raw %d,%d centre %d,%d | buttons:%s | mode %s | communicator %s%s firmware %d.%d.%d\n", s_raw_x, s_raw_y,
                  s_joy_cx, s_joy_cy, b[0] ? b : " none", s_keys_mode ? "keys" : "pointer",
                  s_kbd_present ? "present" : "absent", s_kbd_present && s_kbd_legacy ? " (legacy reads)" : "",
                  s_kbd_fw[0], s_kbd_fw[1], s_kbd_fw[2]);
}

// Serial command "i2c": line levels and a register read from each device on the badge bus.
// Only reads (see kbd_read), so a failed one cannot set off the driver's null-pointer panic.
void badge_i2c_diag(void)
{
    serial_printf("i2c: SDA(%d)=%d SCL(%d)=%d AUX(%d)=%d bus %s\n", PIN_I2C_SDA, gpio_get_level(PIN_I2C_SDA),
                  PIN_I2C_SCL, gpio_get_level(PIN_I2C_SCL), PIN_AUX_PWR, gpio_get_level(PIN_AUX_PWR),
                  s_i2c ? "up" : "none");
    if (!s_i2c) return;
    static const uint16_t addr[] = {COMMUNICATOR_ADDR, 0x6a, 0x6b};
    for (int i = 0; i < 3; i++) {
        i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr[i],
                                  .scl_speed_hz = 100000, .scl_wait_us = 20000};
        i2c_master_dev_handle_t d;
        if (i2c_master_bus_add_device(s_i2c, &dc, &d) != ESP_OK) continue;
        uint8_t reg = addr[i] == COMMUNICATOR_ADDR ? 0x00 : 0x0f, v[3] = {0};   // version / WHO_AM_I
        esp_err_t e1 = i2c_master_transmit_receive(d, &reg, 1, v, addr[i] == COMMUNICATOR_ADDR ? 3 : 1, 100);
        if (e1 != ESP_OK) i2c_master_bus_reset(s_i2c);
        uint8_t r1 = 0;
        esp_err_t e2 = i2c_master_receive(d, &r1, 1, 100);
        if (e2 != ESP_OK) i2c_master_bus_reset(s_i2c);
        serial_printf("i2c 0x%02x: reg 0x%02x -> %s %02x %02x %02x | plain read -> %s %02x\n", addr[i], reg,
                      esp_err_to_name(e1), v[0], v[1], v[2], esp_err_to_name(e2), r1);
        i2c_master_bus_rm_device(d);
    }
    serial_printf("i2c: SDA=%d SCL=%d after\n", gpio_get_level(PIN_I2C_SDA), gpio_get_level(PIN_I2C_SCL));
}

// Serial command "aux 0|1": drive GPIO42, which the badge schematic labels "AUX Power" (the 3V3_AUX
// rail on pin 1 of the add-on connector).
void badge_aux_set(int on)
{
    gpio_set_direction(PIN_AUX_PWR, GPIO_MODE_INPUT_OUTPUT);
    gpio_set_level(PIN_AUX_PWR, on);
    vTaskDelay(pdMS_TO_TICKS(100));
    serial_printf("aux: GPIO%d=%d SCL=%d SDA=%d\n", PIN_AUX_PWR, gpio_get_level(PIN_AUX_PWR),
                  gpio_get_level(PIN_I2C_SCL), gpio_get_level(PIN_I2C_SDA));
}
