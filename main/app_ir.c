// IR Remote: what the badge's infrared receiver (GPIO11) picks up. The RMT peripheral times every
// pulse to the microsecond; frames are decoded as NEC (most remotes), Samsung or Sony SIRC, and
// anything else is shown raw (pulse count and the first durations).
#include <stdio.h>
#include <string.h>
#include "apps.h"
#include "os.h"
#include "board.h"
#include "badge_hw.h"
#include "driver/rmt_rx.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#define MAX_SYM 96
#define HIST 7

typedef struct { size_t n; rmt_symbol_word_t sym[MAX_SYM]; } frame_t;

static window_t *s_win;
static widget_t *s_view;
static int s_timer;
static rmt_channel_handle_t s_rx;
static QueueHandle_t s_q;
static SemaphoreHandle_t s_done;     // a receive finished: start the next one
static rmt_symbol_word_t s_sym[MAX_SYM];
static const rmt_receive_config_t s_rcfg = {.signal_range_min_ns = 1250, .signal_range_max_ns = 12000000};
static char s_hist[HIST][48];
static int s_nhist, s_count;
static char s_last_proto[16], s_last_code[32];
static int s_repeat;

static bool IRAM_ATTR on_done(rmt_channel_handle_t ch, const rmt_rx_done_event_data_t *e, void *arg)
{
    static frame_t f;   // copied into the queue
    f.n = e->num_symbols > MAX_SYM ? MAX_SYM : e->num_symbols;
    memcpy(f.sym, e->received_symbols, f.n * sizeof(rmt_symbol_word_t));
    BaseType_t woken = pdFALSE, w2 = pdFALSE;
    xQueueSendFromISR(s_q, &f, &woken);
    xSemaphoreGiveFromISR(s_done, &w2);
    return woken == pdTRUE || w2 == pdTRUE;
}

// pulses as (mark?, microseconds); the receiver's output is low while it sees the carrier
static int pulses(const frame_t *f, bool *mark, int *us, int max)
{
    int k = 0;
    for (size_t i = 0; i < f->n && k < max - 1; i++) {
        if (f->sym[i].duration0) { mark[k] = f->sym[i].level0 == 0; us[k++] = f->sym[i].duration0; }
        if (f->sym[i].duration1) { mark[k] = f->sym[i].level1 == 0; us[k++] = f->sym[i].duration1; }
    }
    return k;
}

static inline bool near(int v, int target, int tol) { return v > target - tol && v < target + tol; }

// 32 bits after a leader, LSB first: mark 560, space 560 = 0, 1690 = 1
static bool bits32(const bool *mark, const int *us, int k, int start, uint32_t *out)
{
    uint32_t v = 0;
    for (int b = 0; b < 32; b++) {
        int i = start + b * 2;
        if (i + 1 >= k || !mark[i] || mark[i + 1] || !near(us[i], 560, 300)) return false;
        if (near(us[i + 1], 1690, 500)) v |= 1u << b;
        else if (!near(us[i + 1], 560, 300)) return false;
    }
    *out = v;
    return true;
}

static void decode(const frame_t *f)
{
    bool mark[2 * MAX_SYM + 2];
    int us[2 * MAX_SYM + 2];
    int k = pulses(f, mark, us, 2 * MAX_SYM + 2);
    if (k < 2) return;
    char proto[16] = "", code[32] = "";
    uint32_t v;
    if (mark[0] && near(us[0], 9000, 2000) && !mark[1] && near(us[1], 2250, 500)) {
        // NEC repeat: the last key is still held
        if (s_last_proto[0]) { s_repeat++; return; }
        return;
    }
    if (mark[0] && near(us[0], 9000, 2000) && !mark[1] && near(us[1], 4500, 1000) && bits32(mark, us, k, 2, &v)) {
        uint8_t a = v, na = v >> 8, c = v >> 16, nc = v >> 24;
        strcpy(proto, "NEC");
        if ((uint8_t)~c != nc) strcpy(proto, "NEC?");
        if ((uint8_t)~a == na) snprintf(code, sizeof(code), "addr %02X  cmd %02X", a, c);
        else snprintf(code, sizeof(code), "addr %04X  cmd %02X", (unsigned)(v & 0xFFFF), c);   // extended NEC
    } else if (mark[0] && near(us[0], 4500, 1000) && !mark[1] && near(us[1], 4500, 1000) && bits32(mark, us, k, 2, &v)) {
        strcpy(proto, "Samsung");
        snprintf(code, sizeof(code), "addr %04X  cmd %02X", (unsigned)(v & 0xFFFF), (unsigned)((v >> 16) & 0xFF));
    } else if (mark[0] && near(us[0], 2400, 500)) {
        // Sony SIRC: space 600, then marks of 1200 (1) or 600 (0), LSB first
        uint32_t bits = 0;
        int nb = 0;
        for (int i = 2; i < k && nb < 20; i += 2) {
            if (!mark[i]) break;
            if (near(us[i], 1200, 300)) bits |= 1u << nb;
            else if (!near(us[i], 600, 250)) break;
            nb++;
        }
        if (nb == 12 || nb == 15 || nb == 20) {
            snprintf(proto, sizeof(proto), "Sony %d", nb);
            snprintf(code, sizeof(code), "addr %X  cmd %02X", (unsigned)(bits >> 7), (unsigned)(bits & 0x7F));
        }
    }
    if (!proto[0]) {
        strcpy(proto, "raw");
        snprintf(code, sizeof(code), "%d pulses %d/%d/%d us", k, us[0], k > 1 ? us[1] : 0, k > 2 ? us[2] : 0);
    }
    s_count++;
    s_repeat = 0;
    strlcpy(s_last_proto, proto, sizeof(s_last_proto));
    strlcpy(s_last_code, code, sizeof(s_last_code));
    memmove(s_hist[1], s_hist[0], sizeof(s_hist[0]) * (HIST - 1));
    snprintf(s_hist[0], sizeof(s_hist[0]), "%-8s %s", proto, code);
    if (s_nhist < HIST) s_nhist++;
    // a short blink of the first RGB LED for each frame
    hw_led_set(0, 0, 40, 80);
    hw_led_show();
}

static void view_paint(widget_t *w, gfx_t *g)
{
    int W = w->r.w, H = w->r.h;
    gfx_fill(g, 0, 0, W, H, C_FIELD);
    ui_draw_sunken(g, 0, 0, W, H);
    char t[64];
    if (!s_count) {
        gfx_text(g, 8, 8, "Point a remote at the badge", -1, FONT_UI_BOLD, C_TEXT);
        gfx_text(g, 8, 24, "and press a button.", -1, FONT_UI_BOLD, C_TEXT);
        gfx_text(g, 8, 48, "Understood: NEC, Samsung and Sony;", -1, FONT_UI, C_DKGREY);
        gfx_text(g, 8, 62, "others are shown as raw pulses.", -1, FONT_UI, C_DKGREY);
        return;
    }
    gfx_text(g, 8, 6, s_last_proto, -1, FONT_UI_BOLD, C_NAVY);
    gfx_text(g, 70, 6, s_last_code, -1, FONT_UI_BOLD, C_TEXT);
    snprintf(t, sizeof(t), "frames %d   held: %d repeats", s_count, s_repeat);
    gfx_text(g, 8, 22, t, -1, FONT_UI, C_DKGREY);
    gfx_hline(g, 6, 38, W - 12, C_SHADOW);
    for (int i = 0; i < s_nhist && 44 + i * 13 < H - 10; i++) gfx_text(g, 8, 44 + i * 13, s_hist[i], -1, FONT_MONO, C_TEXT);
}
static const canvas_ops_t view_ops = {view_paint, NULL, NULL};

static void tick(void *arg)
{
    if (!s_win) return;
    frame_t f;
    bool changed = false;
    static int blink;
    while (xQueueReceive(s_q, &f, 0) == pdTRUE) { decode(&f); changed = true; blink = 3; }
    if (blink && --blink == 0) { hw_led_set(0, 0, 0, 0); hw_led_show(); }
    if (changed) ui_invalidate(s_view);
}

static void on_clear(widget_t *b, int code)
{
    s_nhist = 0; s_count = 0; s_repeat = 0; s_last_proto[0] = 0;
    ui_invalidate(s_view);
}

static void on_destroy(window_t *w)
{
    timer_del(s_timer);
    s_win = NULL;
    xQueueReset(s_q);      // the receiver keeps running; frames are dropped until the window opens
}

// The receiver is set up once and keeps running: one receive at a time, the next started as soon
// as the callback says this one is done.
static void rx_task(void *arg)
{
    for (;;) {
        if (rmt_receive(s_rx, s_sym, sizeof(s_sym), &s_rcfg) != ESP_OK) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        xSemaphoreTake(s_done, portMAX_DELAY);
    }
}

void app_ir(const char *arg)
{
    if (s_win) { wm_activate(s_win); return; }
    if (!s_rx) {
    rmt_rx_channel_config_t cfg = {
        .gpio_num = PIN_IR_RX,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 1000000,          // 1 us ticks
        .mem_block_symbols = MAX_SYM,
    };
    rmt_channel_handle_t ch;
    if (rmt_new_rx_channel(&cfg, &ch) != ESP_OK) { msgbox(NULL, "IR Remote", "The infrared receiver could not be started.", MB_ERROR, MB_OK); return; }
    rmt_rx_event_callbacks_t cbs = {.on_recv_done = on_done};
    rmt_rx_register_event_callbacks(ch, &cbs, NULL);
    s_q = xQueueCreate(6, sizeof(frame_t));
    s_done = xSemaphoreCreateBinary();
    rmt_enable(ch);
    s_rx = ch;
    xTaskCreatePinnedToCore(rx_task, "ir_rx", 3072, NULL, 3, NULL, SYS_CORE);
    }

    window_t *w = wm_create("IR Remote", 284, 160, 0);
    w->icon = &icon16_app;
    s_win = w;
    s_view = ui_canvas(w, 4, 4, 276, 126, &view_ops, false);
    ui_button(w, 208, 134, 72, 22, "&Clear", on_clear);
    w->on_destroy = on_destroy;
    s_timer = timer_add(40, true, tick, NULL);
    wm_show(w);
}
