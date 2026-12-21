// Web Radio: Belgian (and your own) internet radio stations through the Communicator's speaker.
//
// Two tasks per station: one reads the HTTP(S) stream into a ring buffer in PSRAM, taking out the
// ICY metadata (the title now playing); the other decodes it (MP3, or AAC / HE-AAC with Espressif's
// esp_audio_codec), mixes it to mono and writes it to the speaker. Playback starts once about two
// seconds are buffered, and pauses to buffer again if the network falls behind. A dropped stream
// is reconnected.
//
// More stations: lines "Name|URL" in /System/Radios.txt (MP3 or AAC streams; not playlists).
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <strings.h>
#include <math.h>
#include "apps.h"
#include "os.h"
#include "fsutil.h"
#include "audio.h"
#include "net.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include "esp_audio_simple_dec.h"
#include "esp_mp3_dec.h"
#include "esp_aac_dec.h"

bool badge_communicator_present(void);

static const char *TAG = "radio";

#define RING_SIZE   (192 * 1024)
#define URL_MAX     512
#define USER_FILE   DISK_ROOT "/System/Radios.txt"
#define VOL_FILE    DISK_ROOT "/System/radio.ini"

typedef struct { const char *name, *url; } station_def_t;

static const station_def_t s_builtin[] = {
    {"NRJ Belgique",   "https://stream.rcs.revma.com/xh00fwuptg0uv"},
    {"Radio Contact",  "https://radiocontact.ice.infomaniak.ch/radiocontact-mp3-128.mp3"},
    {"Fun Radio",      "https://funradiobe.ice.infomaniak.ch/funradiobe-high.mp3"},
    {"Qmusic",         "https://audio-streaming.qmusic.be/qmusic.mp3"},
    {"MNM",            "http://icecast.vrtcdn.be/mnm-high.mp3"},
    {"Musiq3",         "https://radios.rtbf.be/musiq3-128.mp3"},
    {"La Premiere",    "https://radios.rtbf.be/laprem1ere-128.mp3"},
    {"Classic 21",     "https://radios.rtbf.be/classic21-128.mp3"},
    {"Tipik",          "https://radios.rtbf.be/pure-128.mp3"},
    {"Bel RTL",        "https://belrtl.ice.infomaniak.ch/belrtl-mp3-128.mp3"},
    {"Nostalgie",      "https://stream.rcs.revma.com/5gd04cwptg0uv"},
    {"Studio Brussel", "http://icecast.vrtcdn.be/stubru-high.mp3"},
    {"Radio 1",        "http://icecast.vrtcdn.be/radio1-high.mp3"},
    {"Joe",            "https://audio-streaming.joe.be/joe.mp3"},
    {"Klara",          "http://icecast.vrtcdn.be/klara-high.mp3"},
};
#define N_BUILTIN ((int)(sizeof(s_builtin) / sizeof(s_builtin[0])))

typedef struct { char *name, *url; } station_t;
static station_t *s_st;
static int s_nst;

enum { ST_CONNECTING, ST_BUFFERING, ST_PLAYING, ST_STOPPED, ST_ERROR };
enum { CODEC_UNKNOWN, CODEC_MP3, CODEC_AAC };

// One playing station, shared by the GUI and the two tasks; the last one to let go frees it.
typedef struct {
    char url[URL_MAX];
    volatile bool stop;
    volatile int refs;
    StreamBufferHandle_t ring;
    StaticStreamBuffer_t ring_struct;
    uint8_t *ring_mem;
    volatile bool net_done;
    volatile int state, codec, kbps, rate, channels, metaint, reconnects;
    char err[96];
    char title[128];        // ICY StreamTitle
    char name[64];          // icy-name
    char ctype[48];
    char location[URL_MAX];
} sess_t;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile int s_live;     // sessions not yet freed (their tasks may still be ending)

static void sess_release(sess_t *s)
{
    portENTER_CRITICAL(&s_mux);
    int left = --s->refs;
    portEXIT_CRITICAL(&s_mux);
    if (left) return;
    // (not xStreamBufferCreateWithCaps: its delete in IDF 5.5 frees the buffer twice)
    if (s->ring) vStreamBufferDelete(s->ring);
    heap_caps_free(s->ring_mem);
    heap_caps_free(s);
    portENTER_CRITICAL(&s_mux);
    s_live--;
    portEXIT_CRITICAL(&s_mux);
}

static void set_text(sess_t *s, char *dst, int n, const char *src)
{
    portENTER_CRITICAL(&s_mux);
    strlcpy(dst, src, n);
    portEXIT_CRITICAL(&s_mux);
}

static void get_text(sess_t *s, const char *src, char *dst, int n)
{
    portENTER_CRITICAL(&s_mux);
    strlcpy(dst, src, n);
    portEXIT_CRITICAL(&s_mux);
}

static void fail(sess_t *s, const char *msg)
{
    set_text(s, s->err, sizeof(s->err), msg);
    s->state = ST_ERROR;
    s->stop = true;
}

static void set_state(sess_t *s, int st)
{
    if (!s->stop) s->state = st;
}

// ---------------------------------------------------------------- network task

static esp_err_t http_event(esp_http_client_event_t *e)
{
    sess_t *s = e->user_data;
    if (e->event_id != HTTP_EVENT_ON_HEADER) return ESP_OK;
    const char *k = e->header_key, *v = e->header_value;
    if (!strcasecmp(k, "Location")) strlcpy(s->location, v, sizeof(s->location));
    else if (!strcasecmp(k, "Content-Type")) strlcpy(s->ctype, v, sizeof(s->ctype));
    else if (!strcasecmp(k, "icy-metaint")) s->metaint = atoi(v);
    else if (!strcasecmp(k, "icy-br")) s->kbps = atoi(v);
    else if (!strcasecmp(k, "icy-name") && v[0] && v[0] != '/') set_text(s, s->name, sizeof(s->name), v);
    return ESP_OK;
}

static void redirect_target(const char *base, const char *loc, char *out, int n)
{
    if (strstr(loc, "://")) { strlcpy(out, loc, n); return; }
    const char *p = strstr(base, "://");
    const char *host = p ? p + 3 : base;
    const char *path = strchr(host, '/');
    int origin = path ? (int)(path - base) : (int)strlen(base);
    if (loc[0] == '/') snprintf(out, n, "%.*s%s", origin, base, loc);
    else snprintf(out, n, "%.*s/%s", origin, base, loc);
}

// StreamTitle='Artist - Title';StreamUrl='...';
static void parse_meta(sess_t *s, const char *m)
{
    const char *p = strstr(m, "StreamTitle='");
    if (!p) return;
    p += 13;
    const char *q = strstr(p, "';");
    if (!q) q = p + strlen(p);
    char t[128];
    int n = q - p < (int)sizeof(t) - 1 ? q - p : (int)sizeof(t) - 1;
    memcpy(t, p, n);
    t[n] = 0;
    set_text(s, s->title, sizeof(s->title), t);
}

static bool push(sess_t *s, const uint8_t *d, int n)
{
    while (n > 0 && !s->stop) {
        size_t k = xStreamBufferSend(s->ring, d, n, pdMS_TO_TICKS(200));
        d += k; n -= k;
    }
    return !s->stop;
}

// Plays one connection until it ends; returns true if any audio came.
static bool stream_once(sess_t *s, uint8_t *buf, char *meta)
{
    char cur[URL_MAX];
    strlcpy(cur, s->url, sizeof(cur));
    esp_http_client_config_t cfg = {
        .url = cur,
        .event_handler = http_event,
        .user_data = s,
        .timeout_ms = 8000,
        .buffer_size = 4096,
        .buffer_size_tx = 1024,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_agent = "BevelRadio/1.0 (ESP32-S3)",
        .disable_auto_redirect = true,
        .keep_alive_enable = false,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) { fail(s, "Not enough memory."); return false; }
    esp_http_client_set_header(c, "Icy-MetaData", "1");
    esp_http_client_set_header(c, "Accept", "audio/mpeg, audio/aac, audio/*;q=0.8, */*;q=0.5");
    bool got_audio = false;
    int status = -1;
    for (int hop = 0; hop < 7 && !s->stop; hop++) {
        s->location[0] = 0; s->ctype[0] = 0; s->metaint = 0;
        if (esp_http_client_open(c, 0) != ESP_OK) { status = -1; break; }
        esp_http_client_fetch_headers(c);
        status = esp_http_client_get_status_code(c);
        if (status >= 300 && status < 400 && s->location[0]) {
            char next[URL_MAX];
            redirect_target(cur, s->location, next, sizeof(next));
            strlcpy(cur, next, sizeof(cur));
            esp_http_client_close(c);
            esp_http_client_set_url(c, cur);
            continue;
        }
        break;
    }
    if (status != 200) {
        if (!s->stop && status > 0) {
            char m[96];
            snprintf(m, sizeof(m), "The station answered with error %d.", status);
            fail(s, m);
        }
        goto out;
    }
    const char *ct = s->ctype;
    if (strcasestr(ct, "aac") || strcasestr(ct, "mp4a")) s->codec = CODEC_AAC;
    else if (strcasestr(ct, "mpeg") || strcasestr(ct, "mp3")) s->codec = CODEC_MP3;
    else if (strcasestr(ct, "text/") || strcasestr(ct, "mpegurl") || strcasestr(ct, "x-scpls")) {
        fail(s, "This address is a playlist or a web page, not a stream.");
        goto out;
    }
    ESP_LOGI(TAG, "%s: %s, %d kbps, metaint %d", cur, ct, s->kbps, s->metaint);

    // body: audio, with metaint bytes between metadata blocks (1 length byte * 16)
    int until_meta = s->metaint, meta_len = -1, meta_got = 0, again = 0;
    while (!s->stop) {
        int r = esp_http_client_read(c, (char *)buf, 4096);
        if (r == -ESP_ERR_HTTP_EAGAIN && ++again < 3) continue;
        if (r <= 0) break;
        again = 0;
        int i = 0;
        while (i < r) {
            if (!s->metaint || until_meta > 0) {
                int k = r - i;
                if (s->metaint && k > until_meta) k = until_meta;
                if (!push(s, buf + i, k)) break;
                got_audio = true;
                i += k;
                if (s->metaint) until_meta -= k;
            } else if (meta_len < 0) {
                meta_len = buf[i++] * 16;
                meta_got = 0;
                if (!meta_len) { meta_len = -1; until_meta = s->metaint; }
            } else {
                int k = r - i < meta_len - meta_got ? r - i : meta_len - meta_got;
                memcpy(meta + meta_got, buf + i, k);
                meta_got += k; i += k;
                if (meta_got == meta_len) {
                    meta[meta_len] = 0;
                    parse_meta(s, meta);
                    meta_len = -1;
                    until_meta = s->metaint;
                }
            }
        }
    }
out:
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    return got_audio;
}

static void net_task(void *arg)
{
    sess_t *s = arg;
    uint8_t *buf = heap_caps_malloc(4096 + 16 * 255 + 1, MALLOC_CAP_SPIRAM);  // reads, then one metadata block
    bool played = false;
    if (!buf) fail(s, "Not enough memory.");
    while (buf && !s->stop) {
        played |= stream_once(s, buf, (char *)buf + 4096);
        if (s->stop) break;
        // never answered: give up; dropped: try again, a few times in a row at most
        if (!played) { fail(s, "The station could not be reached."); break; }
        if (++s->reconnects > 10) { fail(s, "The connection keeps dropping."); break; }
        ESP_LOGW(TAG, "stream ended, reconnecting");
        set_state(s, ST_CONNECTING);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    heap_caps_free(buf);
    s->net_done = true;
    sess_release(s);
    vTaskDeleteWithCaps(NULL);
}

// ---------------------------------------------------------------- decoder task

static void dec_register(void)
{
    static bool done;
    if (done) return;
    esp_mp3_dec_register();
    esp_aac_dec_register();
    done = true;
}

static int detect_codec(const uint8_t *p, int n)
{
    for (int i = 0; i + 1 < n; i++) {
        if (p[i] != 0xFF || (p[i + 1] & 0xE0) != 0xE0) continue;
        return (p[i + 1] & 0xF6) == 0xF0 ? CODEC_AAC : CODEC_MP3;   // ADTS has layer bits 00
    }
    return CODEC_MP3;
}

// Wait until the ring holds `want` bytes (or the network gave up).
static bool fill(sess_t *s, int want)
{
    while (!s->stop) {
        if ((int)xStreamBufferBytesAvailable(s->ring) >= want) return true;
        if (s->net_done) return xStreamBufferBytesAvailable(s->ring) > 0;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return false;
}

static void dec_task(void *arg)
{
    sess_t *s = arg;
    const int IN = 4096;
    uint8_t *in = heap_caps_malloc(IN, MALLOC_CAP_SPIRAM);
    int out_cap = 16384;
    uint8_t *out = heap_caps_malloc(out_cap, MALLOC_CAP_SPIRAM);
    esp_audio_simple_dec_handle_t dec = NULL;
    bool audio_open = false;
    if (!in || !out) { fail(s, "Not enough memory."); goto done; }
    dec_register();

    // about two seconds of the stream before starting (the bit rate is known with the first data)
    if (!fill(s, 1)) goto done;
    set_state(s, ST_BUFFERING);
    int prebuf = (s->kbps > 0 ? s->kbps : 128) * 1000 / 8 * 2;
    if (prebuf < 12000) prebuf = 12000;
    if (prebuf > RING_SIZE / 2) prebuf = RING_SIZE / 2;
    if (!fill(s, prebuf)) goto done;

    int have = xStreamBufferReceive(s->ring, in, IN, 0);
    if (s->codec == CODEC_UNKNOWN) s->codec = detect_codec(in, have);
    esp_aac_dec_cfg_t aac = ESP_AAC_DEC_CONFIG_DEFAULT();
    aac.aac_plus_enable = true;
    esp_audio_simple_dec_cfg_t cfg = {
        .dec_type = s->codec == CODEC_AAC ? ESP_AUDIO_SIMPLE_DEC_TYPE_AAC : ESP_AUDIO_SIMPLE_DEC_TYPE_MP3,
        .dec_cfg = s->codec == CODEC_AAC ? &aac : NULL,
        .cfg_size = s->codec == CODEC_AAC ? sizeof(aac) : 0,
    };
    if (esp_audio_simple_dec_open(&cfg, &dec) != ESP_AUDIO_ERR_OK) { fail(s, "The decoder could not be started."); goto done; }

    // the previous station may still be letting go of the speaker
    for (int i = 0; i < 100 && audio_busy() && !s->stop; i++) vTaskDelay(pdMS_TO_TICKS(20));
    int errors = 0;
    while (!s->stop) {
        if (have < IN) {
            size_t got = xStreamBufferReceive(s->ring, in + have, IN - have, pdMS_TO_TICKS(100));
            have += got;
            if (!got && !have) {
                if (s->net_done) break;
                // the network fell behind: buffer again (the speaker plays silence meanwhile)
                ESP_LOGW(TAG, "buffer ran out");
                set_state(s, ST_BUFFERING);
                if (!fill(s, prebuf)) break;
                continue;
            }
        }
        esp_audio_simple_dec_raw_t raw = {.buffer = in, .len = have};
        while (raw.len && !s->stop) {
            esp_audio_simple_dec_out_t frame = {.buffer = out, .len = out_cap};
            int ret = esp_audio_simple_dec_process(dec, &raw, &frame);
            if (ret == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
                uint8_t *nb = heap_caps_realloc(out, frame.needed_size, MALLOC_CAP_SPIRAM);
                if (!nb) { fail(s, "Not enough memory."); break; }
                out = nb; out_cap = frame.needed_size;
                continue;
            }
            if (ret != ESP_AUDIO_ERR_OK) {
                if (++errors > 200) { fail(s, "This stream cannot be decoded (MP3 and AAC only)."); break; }
                if (!raw.consumed) raw.consumed = raw.len;      // skip the bad bytes
            } else if (frame.decoded_size) {
                errors = 0;
                esp_audio_simple_dec_info_t info;
                esp_audio_simple_dec_get_info(dec, &info);
                int ch = info.channel ? info.channel : 1, n = frame.decoded_size / 2 / ch;
                int16_t *pcm = (int16_t *)out;
                if (ch == 2) for (int i = 0; i < n; i++) pcm[i] = (pcm[2 * i] + pcm[2 * i + 1]) / 2;
                if (!audio_open) {
                    if (!audio_stream_open(info.sample_rate)) { fail(s, "The speaker is in use by another program."); break; }
                    audio_open = true;
                    ESP_LOGI(TAG, "playing %s: %d Hz, %d channels; internal RAM free %u", s->codec == CODEC_AAC ? "AAC" : "MP3",
                             (int)info.sample_rate, ch, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
                } else if ((int)info.sample_rate != s->rate) audio_stream_rate(info.sample_rate);
                s->rate = info.sample_rate; s->channels = ch;
                if (!s->kbps && info.bitrate) s->kbps = info.bitrate / 1000;
                set_state(s, ST_PLAYING);
                s->reconnects = 0;
                if (!audio_stream_write(pcm, n)) { s->stop = true; break; }   // audio_stop() from elsewhere
            }
            raw.len -= raw.consumed;
            raw.buffer += raw.consumed;
        }
        if (raw.len) memmove(in, raw.buffer, raw.len);
        have = raw.len;
    }
done:
    if (audio_open) audio_stream_close();
    if (dec) esp_audio_simple_dec_close(dec);
    heap_caps_free(in);
    heap_caps_free(out);
    if (s->state != ST_ERROR) {
        if (!s->stop) fail(s, "The stream ended.");
        else s->state = ST_STOPPED;
    }
    s->stop = true;
    sess_release(s);
    vTaskDelete(NULL);
}

static sess_t *sess_start(const char *url)
{
    sess_t *s = heap_caps_calloc(1, sizeof(sess_t), MALLOC_CAP_SPIRAM);
    if (!s) return NULL;
    strlcpy(s->url, url, sizeof(s->url));
    s->ring_mem = heap_caps_malloc(RING_SIZE + 1, MALLOC_CAP_SPIRAM);
    if (s->ring_mem) s->ring = xStreamBufferCreateStatic(RING_SIZE, 1, s->ring_mem, &s->ring_struct);
    if (!s->ring) { heap_caps_free(s->ring_mem); heap_caps_free(s); return NULL; }
    s->refs = 3;            // the GUI and both tasks
    s->state = ST_CONNECTING;
    // internal RAM is scarce: the network task (TLS, HTTP) gets its stack in PSRAM
    if (xTaskCreatePinnedToCoreWithCaps(net_task, "radio_net", 8192, s, 4, NULL, SYS_CORE, MALLOC_CAP_SPIRAM) != pdPASS) {
        vStreamBufferDelete(s->ring); heap_caps_free(s->ring_mem); heap_caps_free(s); return NULL;
    }
    portENTER_CRITICAL(&s_mux);
    s_live++;
    portEXIT_CRITICAL(&s_mux);
    if (xTaskCreatePinnedToCore(dec_task, "radio_dec", 12288, s, 4, NULL, SYS_CORE) != pdPASS) {
        fail(s, "Not enough memory.");
        sess_release(s);    // the decoder's reference
        return s;
    }
    return s;
}

// ---------------------------------------------------------------- stations

static void add_station(const char *name, const char *url)
{
    station_t *n = realloc(s_st, (s_nst + 1) * sizeof(station_t));
    if (!n) return;
    s_st = n;
    s_st[s_nst].name = strdup(name);
    s_st[s_nst].url = strdup(url);
    if (s_st[s_nst].name && s_st[s_nst].url) s_nst++;
}

static void load_stations(void)
{
    for (int i = 0; i < s_nst; i++) { free(s_st[i].name); free(s_st[i].url); }
    free(s_st);
    s_st = NULL; s_nst = 0;
    for (int i = 0; i < N_BUILTIN; i++) add_station(s_builtin[i].name, s_builtin[i].url);
    FILE *f = fopen(USER_FILE, "r");
    if (!f) return;
    char line[URL_MAX + 80];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *bar = strchr(line, '|');
        if (line[0] == '#' || !bar) continue;
        *bar = 0;
        char *url = bar + 1;
        while (*url == ' ') url++;
        for (char *e = bar - 1; e >= line && *e == ' '; e--) *e = 0;
        if (line[0] && (!strncmp(url, "http://", 7) || !strncmp(url, "https://", 8))) add_station(line, url);
    }
    fclose(f);
}

// ---------------------------------------------------------------- window

static window_t *s_win;
static widget_t *s_list, *s_status, *s_title, *s_info, *s_play_btn, *s_vol;
static int s_timer, s_playing = -1;
static sess_t *s_sess;
static int s_volume = 5;

// Radio is mastered loud: the slider (0..10) goes in steps of 3.5 dB up to 1/4 of full scale.
static int volume_pm(int v)
{
    if (v <= 0) return 0;
    return (int)(250.0 * pow(10.0, -(10 - v) * 3.5 / 20.0) + 0.5);
}

static void volume_load(void)
{
    FILE *f = fopen(VOL_FILE, "r");
    if (!f) return;
    int v;
    if (fscanf(f, "volume=%d", &v) == 1 && v >= 0 && v <= 10) s_volume = v;
    fclose(f);
}

static void volume_save(void)
{
    FILE *f = fopen(VOL_FILE, "w");
    if (!f) return;
    fprintf(f, "volume=%d\n", s_volume);
    fclose(f);
}

static void stop_station(void)
{
    if (!s_sess) return;
    s_sess->stop = true;
    sess_release(s_sess);
    s_sess = NULL;
    s_playing = -1;
    ui_listview_set_count(s_list, s_nst);   // repaint the playing mark
}

static void start_station(int i)
{
    stop_station();
    if (i < 0 || i >= s_nst) return;
    // let the previous station's tasks end first: memory for two at once is short
    for (int k = 0; k < 75 && s_live; k++) vTaskDelay(pdMS_TO_TICKS(20));
    net_status_t ns;
    net_status(&ns);
    if (ns.state != NET_CONNECTED) { msgbox(s_win, "Web Radio", net_error_text(-1), MB_INFO, MB_OK); return; }
    if (!badge_communicator_present())
        msgbox(s_win, "Web Radio", "The Communicator is not attached: it has the speaker.", MB_INFO, MB_OK);
    s_sess = sess_start(s_st[i].url);
    if (!s_sess) { msgbox(s_win, "Web Radio", "Not enough memory.", MB_ERROR, MB_OK); return; }
    s_playing = i;
    ui_listview_set_count(s_list, s_nst);
}

static void list_get(widget_t *lv, int i, lv_item_t *out)
{
    out->text = s_st[i].name;
    out->col[0] = i == s_playing ? "playing" : "";
    out->icon = &icon16_app;
}

static void refresh(void *arg)
{
    if (!s_win) return;
    audio_set_volume_pm(volume_pm(ui_slider_get(s_vol)));
    char t[160], title[128] = "", name[64] = "";
    const char *codec = "";
    if (s_sess) {
        sess_t *s = s_sess;
        get_text(s, s->title, title, sizeof(title));
        get_text(s, s->name, name, sizeof(name));
        codec = s->codec == CODEC_AAC ? "AAC" : s->codec == CODEC_MP3 ? "MP3" : "";
        const char *who = s_st[s_playing].name;
        switch (s->state) {
        case ST_CONNECTING: snprintf(t, sizeof(t), "%s: connecting...", who); break;
        case ST_BUFFERING: {
            int fillp = (int)((int64_t)xStreamBufferBytesAvailable(s->ring) * 100 / ((s->kbps ? s->kbps : 128) * 250));
            snprintf(t, sizeof(t), "%s: buffering %d%%", who, fillp > 100 ? 100 : fillp);
            break;
        }
        case ST_PLAYING: snprintf(t, sizeof(t), "%s", who); break;
        case ST_ERROR: {
            char e[96];
            get_text(s, s->err, e, sizeof(e));
            snprintf(t, sizeof(t), "%s: %s", who, e);
            break;
        }
        default: snprintf(t, sizeof(t), "Stopped."); break;
        }
        if (s->state == ST_STOPPED || s->state == ST_ERROR) {
            // finished on its own (or the speaker was taken): keep the message, drop the session
            ui_set_text(s_status, t);
            ui_set_text(s_title, "");
            ui_set_text(s_info, "");
            stop_station();
            ui_set_text(s_play_btn, "&Play");
            return;
        }
        ui_set_text(s_status, t);
        ui_set_text(s_title, title[0] ? title : name);
        if (s->rate) {
            int buffered = (int)((int64_t)xStreamBufferBytesAvailable(s->ring) * 8 / (s->kbps ? s->kbps * 1000 : 128000));
            snprintf(t, sizeof(t), "%s %d kbps, %d.%d kHz, %s; %d s buffered", codec, s->kbps, s->rate / 1000, s->rate % 1000 / 100,
                     s->channels == 2 ? "stereo" : "mono", buffered);
        } else snprintf(t, sizeof(t), "%s", codec);
        ui_set_text(s_info, t);
        if (strcmp(s_play_btn->text, "&Stop")) ui_set_text(s_play_btn, "&Stop");
    } else if (strcmp(s_play_btn->text, "&Play")) ui_set_text(s_play_btn, "&Play");
}

static void on_play(widget_t *b, int code)
{
    if (s_sess) { stop_station(); ui_set_text(s_status, "Stopped."); ui_set_text(s_title, ""); ui_set_text(s_info, ""); refresh(NULL); return; }
    int i = ui_listview_sel(s_list);
    if (i < 0) { msgbox(s_win, "Web Radio", "Choose a station from the list first.", MB_INFO, MB_OK); return; }
    start_station(i);
    refresh(NULL);
}

static void list_action(widget_t *lv, int code)
{
    if (code == UI_ACTIVATE) { start_station(ui_listview_sel(lv)); refresh(NULL); }
}

static void on_edit(widget_t *b, int code)
{
    if (!fs_exists(USER_FILE)) {
        FILE *f = fopen(USER_FILE, "w");
        if (f) {
            fputs("# Your own stations, one per line: Name|URL (an MP3 or AAC stream, not a playlist).\n"
                  "# Close the Web Radio and open it again to see them.\n"
                  "# Radio Swiss Jazz|http://stream.srg-ssr.ch/m/rsj/mp3_128\n", f);
            fclose(f);
        }
    }
    app_launch_name("Editor", USER_FILE);
}

static void on_destroy(window_t *w)
{
    timer_del(s_timer);
    if (ui_slider_get(s_vol) != s_volume) { s_volume = ui_slider_get(s_vol); volume_save(); }
    stop_station();
    s_win = NULL;
}

// A station's name (or a stream's address) to play at once.
static void play_arg(const char *arg)
{
    if (!arg || !arg[0]) return;
    for (int i = 0; i < s_nst; i++) {
        if (strcasecmp(s_st[i].name, arg) && strcmp(s_st[i].url, arg)) continue;
        ui_listview_select(s_list, i);
        start_station(i);
        refresh(NULL);
        return;
    }
    if (strncmp(arg, "http://", 7) && strncmp(arg, "https://", 8)) return;
    add_station(arg, arg);
    ui_listview_set_count(s_list, s_nst);
    ui_listview_select(s_list, s_nst - 1);
    start_station(s_nst - 1);
    refresh(NULL);
}

void app_radio(const char *arg)
{
    if (s_win) { wm_activate(s_win); play_arg(arg); return; }
    load_stations();
    volume_load();
    audio_set_volume_pm(volume_pm(s_volume));
    window_t *w = wm_create("Web Radio", 284, 200, 0);
    w->icon = &icon16_app;
    s_win = w;
    s_list = ui_listview(w, 4, 4, 276, 104, list_get);
    static const char *const titles[] = {"Station", ""};
    static const int widths[] = {196, 60};
    ui_listview_columns(s_list, 2, titles, widths);
    ui_listview_set_count(s_list, s_nst);
    s_list->on_action = list_action;
    s_status = ui_label(w, 6, 112, 272, 14, "Choose a station and press Play.");
    s_title = ui_label(w, 6, 128, 272, 14, "");
    s_info = ui_label(w, 6, 144, 272, 14, "");
    s_play_btn = ui_button(w, 4, 172, 52, 22, "&Play", on_play);
    ui_label(w, 62, 178, 50, 14, "&Volume:");
    s_vol = ui_slider(w, 112, 172, 100, 0, 10, s_volume);
    ui_button(w, 218, 172, 62, 22, "&More...", on_edit);
    w->on_destroy = on_destroy;
    w->focus = s_list;
    ui_listview_select(s_list, 0);
    s_timer = timer_add(250, true, refresh, NULL);
    wm_show(w);
    play_arg(arg);
}
