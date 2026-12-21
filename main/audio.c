// Sound through the Communicator add-on (see audio.h).
//
// Pins from the badge's own communicator_test example: microphone BCLK 17, WS 47, data 15;
// amplifier BCLK 2, WS 47, data 16. The shared word-select pin means a channel is created for each
// recording or playback and deleted afterwards. A worker task moves the samples so the GUI stays
// responsive; the level meter reads a peak it updates.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "audio.h"
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "os.h"

#define PIN_MIC_BCLK 17
#define PIN_MIC_DATA 15
#define PIN_SPK_BCLK 2
#define PIN_SPK_DATA 16
#define PIN_WS       47

static const char *TAG = "audio";

static i2s_chan_handle_t s_ch;
static TaskHandle_t s_task;
static volatile bool s_stop, s_busy;
static volatile int s_pos, s_level, s_volume = 700;   // volume in 1/1000
static int16_t *s_buf;
static const int16_t *s_play;
static int s_n, s_rate;

int audio_position(void) { return s_pos; }
int audio_level(void) { return s_level; }
bool audio_busy(void) { return s_busy; }
void audio_set_volume(int v) { s_volume = v < 0 ? 0 : v > 100 ? 1000 : v * 10; }
void audio_set_volume_pm(int v) { s_volume = v < 0 ? 0 : v > 1000 ? 1000 : v; }

static void close_channel(void)
{
    if (!s_ch) return;
    i2s_channel_disable(s_ch);
    i2s_del_channel(s_ch);
    s_ch = NULL;
}

static void finish(void)
{
    close_channel();
    s_level = 0;
    s_busy = false;
    s_task = NULL;
    vTaskDelete(NULL);
}

static void record_task(void *arg)
{
    // The microphone sends 24-bit samples in 32-bit slots on one channel (left or right depending
    // on how its L/R pin is wired): read both and keep the louder one.
    static int32_t raw[256];
    int32_t dc = 0;
    int pick = -1;
    int64_t e[2] = {0, 0};
    int warm = 0;
    while (!s_stop && s_pos < s_n) {
        size_t got = 0;
        if (i2s_channel_read(s_ch, raw, sizeof(raw), &got, pdMS_TO_TICKS(200)) != ESP_OK) continue;
        int frames = got / 8, peak = 0;
        for (int i = 0; i < frames; i++) {
            int32_t l = raw[i * 2] >> 8, r = raw[i * 2 + 1] >> 8;   // 24-bit values
            if (pick < 0) {
                e[0] += (int64_t)l * l / 256; e[1] += (int64_t)r * r / 256;
                continue;
            }
            int32_t v = pick ? r : l;
            dc += (v - dc) >> 10;                                    // remove the DC offset
            int32_t s = (v - dc) >> 4;                               // about +24 dB over 16 bits
            if (s > 32767) s = 32767;
            if (s < -32768) s = -32768;
            if (s_pos < s_n) s_buf[s_pos++] = (int16_t)s;
            int a = s < 0 ? -s : s;
            if (a > peak) peak = a;
        }
        if (pick < 0 && ++warm >= 8) { pick = e[1] > e[0] ? 1 : 0; ESP_LOGI(TAG, "microphone on the %s channel", pick ? "right" : "left"); }
        s_level = peak * 100 / 32768;
    }
    finish();
}

static void play_task(void *arg)
{
    static int16_t out[512];
    while (!s_stop && s_pos < s_n) {
        int k = s_n - s_pos < 512 ? s_n - s_pos : 512, peak = 0;
        for (int i = 0; i < k; i++) {
            int32_t v = s_play[s_pos + i] * s_volume / 1000;
            out[i] = (int16_t)v;
            int a = v < 0 ? -v : v;
            if (a > peak) peak = a;
        }
        size_t done = 0;
        i2s_channel_write(s_ch, out, k * 2, &done, pdMS_TO_TICKS(500));
        s_pos += done / 2;
        s_level = peak * 100 / 32768;
    }
    // let the last DMA buffers drain with silence
    memset(out, 0, sizeof(out));
    size_t done;
    for (int i = 0; i < 4; i++) i2s_channel_write(s_ch, out, sizeof(out), &done, pdMS_TO_TICKS(200));
    finish();
}

static bool open_channel(bool rx, int rate)
{
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(rx ? I2S_NUM_1 : I2S_NUM_0, I2S_ROLE_MASTER);
    cc.auto_clear = true;
    if (i2s_new_channel(&cc, rx ? NULL : &s_ch, rx ? &s_ch : NULL) != ESP_OK) { s_ch = NULL; return false; }
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(rate),
        .slot_cfg = rx ? (i2s_std_slot_config_t)I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO)
                       : (i2s_std_slot_config_t)I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = rx ? PIN_MIC_BCLK : PIN_SPK_BCLK,
            .ws = PIN_WS,
            .dout = rx ? I2S_GPIO_UNUSED : PIN_SPK_DATA,
            .din = rx ? PIN_MIC_DATA : I2S_GPIO_UNUSED,
        },
    };
    if (!rx) sc.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;   // the same sample on both sides
    if (i2s_channel_init_std_mode(s_ch, &sc) != ESP_OK || i2s_channel_enable(s_ch) != ESP_OK) {
        ESP_LOGE(TAG, "I2S %s channel failed", rx ? "input" : "output");
        close_channel();
        return false;
    }
    return true;
}

bool audio_record_start(int16_t *buf, int max)
{
    if (s_busy || !buf || max <= 0) return false;
    if (!open_channel(true, AUDIO_RATE)) return false;
    s_buf = buf; s_n = max; s_pos = 0; s_stop = false; s_busy = true;
    xTaskCreatePinnedToCore(record_task, "rec", 4096, NULL, 4, &s_task, SYS_CORE);
    return true;
}

bool audio_play_start(const int16_t *buf, int n, int rate)
{
    if (s_busy || !buf || n <= 0) return false;
    if (rate < 4000 || rate > 48000) rate = AUDIO_RATE;
    if (!open_channel(false, rate)) return false;
    s_play = buf; s_n = n; s_rate = rate; s_pos = 0; s_stop = false; s_busy = true;
    xTaskCreatePinnedToCore(play_task, "play", 4096, NULL, 4, &s_task, SYS_CORE);
    return true;
}

bool audio_stream_open(int rate)
{
    if (s_busy) return false;
    if (!open_channel(false, rate)) return false;
    s_rate = rate; s_pos = 0; s_stop = false; s_busy = true; s_task = NULL;
    return true;
}

bool audio_stream_rate(int rate)
{
    if (!s_ch) return false;
    if (rate == s_rate) return true;
    close_channel();
    if (!open_channel(false, rate)) return false;
    s_rate = rate;
    return true;
}

bool audio_stream_write(const int16_t *buf, int n)
{
    static int16_t out[512];
    while (n > 0) {
        if (s_stop || !s_ch) return false;
        int k = n < 512 ? n : 512, peak = 0;
        for (int i = 0; i < k; i++) {
            int32_t v = buf[i] * s_volume / 1000;
            out[i] = (int16_t)v;
            int a = v < 0 ? -v : v;
            if (a > peak) peak = a;
        }
        size_t done = 0;
        i2s_channel_write(s_ch, out, k * 2, &done, pdMS_TO_TICKS(500));
        s_pos += done / 2;
        s_level = peak * 100 / 32768;
        buf += k; n -= k;
    }
    return !s_stop;
}

void audio_stream_close(void)
{
    if (s_ch) {
        static int16_t zero[512];
        size_t done;
        for (int i = 0; i < 4; i++) i2s_channel_write(s_ch, zero, sizeof(zero), &done, pdMS_TO_TICKS(200));
    }
    close_channel();
    s_level = 0;
    s_busy = false;
}

void audio_stop(void)
{
    s_stop = true;
    for (int i = 0; i < 100 && s_busy; i++) vTaskDelay(pdMS_TO_TICKS(10));
}

// ---------------------------------------------------------------- WAV

static void put16(uint8_t *p, int v) { p[0] = v; p[1] = v >> 8; }
static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static int get16(const uint8_t *p) { return p[0] | p[1] << 8; }

bool wav_save(const char *path, const int16_t *buf, int n, int rate)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    uint8_t h[44];
    memcpy(h, "RIFF", 4); put32(h + 4, 36 + n * 2); memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, 16); put16(h + 20, 1); put16(h + 22, 1); put32(h + 24, rate); put32(h + 28, rate * 2);
    put16(h + 32, 2); put16(h + 34, 16); memcpy(h + 36, "data", 4); put32(h + 40, n * 2);
    bool ok = fwrite(h, 1, 44, f) == 44 && fwrite(buf, 2, n, f) == (size_t)n;   // little-endian like the chip
    return fclose(f) == 0 && ok;
}

int16_t *wav_load(const char *path, int *n, int *rate, const char **err)
{
    *err = "The file could not be opened.";
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t h[12], ch[8];
    int16_t *out = NULL;
    int channels = 0, bits = 0, fmt = 0;
    *err = "This is not a WAV sound.";
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) goto done;
    while (fread(ch, 1, 8, f) == 8) {
        uint32_t len = get32(ch + 4);
        if (!memcmp(ch, "fmt ", 4)) {
            uint8_t fm[16];
            if (len < 16 || fread(fm, 1, 16, f) != 16) goto done;
            fmt = get16(fm); channels = get16(fm + 2); *rate = get32(fm + 4); bits = get16(fm + 14);
            fseek(f, len - 16 + (len & 1), SEEK_CUR);
        } else if (!memcmp(ch, "data", 4)) {
            *err = "This kind of WAV is not supported (only PCM, 8 or 16 bit).";
            if (fmt != 1 || (bits != 8 && bits != 16) || channels < 1 || channels > 2) goto done;
            int frame = channels * bits / 8;
            int frames = len / frame;
            *err = "The sound is too long for the memory.";
            if (frames > 4 * 1024 * 1024) goto done;
            out = heap_caps_malloc((size_t)frames * 2 + 2, MALLOC_CAP_SPIRAM);
            uint8_t *tmp = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
            if (!out || !tmp) { free(out); free(tmp); out = NULL; goto done; }
            int k = 0;
            while (k < frames) {
                int want = frames - k < 4096 / frame ? frames - k : 4096 / frame;
                int got = fread(tmp, frame, want, f);
                if (got <= 0) break;
                for (int i = 0; i < got; i++, k++) {
                    const uint8_t *p = tmp + i * frame;
                    int v = bits == 16 ? (int16_t)get16(p) : (p[0] - 128) << 8;
                    if (channels == 2) v = (v + (bits == 16 ? (int16_t)get16(p + 2) : (p[1] - 128) << 8)) / 2;
                    out[k] = (int16_t)v;
                }
            }
            free(tmp);
            *n = k;
            *err = NULL;
            goto done;
        } else {
            fseek(f, len + (len & 1), SEEK_CUR);
        }
    }
done:
    fclose(f);
    if (*err) { free(out); out = NULL; }
    return out;
}
