// Display: a 296x240 RGB222 framebuffer (one byte per pixel) in PSRAM, sent to the Fri3d badge's
// SPI panel by main/lcd.c. The vga_* names are kept from the VGA original (640x480) so the rest of
// the OS is unchanged.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "board.h"

#define VGA_W LCD_W
#define VGA_H LCD_H

// RGB222 pixel: bits [1:0]=R, [3:2]=G, [5:4]=B, each 0..3
#define RGB222(r, g, b) ((uint8_t)((((b) & 3) << 4) | (((g) & 3) << 2) | ((r) & 3)))

// Starts the panel and its refresh task.
esp_err_t vga_init(void);
uint8_t *vga_fb(void);

// Tell the display that framebuffer pixels changed (the compositor does this after each flush;
// anything else that writes vga_fb() directly must call it too).
void vga_damage(int x, int y, int w, int h);

// Mouse pointer: a sprite overlaid on the way to the panel, so it never touches the
// framebuffer. px = w*h bytes, 0xFF = transparent. Max 16x20.
void vga_cursor_shape(const uint8_t *px, int w, int h, int hot_x, int hot_y);
void vga_cursor_move(int x, int y);
void vga_cursor_show(bool on);
void vga_cursor_get(int *x, int *y, bool *shown);
void vga_cursor_overlay(uint8_t *dst_fb_copy); // draw the cursor into a copy of the frame (for dumps)

// The SPI bus is shared with the SD card: hold it around anything else that talks on it.
void lcd_bus_lock(void);
void lcd_bus_unlock(void);

// A one-line message drawn over the panel (not into the desktop) for about a second.
void vga_toast(const char *text);

// Beam racing on the VGA original. The SPI panel has its own RAM, so there is no beam to race:
// these return at once and exist for the compositor and benchmarks.
int vga_wait_rows(int y0, int y1, int est_us);
int vga_fetch_row(void);

typedef struct {
    uint32_t frames;        // panel updates
    uint32_t fills;         // SPI chunks sent
    uint32_t isr_avg_us10;  // average chunk conversion time, 0.1 us units
    uint32_t isr_max_us;    // worst chunk conversion time
    int32_t  slack_min_us;  // unused on the badge (0)
    uint32_t late;          // unused on the badge (0)
    uint32_t isr_core;      // core the refresh task runs on
} vga_stats_t;
void vga_get_stats(vga_stats_t *out, bool reset);

// Kept for the benchmarks; no effect on the badge.
void vga_set_copy_mode(int mode);
int vga_get_copy_mode(void);
