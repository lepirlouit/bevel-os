// Display driver for the Fri3d Camp 2024 badge: a 296x240 ST7789 TFT on SPI.
//
// The OS draws a 296x240 RGB222 desktop (one byte per pixel) into a PSRAM framebuffer, exactly
// as it drew 640x480 on the VGA original. A refresh task sends what changed to the panel's own
// RAM, converted to RGB565 on the way:
//
// - Only damaged areas are sent. The compositor reports what it rewrote (vga_damage); the
//   pointer and the toast are overlays added while converting, like the VGA scan-out sprite, so
//   moving the pointer sends two 16x20 patches and touches no framebuffer pixel.
// - Two DMA buffers alternate: one is converted while the other is on the wire. esp_lcd waits for
//   queued colour data before it sends the next command, so a buffer is free again as soon as the
//   draw call for the other one has returned.
#include <string.h>
#include "vga.h"
#include "gfx.h"
#include "input.h"
#include "os.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_heap_caps.h"
#include "esp_cpu.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

static const char *TAG = "lcd";

#define CHUNK_ROWS 20
#define BUF_PX (LCD_W * CHUNK_ROWS)
#define MAX_DAMAGE 16
#define REFRESH_CORE 0
#define CPU_MHZ 240

static esp_lcd_panel_handle_t s_panel;
static uint8_t *s_fb;
static uint16_t *s_buf[2];
static int s_buf_i;
static uint16_t s_lut[64];              // RGB222 -> RGB565, byte-swapped for the wire
static TaskHandle_t s_task;
static esp_lcd_panel_io_handle_t s_io;

// The SD card shares the SPI bus. ESP-IDF's own bus lock let an SD command start while a queued
// display transfer was still on the wire (assert in spi_hal_setup_trans), so the two take turns
// through this mutex: the display for each batch of updates, until its last pixels have left;
// the card for each command (storage.c wraps its host's do_transaction).
static SemaphoreHandle_t s_bus;
void lcd_bus_lock(void) { if (s_bus) xSemaphoreTake(s_bus, portMAX_DELAY); }
void lcd_bus_unlock(void) { if (s_bus) xSemaphoreGive(s_bus); }
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

// ---- damage from the GUI side (desktop coordinates)
static rect_t s_damage[MAX_DAMAGE];
static int s_ndamage;

// ---- pointer sprite
#define CUR_MAX_W 16
#define CUR_MAX_H 20
static uint8_t s_cur_px[CUR_MAX_W * CUR_MAX_H];
static volatile int16_t s_cur_x, s_cur_y;     // top-left of the sprite on the desktop
static volatile int8_t s_cur_w, s_cur_h, s_cur_hx, s_cur_hy;
static volatile bool s_cur_on;

// ---- toast (panel coordinates)
#define TOAST_W 200
#define TOAST_H 20
#define TOAST_X ((LCD_W - TOAST_W) / 2)
#define TOAST_Y (LCD_H - TOAST_H - 6)
static uint8_t s_toast_px[TOAST_W * TOAST_H];
static volatile int64_t s_toast_until;
static volatile bool s_toast_new;

// ---- stats
static volatile uint32_t s_frames, s_fills, s_conv_max, s_conv_sum;
volatile int lcd_stage;          // debug: where the refresh task is (vstat)
volatile int64_t lcd_stage_since;

static void notify(void) { if (s_task) xTaskNotifyGive(s_task); }

static void build_luts(void)
{
    for (int i = 0; i < 64; i++) {
        int r = i & 3, g = (i >> 2) & 3, b = (i >> 4) & 3;
        uint16_t c = (uint16_t)((r * 31 / 3) << 11 | (g * 63 / 3) << 5 | (b * 31 / 3));
        s_lut[i] = (uint16_t)(c >> 8 | c << 8);
    }
}

// ------------------------------------------------------------------ public API (any task)

uint8_t *vga_fb(void) { return s_fb; }

void vga_damage(int x, int y, int w, int h)
{
    rect_t r = {x, y, w, h}, scr = {0, 0, VGA_W, VGA_H}, c;
    if (!rect_intersect(&c, &r, &scr)) return;
    portENTER_CRITICAL(&s_lock);
    int i;
    for (i = 0; i < s_ndamage; i++) {
        rect_t u;
        rect_union(&u, &s_damage[i], &c);
        if (u.w * u.h <= s_damage[i].w * s_damage[i].h + c.w * c.h + 512) { s_damage[i] = u; break; }
    }
    if (i == s_ndamage) {
        if (s_ndamage < MAX_DAMAGE) s_damage[s_ndamage++] = c;
        else rect_union(&s_damage[MAX_DAMAGE - 1], &s_damage[MAX_DAMAGE - 1], &c);
    }
    portEXIT_CRITICAL(&s_lock);
    notify();
}

void vga_cursor_shape(const uint8_t *px, int w, int h, int hot_x, int hot_y)
{
    if (w > CUR_MAX_W) w = CUR_MAX_W;
    if (h > CUR_MAX_H) h = CUR_MAX_H;
    portENTER_CRITICAL(&s_lock);
    int px_x = s_cur_x + s_cur_hx, px_y = s_cur_y + s_cur_hy; // pointer position stays put
    memset(s_cur_px, 0xFF, sizeof(s_cur_px));
    for (int y = 0; y < h; y++) memcpy(s_cur_px + y * CUR_MAX_W, px + y * w, w);
    s_cur_w = w; s_cur_h = h; s_cur_hx = hot_x; s_cur_hy = hot_y;
    s_cur_x = px_x - hot_x; s_cur_y = px_y - hot_y;
    portEXIT_CRITICAL(&s_lock);
    notify();
}

void vga_cursor_move(int x, int y)
{
    s_cur_x = x - s_cur_hx;
    s_cur_y = y - s_cur_hy;
    notify();
}

void vga_cursor_show(bool on) { s_cur_on = on; notify(); }

void vga_cursor_get(int *x, int *y, bool *shown)
{
    if (x) *x = s_cur_x + s_cur_hx;
    if (y) *y = s_cur_y + s_cur_hy;
    if (shown) *shown = s_cur_on;
}

void vga_cursor_overlay(uint8_t *dst)
{
    if (!s_cur_on) return;
    for (int y = 0; y < s_cur_h; y++) {
        for (int x = 0; x < s_cur_w; x++) {
            int sx = s_cur_x + x, sy = s_cur_y + y;
            uint8_t p = s_cur_px[y * CUR_MAX_W + x];
            if (p != 0xFF && sx >= 0 && sx < VGA_W && sy >= 0 && sy < VGA_H) dst[sy * VGA_W + sx] = p;
        }
    }
}

void vga_toast(const char *text)
{
    // Rendered here with the OS's own font; the refresh task only copies the pixels.
    static uint8_t px[TOAST_W * TOAST_H];
    gfx_t g;
    gfx_init(&g, px, TOAST_W, 0, 0, TOAST_W, TOAST_H);
    gfx_fill(&g, 0, 0, TOAST_W, TOAST_H, C_CREAM);
    gfx_frame(&g, 0, 0, TOAST_W, TOAST_H, C_BLACK);
    int tw = gfx_text_w(text, -1, FONT_UI_BOLD);
    gfx_text(&g, (TOAST_W - tw) / 2, (TOAST_H - gfx_font_h(FONT_UI_BOLD)) / 2, text, -1, FONT_UI_BOLD, C_BLACK);
    portENTER_CRITICAL(&s_lock);
    memcpy(s_toast_px, px, sizeof(px));
    s_toast_until = esp_timer_get_time() + 1200000;
    s_toast_new = true;
    portEXIT_CRITICAL(&s_lock);
    notify();
}

int vga_wait_rows(int y0, int y1, int est_us) { (void)y0; (void)y1; (void)est_us; return 0; }
int vga_fetch_row(void) { return 0; }
void vga_set_copy_mode(int mode) { (void)mode; }
int vga_get_copy_mode(void) { return 0; }

void vga_get_stats(vga_stats_t *o, bool reset)
{
    memset(o, 0, sizeof(*o));
    o->frames = s_frames;
    o->fills = s_fills;
    o->isr_max_us = s_conv_max / CPU_MHZ;
    o->isr_avg_us10 = s_fills ? (uint32_t)((uint64_t)s_conv_sum * 10 / s_fills / CPU_MHZ) : 0;
    o->isr_core = REFRESH_CORE;
    if (reset) { s_frames = 0; s_fills = 0; s_conv_max = 0; s_conv_sum = 0; }
}

// ------------------------------------------------------------------ refresh task

typedef struct { int x, y, w, h; bool on; } sprite_t;   // pointer, in panel coordinates

static void stage(int n) { lcd_stage = n; lcd_stage_since = esp_timer_get_time(); }

static void send(int x, int y, int w, int h, uint16_t *buf)
{
    stage(3);
    esp_lcd_panel_draw_bitmap(s_panel, x, y, x + w, y + h, buf);
    stage(2);
    s_fills++;
}

static void overlay(uint16_t *buf, int x0, int y0, int w, int rows, const sprite_t *cur, bool toast)
{
    if (cur->on && cur->x < x0 + w && cur->x + cur->w > x0 && cur->y < y0 + rows && cur->y + cur->h > y0) {
        int ya = cur->y > y0 ? cur->y : y0, yb = cur->y + cur->h < y0 + rows ? cur->y + cur->h : y0 + rows;
        int xa = cur->x > x0 ? cur->x : x0, xb = cur->x + cur->w < x0 + w ? cur->x + cur->w : x0 + w;
        for (int y = ya; y < yb; y++) {
            const uint8_t *s = s_cur_px + (y - cur->y) * CUR_MAX_W + (xa - cur->x);
            uint16_t *d = buf + (y - y0) * w + (xa - x0);
            for (int x = xa; x < xb; x++, s++, d++) if (*s != 0xFF) *d = s_lut[*s & 63];
        }
    }
    if (toast && TOAST_X < x0 + w && TOAST_X + TOAST_W > x0 && TOAST_Y < y0 + rows && TOAST_Y + TOAST_H > y0) {
        int ya = TOAST_Y > y0 ? TOAST_Y : y0, yb = TOAST_Y + TOAST_H < y0 + rows ? TOAST_Y + TOAST_H : y0 + rows;
        int xa = TOAST_X > x0 ? TOAST_X : x0, xb = TOAST_X + TOAST_W < x0 + w ? TOAST_X + TOAST_W : x0 + w;
        for (int y = ya; y < yb; y++) {
            const uint8_t *s = s_toast_px + (y - TOAST_Y) * TOAST_W + (xa - TOAST_X);
            uint16_t *d = buf + (y - y0) * w + (xa - x0);
            for (int x = xa; x < xb; x++) *d++ = s_lut[*s++ & 63];
        }
    }
}

// Send rectangle r (clipped to the panel) from the framebuffer.
static void push(const rect_t *r, const sprite_t *cur, bool toast)
{
    int rows_max = BUF_PX / r->w;
    for (int y = r->y; y < r->y + r->h;) {
        int rows = r->y + r->h - y < rows_max ? r->y + r->h - y : rows_max;
        uint16_t *buf = s_buf[s_buf_i];
        uint32_t t0 = esp_cpu_get_cycle_count();
        for (int k = 0; k < rows; k++) {
            const uint8_t *s = s_fb + (y + k) * VGA_W + r->x;
            uint16_t *d = buf + k * r->w;
            for (int x = 0; x < r->w; x++) d[x] = s_lut[s[x] & 63];
        }
        overlay(buf, r->x, y, r->w, rows, cur, toast);
        uint32_t dt = esp_cpu_get_cycle_count() - t0;
        s_conv_sum += dt;
        if (dt > s_conv_max) s_conv_max = dt;
        send(r->x, y, r->w, rows, buf);
        s_buf_i ^= 1;
        y += rows;
    }
}

static void refresh_task(void *arg)
{
    bool toast_on = false, full = true;
    sprite_t last_cur = {0};
    for (;;) {
        stage(0);
        ulTaskNotifyTake(pdTRUE, toast_on ? pdMS_TO_TICKS(100) : pdMS_TO_TICKS(500));
        stage(1);

        rect_t dmg[MAX_DAMAGE];
        int nd;
        bool toast_new;
        int64_t toast_until;
        portENTER_CRITICAL(&s_lock);
        nd = s_ndamage;
        memcpy(dmg, s_damage, nd * sizeof(rect_t));
        s_ndamage = 0;
        toast_new = s_toast_new; s_toast_new = false;
        toast_until = s_toast_until;
        portEXIT_CRITICAL(&s_lock);

        bool toast_now = esp_timer_get_time() < toast_until;
        bool toast_changed = toast_new || toast_now != toast_on;
        toast_on = toast_now;

        sprite_t cur = {s_cur_x, s_cur_y, s_cur_w, s_cur_h, s_cur_on};
        rect_t screen = {0, 0, LCD_W, LCD_H};
        int nr = 0;
        rect_t todo[MAX_DAMAGE + 3];
        if (full) {
            todo[nr++] = screen;
            full = false;
        } else {
            for (int i = 0; i < nd; i++) {
                rect_t c;
                if (rect_intersect(&c, &dmg[i], &screen)) todo[nr++] = c;
            }
            if (cur.x != last_cur.x || cur.y != last_cur.y || cur.on != last_cur.on || cur.w != last_cur.w || cur.h != last_cur.h) {
                rect_t a = {last_cur.x, last_cur.y, last_cur.w, last_cur.h}, b = {cur.x, cur.y, cur.w, cur.h}, c;
                if (last_cur.on && rect_intersect(&c, &a, &screen)) todo[nr++] = c;
                if (cur.on && rect_intersect(&c, &b, &screen)) todo[nr++] = c;
            }
            if (toast_changed) todo[nr++] = rect_make(TOAST_X, TOAST_Y, TOAST_W, TOAST_H);
        }
        last_cur = cur;
        if (!nr) continue;
        lcd_bus_lock();
        for (int i = 0; i < nr; i++) push(&todo[i], &cur, toast_on);
        // a command waits for the queued colour data to be sent: then the bus is really free
        esp_lcd_panel_io_tx_param(s_io, 0x00 /* NOP */, NULL, 0);
        lcd_bus_unlock();
        s_frames++;
    }
}

// The SPI bus and the panel are set up by the refresh task itself, so the SPI interrupt lives on
// the same core as the only task that talks to the panel. With the interrupt on the other core
// (where vga_init is called), esp_lcd's mix of polled command transfers and queued pixel
// transfers could leave the refresh task waiting forever for the bus after some seconds.
static esp_err_t panel_init(void)
{
    // The SD card shares this bus: keep its chip select high so it ignores the display's traffic
    // until (and unless) storage.c takes the card.
    gpio_config_t cs = {.pin_bit_mask = 1ULL << PIN_SD_CS, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&cs);
    gpio_set_level(PIN_SD_CS, 1);
    spi_bus_config_t bus = {
        .mosi_io_num = PIN_SPI_MOSI,
        .miso_io_num = PIN_SPI_MISO,
        .sclk_io_num = PIN_SPI_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = BUF_PX * 2 + 64,
    };
    esp_err_t err = spi_bus_initialize(LCD_SPI_HOST, &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) { ESP_LOGE(TAG, "spi bus: %s", esp_err_to_name(err)); return err; }

    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = PIN_LCD_DC,
        .cs_gpio_num = PIN_LCD_CS,
        .pclk_hz = LCD_PCLK_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 4,
    };
    err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_SPI_HOST, &io_cfg, &io);
    s_io = io;
    if (err != ESP_OK) { ESP_LOGE(TAG, "panel io: %s", esp_err_to_name(err)); return err; }

    esp_lcd_panel_dev_config_t pcfg = {
        .reset_gpio_num = PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
        .bits_per_pixel = 16,
    };
    err = esp_lcd_new_panel_st7789(io, &pcfg, &s_panel);
    if (err != ESP_OK) { ESP_LOGE(TAG, "panel: %s", esp_err_to_name(err)); return err; }
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(s_panel, false));
    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(s_panel, true));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(s_panel, false, false));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));
    return ESP_OK;
}

static volatile esp_err_t s_init_err;
static void refresh_entry(void *creator)
{
    s_init_err = panel_init();
    xTaskNotifyGive((TaskHandle_t)creator);
    if (s_init_err != ESP_OK) { vTaskDelete(NULL); return; }
    refresh_task(NULL);
}

esp_err_t vga_init(void)
{
    s_fb = heap_caps_aligned_calloc(64, 1, VGA_W * VGA_H, MALLOC_CAP_SPIRAM);
    if (!s_fb) return ESP_ERR_NO_MEM;
    for (int i = 0; i < 2; i++) {
        s_buf[i] = heap_caps_malloc(BUF_PX * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (!s_buf[i]) return ESP_ERR_NO_MEM;
    }
    build_luts();
    s_cur_x = VGA_W / 2; s_cur_y = VGA_H / 2;   // as input.c
    TaskHandle_t t;
    s_bus = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(refresh_entry, "lcd", 6144, xTaskGetCurrentTaskHandle(), 6, &t, REFRESH_CORE);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (s_init_err == ESP_OK) s_task = t;
    return s_init_err;
}

// Called about once a second from another task: reports a panel transfer that never ends.
void lcd_watch(void)
{
    static bool told;
    int64_t stuck = esp_timer_get_time() - lcd_stage_since;
    if (lcd_stage == 3 && stuck > 2000000) {
        if (!told) ESP_LOGE(TAG, "panel transfer stuck for %d ms", (int)(stuck / 1000));
        told = true;
    } else told = false;
}
