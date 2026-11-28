// Sound Recorder: record from the Communicator's microphone, play back through its speaker, save
// and open WAV files (Files opens .wav files with it). Up to 30 seconds at 16 kHz.
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <stdlib.h>
#include <sys/stat.h>
#include "apps.h"
#include "os.h"
#include "fsutil.h"
#include "audio.h"
#include "net.h"
#include "esp_heap_caps.h"

#define MAX_SECONDS 30

bool badge_communicator_present(void);

static window_t *s_win;
static widget_t *s_wave, *s_status, *s_rec_btn, *s_play_btn, *s_vol;
static int16_t *s_buf;          // the sound: recorded or loaded
static int s_n, s_rate = AUDIO_RATE, s_cap;
static bool s_recording, s_saved = true;
static int s_timer;
static char s_name[64] = "";

static void set_status(void)
{
    char t[96];
    if (s_recording) snprintf(t, sizeof(t), "Recording... %d.%d s", audio_position() / AUDIO_RATE, audio_position() % AUDIO_RATE * 10 / AUDIO_RATE);
    else if (audio_busy()) snprintf(t, sizeof(t), "Playing... %d.%d s", audio_position() / s_rate, audio_position() % s_rate * 10 / s_rate);
    else if (!badge_communicator_present()) snprintf(t, sizeof(t), "Communicator not found: it has the speaker and microphone.");
    else if (s_n) snprintf(t, sizeof(t), "%s%d.%d s%s", s_name[0] ? s_name : "", s_n / s_rate, s_n % s_rate * 10 / s_rate, s_saved ? "" : " (not saved)");
    else snprintf(t, sizeof(t), "Press Record and speak.");
    ui_set_text(s_status, t);
}

static void wave_paint(widget_t *w, gfx_t *g)
{
    int W = w->r.w, H = w->r.h, mid = H / 2;
    gfx_fill(g, 0, 0, W, H, C_BLACK);
    ui_draw_sunken(g, 0, 0, W, H);
    gfx_hline(g, 2, mid, W - 4, C_DKGREY);
    int n = s_recording ? audio_position() : s_n;
    int len = s_recording ? s_cap : s_n;
    if (n > 0 && len > 0) {
        // one column per slice of the sound: its peak
        for (int x = 2; x < W - 2; x++) {
            int a = (int)((int64_t)(x - 2) * len / (W - 4)), b = (int)((int64_t)(x - 1) * len / (W - 4));
            if (a >= n) break;
            if (b > n) b = n;
            int peak = 0;
            for (int i = a; i < b; i += 4) { int v = s_buf[i] < 0 ? -s_buf[i] : s_buf[i]; if (v > peak) peak = v; }
            int h = peak * (mid - 3) / 32768;
            gfx_vline(g, x, mid - h, 2 * h + 1, s_recording ? C_RED : C_GREEN);
        }
    }
    // playback cursor
    if (!s_recording && audio_busy() && s_n) gfx_vline(g, 2 + (int)((int64_t)audio_position() * (W - 4) / s_n), 2, H - 4, C_YELLOW);
    // level meter along the bottom
    int lv = audio_level() * (W - 4) / 100;
    gfx_fill(g, 2, H - 5, lv, 3, lv > (W - 4) * 8 / 10 ? C_RED : C_YELLOW);
}
static const canvas_ops_t wave_ops = {wave_paint, NULL, NULL};

static void stop_all(void)
{
    if (s_recording) { audio_stop(); s_n = audio_position(); s_rate = AUDIO_RATE; s_recording = false; s_saved = s_n == 0; s_name[0] = 0; }
    else audio_stop();
    ui_set_text(s_rec_btn, "&Record");
    ui_set_text(s_play_btn, "&Play");
}

static void on_record(widget_t *b, int code)
{
    if (s_recording || audio_busy()) { stop_all(); set_status(); return; }
    if (!s_buf || s_cap < MAX_SECONDS * AUDIO_RATE) {
        free(s_buf);
        s_cap = MAX_SECONDS * AUDIO_RATE;
        s_buf = heap_caps_malloc(s_cap * 2, MALLOC_CAP_SPIRAM);
        if (!s_buf) { s_cap = 0; msgbox(s_win, "Sound Recorder", "Not enough memory.", MB_ERROR, MB_OK); return; }
    }
    s_n = 0;
    if (!audio_record_start(s_buf, s_cap)) { msgbox(s_win, "Sound Recorder", "The microphone could not be started.", MB_ERROR, MB_OK); return; }
    s_recording = true;
    ui_set_text(b, "&Stop");
    set_status();
}

static void on_play(widget_t *b, int code)
{
    if (audio_busy()) { stop_all(); set_status(); return; }
    if (!s_n) return;
    if (!audio_play_start(s_buf, s_n, s_rate)) { msgbox(s_win, "Sound Recorder", "The speaker could not be started.", MB_ERROR, MB_OK); return; }
    ui_set_text(b, "&Stop");
    set_status();
}

static void on_save(widget_t *b, int code)
{
    if (!s_n || s_recording) return;
    char path[300];
    const char *dir = storage_sd_ok() ? SD_ROOT "/Sounds" : DISK_ROOT "/Documents";
    mkdir(dir, 0777);
    if (net_time_valid()) {
        time_t now = time(NULL);
        struct tm t;
        localtime_r(&now, &t);
        snprintf(path, sizeof(path), "%s/rec-%04d%02d%02d-%02d%02d%02d.wav", dir, t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
    } else {
        for (int i = 1; i < 1000; i++) { snprintf(path, sizeof(path), "%s/rec-%d.wav", dir, i); if (!fs_exists(path)) break; }
    }
    if (!file_dialog(s_win, true, "Save Sound", path, sizeof(path))) return;
    if (!wav_save(path, s_buf, s_n, s_rate)) { msgbox(s_win, "Sound Recorder", "The sound could not be saved.", MB_ERROR, MB_OK); return; }
    s_saved = true;
    snprintf(s_name, sizeof(s_name), "%s, ", fs_basename(path));
    set_status();
}

static void on_open(widget_t *b, int code)
{
    char path[300] = DISK_ROOT "/Documents/x";
    if (!file_dialog(s_win, false, "Open Sound", path, sizeof(path))) return;
    app_sound(path);
}

static void tick(void *arg)
{
    if (!s_win) return;
    audio_set_volume(ui_slider_get(s_vol) * 10);
    if (s_recording && !audio_busy()) stop_all();                      // reached 30 s
    if (!s_recording && !audio_busy() && strcmp(s_play_btn->text, "&Play")) ui_set_text(s_play_btn, "&Play");
    set_status();
    ui_invalidate(s_wave);
}

static void on_destroy(window_t *w)
{
    audio_stop();
    timer_del(s_timer);
    s_recording = false;
    s_win = NULL;
}

static bool on_close(window_t *w)
{
    if (!s_saved && s_n && msgbox(w, "Sound Recorder", "The recording was not saved. Close anyway?", MB_ASK, MB_YESNO) != ID_YES) return true;
    return false;
}

void app_sound(const char *arg)
{
    if (arg && arg[0]) {
        // open a WAV file (from Files or the Open button)
        const char *err;
        int n, rate;
        int16_t *buf = wav_load(arg, &n, &rate, &err);
        if (!buf) { msgbox(s_win, "Sound Recorder", err, MB_ERROR, MB_OK); return; }
        if (s_win) { stop_all(); }
        free(s_buf);
        s_buf = buf; s_n = n; s_cap = n; s_rate = rate; s_saved = true;
        snprintf(s_name, sizeof(s_name), "%s, ", fs_basename(arg));
    }
    if (!s_win) {
        window_t *w = wm_create("Sound Recorder", 284, 150, 0);
        w->icon = &icon16_app;
        s_win = w;
        s_wave = ui_canvas(w, 4, 4, 276, 84, &wave_ops, false);
        s_status = ui_label(w, 6, 92, 272, 14, "");
        s_rec_btn = ui_button(w, 4, 110, 62, 22, "&Record", on_record);
        s_play_btn = ui_button(w, 70, 110, 52, 22, "&Play", on_play);
        ui_button(w, 126, 110, 50, 22, "&Save", on_save);
        ui_button(w, 180, 110, 50, 22, "&Open", on_open);
        ui_label(w, 6, 136, 50, 14, "&Volume:");
        s_vol = ui_slider(w, 56, 130, 140, 0, 10, 7);
        w->on_destroy = on_destroy;
        w->on_close = on_close;
        s_timer = timer_add(50, true, tick, NULL);
        wm_show(w);
    } else wm_activate(s_win);
    set_status();
    if (arg && arg[0] && s_n) on_play(s_play_btn, 0);   // a file opened from Files plays at once
}
