// Bevel OS application interface. An app needs only this header.
//
//   #include "bevel.h"
//   int app_main(const bevel_api_t *os, const char *arg) { ... }
//
// Build with tools/build_apps.sh, which produces Apps/<name>.elf for the drive. The app runs in
// its own task. It draws into its window's canvas with the calls below and receives input
// through os->event(). All coordinates are canvas pixels; colours are RGB222 (see BV_RGB).
#pragma once
#include <stdint.h>

#define BEVEL_API_VERSION 3   // 2 added time_get, net_state, http_get, joystick_keys; 3 fullscreen
#define BV_RGB(r, g, b) ((uint8_t)((((b) & 3) << 4) | (((g) & 3) << 2) | ((r) & 3)))  // each 0..3

enum { BV_NONE = 0, BV_KEY_DOWN, BV_KEY_UP, BV_MOUSE_DOWN, BV_MOUSE_UP, BV_MOUSE_MOVE, BV_CLOSE };
enum { BV_FONT_UI = 0, BV_FONT_BOLD = 1, BV_FONT_MONO = 2 };
enum { BV_MOD_CTRL = 1, BV_MOD_SHIFT = 2, BV_MOD_ALT = 4 };
// key codes are USB HID usages
enum { BV_K_A = 0x04, BV_K_D = 0x07, BV_K_N = 0x11, BV_K_P = 0x13, BV_K_R = 0x15, BV_K_S = 0x16, BV_K_W = 0x1A,
       BV_K_ENTER = 0x28, BV_K_ESC = 0x29, BV_K_SPACE = 0x2C,
       BV_K_RIGHT = 0x4F, BV_K_LEFT = 0x50, BV_K_DOWN = 0x51, BV_K_UP = 0x52 };
enum { BV_NET_OFF = 0, BV_NET_CONNECTING = 1, BV_NET_CONNECTED = 2, BV_NET_FAILED = 3 };
enum { BV_MB_OK = 1, BV_MB_YESNO = 3, BV_ID_OK = 1, BV_ID_YES = 3, BV_ID_NO = 4 };

typedef struct {
    uint8_t type;       // BV_*
    uint8_t key;        // HID usage (key events)
    char ch;            // printable character, or 0
    uint8_t mods;       // BV_MOD_*
    uint8_t button;     // 1 left, 2 right, 4 middle
    uint8_t repeat;     // key auto-repeat
    int16_t x, y;       // mouse position in the canvas
} bv_event_t;

typedef struct {
    int16_t year;       // e.g. 2026
    uint8_t mon;        // 1..12
    uint8_t mday;       // 1..31
    uint8_t hour, min, sec;
    uint8_t wday;       // 0 = Sunday
    uint16_t yday;      // 0..365
} bv_time_t;

typedef struct bevel_api {
    uint32_t version;
    // window: one per app, with a canvas of w x h pixels
    int  (*win_open)(const char *title, int w, int h);          // 0 on success
    void (*win_title)(const char *title);
    // input: waits up to timeout_ms (0 = poll, -1 = forever). Returns 1 and fills ev, or 0.
    int  (*event)(bv_event_t *ev, int timeout_ms);
    // drawing (into the canvas; call flush to show it)
    void (*clear)(int color);
    void (*fill)(int x, int y, int w, int h, int color);
    void (*frame)(int x, int y, int w, int h, int color);
    void (*pixel)(int x, int y, int color);
    void (*line)(int x0, int y0, int x1, int y1, int color);
    int  (*text)(int x, int y, const char *s, int font, int color);  // returns the width drawn
    int  (*text_width)(const char *s, int font);
    void (*blit)(int x, int y, int w, int h, const uint8_t *pixels); // 0xFF = transparent
    void (*bevel)(int x, int y, int w, int h, int raised);
    void (*flush)(void);
    void (*flush_rect)(int x, int y, int w, int h);
    // files (paths are relative to the drive root, e.g. "/Documents/score.txt")
    int  (*file_read)(const char *path, void *buf, int max);     // bytes read, or -1
    int  (*file_write)(const char *path, const void *buf, int len); // 0 on success
    // time and misc
    uint32_t (*ticks_ms)(void);
    void (*sleep_ms)(int ms);
    uint32_t (*random)(void);
    void *(*alloc)(int bytes);                                   // freed automatically when the app ends
    void (*free)(void *p);
    int  (*msgbox)(const char *title, const char *text, int buttons);
    void (*log)(const char *text);                               // to the serial console
    // direct access to the canvas: w x h bytes, one RGB222 pixel each, row stride = w
    uint8_t *(*canvas)(int *w, int *h);
    // ---- version 2 (check os->version >= 2 before using these)
    // local time (the badge's time zone). Returns 1 if the clock was set over the network, else 0
    // (t then holds the time since boot from 1970-01-01).
    int  (*time_get)(bv_time_t *t);
    int  (*net_state)(void);                                     // BV_NET_*
    // HTTP or HTTPS GET into buf (NUL-terminated, at most max - 1 bytes). Blocks until done.
    // Returns the length of the body when the server answered 200; otherwise -1 no network,
    // -2 connection failed, -3 larger than max, -4 cancelled (window closed), -5 no memory,
    // or -status for another HTTP status (-404).
    int  (*http_get)(const char *url, char *buf, int max);
    // the badge's joystick: 1 arrow keys, 0 pointer, -1 only ask. Returns the mode before the
    // call. The mode the app found is put back when it ends.
    int  (*joystick_keys)(int on);
    // ---- version 3
    // 1: the window covers the whole screen (no frame, no taskbar while it is on top), 0: back to
    // the window. The canvas is replaced by one of the new size (cleared): call canvas() again for
    // its address and size, then draw. Returns 0 on success.
    int  (*fullscreen)(int on);
} bevel_api_t;

int app_main(const bevel_api_t *os, const char *arg);
