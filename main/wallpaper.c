// "Hill": the default desktop picture. An original landscape (blue sky, soft clouds, two rolling
// green hills) computed at boot and ordered-dithered into the 64-colour palette, so it costs no
// space in the firmware. Chosen in Settings like a desktop colour (SHELL_WALLPAPER).
#include <math.h>
#include <string.h>
#include "wm.h"
#include "vga.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "comp.h"
#include "input.h"
#include "os.h"

static uint8_t *volatile s_wall;   // VGA_W x DESK_H, RGB222; set once the picture is complete

static const uint8_t s_bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

static inline int q2(float v, float t)            // 0..255 -> 0..3 with threshold t in (0,1)
{
    int q = (int)(v * (3.0f / 255.0f) + t);
    return q < 0 ? 0 : q > 3 ? 3 : q;
}

static inline float mix(float a, float b, float t) { return a + (b - a) * t; }
static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static inline float smooth(float e0, float e1, float x) { float t = clamp01((x - e0) / (e1 - e0)); return t * t * (3 - 2 * t); }

// cloud density at (x, y): a few soft elliptical puffs grouped into clouds
static float cloud(float x, float y)
{
    static const struct { float x, y, rx, ry; } puffs[] = {
        {120, 70, 60, 20}, {165, 58, 45, 22}, {200, 74, 55, 16}, {80, 80, 40, 12},
        {420, 110, 70, 18}, {470, 98, 45, 20}, {510, 112, 50, 14},
        {300, 40, 35, 10}, {335, 36, 30, 9},
        {590, 50, 40, 12},
    };
    float d = 0;
    for (unsigned i = 0; i < sizeof(puffs) / sizeof(puffs[0]); i++) {
        float dx = (x - puffs[i].x) / puffs[i].rx, dy = (y - puffs[i].y) / puffs[i].ry;
        float r = dx * dx + dy * dy;
        if (r < 1) d += (1 - r) * (1 - r);
    }
    return clamp01(d * 1.6f);
}

static void repaint(void *arg) { comp_invalidate_all(); }

// Computed by a low-priority task on the other core, so the desktop comes up at once (in plain
// teal) and the picture appears when it is ready.
static void wallpaper_task(void *arg)
{
    int64_t t0 = esp_timer_get_time();
    uint8_t *px = heap_caps_malloc(VGA_W * DESK_H, MALLOC_CAP_SPIRAM);
    if (!px) { vTaskDelete(NULL); return; }
    static float near_y[VGA_W], far_y[VGA_W];   // 5 KB: not on the task stack
    for (int x = 0; x < VGA_W; x++) {
        float u = x / (float)VGA_W;
        float k = DESK_H / 452.0f;   // shapes drawn for 640x452, scaled to the screen
        near_y[x] = DESK_H * 0.66f - 42 * k * sinf(u * 3.1f + 0.5f) + 16 * k * sinf(u * 7.3f + 2.0f);
        far_y[x] = DESK_H * 0.55f - 22 * k * sinf(u * 4.4f + 2.6f) + 8 * k * sinf(u * 11.0f);
    }
    for (int y = 0; y < DESK_H; y++) {
        uint8_t *row = px + y * VGA_W;
        float sky_t = y / (DESK_H * 0.7f);
        for (int x = 0; x < VGA_W; x++) {
            float r, g, b;
            if (y >= near_y[x]) {
                // near hill: bright on the crest, darker further down, lit from the left
                float t = clamp01((y - near_y[x]) / (DESK_H - near_y[x] + 1));
                float lit = 0.15f * (1 - x / (float)VGA_W);
                r = mix(130, 20, t) + 60 * lit; g = mix(210, 105, t) + 40 * lit; b = mix(50, 15, t);
            } else if (y >= far_y[x]) {
                // far hill, hazy
                float t = clamp01((y - far_y[x]) / (60.0f * DESK_H / 452));
                r = mix(110, 70, t); g = mix(175, 150, t); b = mix(120, 70, t);
            } else {
                float t = clamp01(sky_t);
                r = mix(10, 80, t * t); g = mix(70, 205, t); b = mix(205, 250, t);
                // the clouds were placed on a 640x452 picture
                float c = cloud(x * 640.0f / VGA_W, y * 452.0f / DESK_H) * (1 - smooth(far_y[x] - 30 * DESK_H / 452.0f, far_y[x], y));
                r = mix(r, 250, c); g = mix(g, 250, c); b = mix(b, 255, c);
            }
            float th = (s_bayer[y & 3][x & 3] + 0.5f) / 16.0f;
            row[x] = RGB222(q2(r, th), q2(g, th), q2(b, th));
        }
    }
    s_wall = px;
    ESP_LOGI("wallpaper", "drawn in %d ms", (int)((esp_timer_get_time() - t0) / 1000));
    ev_call(repaint, NULL);
    vTaskDelete(NULL);
}

void wallpaper_init(void)
{
    static bool started;
    if (started) return;
    started = true;
    xTaskCreatePinnedToCore(wallpaper_task, "wallpaper", 4096, NULL, 1, NULL, SYS_CORE);
}

bool wallpaper_ready(void) { return s_wall != NULL; }

// Desktop painter: copy the part of the picture under the clip.
void wallpaper_paint(gfx_t *g)
{
    int x0 = g->cx0 < 0 ? 0 : g->cx0, x1 = g->cx1 > VGA_W ? VGA_W : g->cx1;
    int y0 = g->cy0 < 0 ? 0 : g->cy0, y1 = g->cy1 > DESK_H ? DESK_H : g->cy1;
    if (x1 <= x0 || y1 <= y0) return;
    gfx_blit(g, x0 - g->ox, y0 - g->oy, x1 - x0, y1 - y0, s_wall + y0 * VGA_W + x0, VGA_W);
}

// Small preview (Settings): nearest sampling into a w x h box at (x, y).
void wallpaper_preview(gfx_t *g, int x, int y, int w, int h)
{
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) gfx_pixel(g, x + i, y + j, s_wall[(j * DESK_H / h) * VGA_W + i * VGA_W / w]);
}
