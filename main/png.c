// PNG pictures for the Picture Viewer, dithered to the 64-colour palette like the BMPs.
//
// All of PNG's pixel formats: greyscale, palette, RGB, with or without alpha, 1 to 16 bits per
// channel, and Adam7 interlacing. Transparency (alpha or tRNS) is blended over white. The zlib
// data is inflated by the decompressor in the ESP32-S3's ROM (miniz tinfl), so this needs no
// library. Ancillary chunks (gamma, colour profiles, text) are ignored.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "esp_heap_caps.h"
#include "miniz.h"
#include "image.h"

#define MAX_SIDE 4096

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

// Floyd-Steinberg, shared with the BMP loader: rgb is w pixels of R, G, B; e0 holds the errors for
// this row and e1 collects them for the next one (both (w + 2) * 3, e1 zeroed by the caller).
void img_dither_row(const uint8_t *rgb, int w, uint8_t *dst, int16_t *e0, int16_t *e1)
{
    for (int x = 0; x < w; x++) {
        uint8_t pix = 0;
        for (int k = 0; k < 3; k++) {
            int v = rgb[x * 3 + k] + e0[(x + 1) * 3 + k] / 16;
            if (v < 0) v = 0;
            if (v > 255) v = 255;
            int q = (v + 42) / 85;          // nearest of 0, 85, 170, 255
            int err_v = v - q * 85;
            pix |= q << (k * 2);
            e0[(x + 2) * 3 + k] += err_v * 7;
            e1[x * 3 + k] += err_v * 3;
            e1[(x + 1) * 3 + k] += err_v * 5;
            e1[(x + 2) * 3 + k] += err_v;
        }
        dst[x] = pix;
    }
}

static inline int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

// Undo the per-row filters of one (sub)image in place: h rows of 1 + rb bytes.
static bool unfilter(uint8_t *data, int rb, int h, int bpp_bytes)
{
    uint8_t *prev = NULL;
    for (int y = 0; y < h; y++) {
        uint8_t *row = data + (size_t)y * (rb + 1);
        int f = row[0];
        uint8_t *p = row + 1;
        switch (f) {
        case 0: break;
        case 1: for (int i = bpp_bytes; i < rb; i++) p[i] += p[i - bpp_bytes]; break;
        case 2: if (prev) for (int i = 0; i < rb; i++) p[i] += prev[i]; break;
        case 3:
            for (int i = 0; i < rb; i++) {
                int a = i >= bpp_bytes ? p[i - bpp_bytes] : 0, b = prev ? prev[i] : 0;
                p[i] += (a + b) >> 1;
            }
            break;
        case 4:
            for (int i = 0; i < rb; i++) {
                int a = i >= bpp_bytes ? p[i - bpp_bytes] : 0, b = prev ? prev[i] : 0;
                int c = prev && i >= bpp_bytes ? prev[i - bpp_bytes] : 0;
                p[i] += paeth(a, b, c);
            }
            break;
        default: return false;
        }
        prev = p;
    }
    return true;
}

typedef struct {
    int w, h, depth, ctype, channels, bpp_bits;
    uint8_t pal[256][4];               // RGBA
    int npal;
    bool has_trns;
    uint16_t trns[3];                  // greyscale or RGB transparent colour (in sample units)
} png_t;

static inline int sample(const uint8_t *p, int depth, int idx)   // idx = sample number in the row
{
    switch (depth) {
    case 16: return p[idx * 2] << 8 | p[idx * 2 + 1];
    case 8: return p[idx];
    default: {
        int bit = idx * depth;
        return (p[bit >> 3] >> (8 - depth - (bit & 7))) & ((1 << depth) - 1);
    }
    }
}

// One pixel of a filtered-out row as 8-bit RGB, blended over white.
static void pixel_rgb(const png_t *g, const uint8_t *p, int x, uint8_t *out)
{
    int d = g->depth, maxv = (1 << d) - 1;
    int r, gr, b, a = 255;
    if (g->ctype == 3) {
        int i = sample(p, d, x);
        if (i >= g->npal) i = 0;
        r = g->pal[i][0]; gr = g->pal[i][1]; b = g->pal[i][2]; a = g->pal[i][3];
    } else {
        int c0 = sample(p, d, x * g->channels);
        if (g->ctype == 0 || g->ctype == 4) {
            if (g->ctype == 0 && g->has_trns && c0 == g->trns[0]) a = 0;
            r = gr = b = c0 * 255 / maxv;
            if (g->ctype == 4) a = sample(p, d, x * 2 + 1) * 255 / maxv;
        } else {
            int c1 = sample(p, d, x * g->channels + 1), c2 = sample(p, d, x * g->channels + 2);
            if (g->ctype == 2 && g->has_trns && c0 == g->trns[0] && c1 == g->trns[1] && c2 == g->trns[2]) a = 0;
            r = c0 * 255 / maxv; gr = c1 * 255 / maxv; b = c2 * 255 / maxv;
            if (g->ctype == 6) a = sample(p, d, x * 4 + 3) * 255 / maxv;
        }
    }
    if (a < 255) {   // over white
        r = (r * a + 255 * (255 - a)) / 255;
        gr = (gr * a + 255 * (255 - a)) / 255;
        b = (b * a + 255 * (255 - a)) / 255;
    }
    out[0] = r; out[1] = gr; out[2] = b;
}

uint8_t *png_load(const char *path, int *out_w, int *out_h, const char **err)
{
    uint8_t *file = NULL, *idat = NULL, *raw = NULL, *out = NULL, *rgb = NULL;
    int16_t *e0 = NULL, *e1 = NULL;
    tinfl_decompressor *inf = NULL;
    png_t g;
    memset(&g, 0, sizeof(g));
    *err = "The file could not be opened.";
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    *err = "The picture file is too large.";
    if (len <= 0 || len > 8 * 1024 * 1024) goto done;
    *err = "Not enough memory for this picture.";
    file = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    idat = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    if (!file || !idat) goto done;
    *err = "The picture file could not be read.";
    if (fread(file, 1, len, f) != (size_t)len) goto done;

    *err = "This is not a PNG picture.";
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    if (len < 8 + 25 || memcmp(file, sig, 8)) goto done;
    *err = "The picture file is damaged.";
    size_t nidat = 0;
    int interlace = 0;
    bool have_ihdr = false;
    for (long pos = 8; pos + 12 <= len;) {
        uint32_t clen = be32(file + pos);
        const uint8_t *type = file + pos + 4, *d = file + pos + 8;
        if (clen > (uint32_t)(len - pos - 12)) goto done;
        if (!memcmp(type, "IHDR", 4) && clen >= 13) {
            g.w = be32(d); g.h = be32(d + 4); g.depth = d[8]; g.ctype = d[9]; interlace = d[12];
            have_ihdr = true;
        } else if (!memcmp(type, "PLTE", 4)) {
            g.npal = clen / 3 > 256 ? 256 : clen / 3;
            for (int i = 0; i < g.npal; i++) { g.pal[i][0] = d[i * 3]; g.pal[i][1] = d[i * 3 + 1]; g.pal[i][2] = d[i * 3 + 2]; g.pal[i][3] = 255; }
        } else if (!memcmp(type, "tRNS", 4)) {
            if (g.ctype == 3) for (uint32_t i = 0; i < clen && i < 256; i++) g.pal[i][3] = d[i];
            else if (g.ctype == 0 && clen >= 2) { g.trns[0] = d[0] << 8 | d[1]; g.has_trns = true; }
            else if (g.ctype == 2 && clen >= 6) { for (int k = 0; k < 3; k++) g.trns[k] = d[k * 2] << 8 | d[k * 2 + 1]; g.has_trns = true; }
        } else if (!memcmp(type, "IDAT", 4)) {
            memcpy(idat + nidat, d, clen);
            nidat += clen;
        } else if (!memcmp(type, "IEND", 4)) break;
        pos += 12 + clen;
    }
    free(file); file = NULL;
    if (!have_ihdr || !nidat) goto done;
    static const int8_t chans[7] = {1, 0, 3, 1, 2, 0, 4};
    *err = "This kind of PNG is not supported.";
    if (g.ctype > 6 || !chans[g.ctype] || interlace > 1) goto done;
    if (!(g.depth == 1 || g.depth == 2 || g.depth == 4 || g.depth == 8 || g.depth == 16)) goto done;
    if (g.ctype == 3 && (g.depth > 8 || !g.npal)) goto done;
    if ((g.ctype == 2 || g.ctype == 4 || g.ctype == 6) && g.depth < 8) goto done;
    *err = "The picture is too large (the limit is 4096 x 4096).";
    if (g.w <= 0 || g.h <= 0 || g.w > MAX_SIDE || g.h > MAX_SIDE) goto done;
    g.channels = chans[g.ctype];
    g.bpp_bits = g.channels * g.depth;
    int bpp_bytes = g.bpp_bits < 8 ? 1 : g.bpp_bits / 8;

    // size of the inflated data: one or seven (Adam7) sub-images, each row with a filter byte
    static const uint8_t a7x0[7] = {0, 4, 0, 2, 0, 1, 0}, a7y0[7] = {0, 0, 4, 0, 2, 0, 1};
    static const uint8_t a7dx[7] = {8, 8, 4, 4, 2, 2, 1}, a7dy[7] = {8, 8, 8, 4, 4, 2, 2};
    int passes = interlace ? 7 : 1;
    size_t raw_len = 0;
    for (int p = 0; p < passes; p++) {
        int pw = interlace ? (g.w - a7x0[p] + a7dx[p] - 1) / a7dx[p] : g.w;
        int ph = interlace ? (g.h - a7y0[p] + a7dy[p] - 1) / a7dy[p] : g.h;
        if (pw > 0 && ph > 0) raw_len += (size_t)ph * (1 + ((size_t)pw * g.bpp_bits + 7) / 8);
    }
    *err = "Not enough memory for this picture.";
    raw = heap_caps_malloc(raw_len, MALLOC_CAP_SPIRAM);
    out = heap_caps_malloc((size_t)g.w * g.h, MALLOC_CAP_SPIRAM);
    if (interlace) rgb = heap_caps_malloc((size_t)g.w * g.h * 3, MALLOC_CAP_SPIRAM);
    else rgb = heap_caps_malloc((size_t)g.w * 3, MALLOC_CAP_SPIRAM);
    e0 = heap_caps_calloc((g.w + 2) * 3, sizeof(int16_t), MALLOC_CAP_SPIRAM);
    e1 = heap_caps_calloc((g.w + 2) * 3, sizeof(int16_t), MALLOC_CAP_SPIRAM);
    inf = heap_caps_malloc(sizeof(tinfl_decompressor), MALLOC_CAP_SPIRAM);
    if (!raw || !out || !rgb || !e0 || !e1 || !inf) goto done;

    *err = "The picture data is damaged.";
    tinfl_init(inf);
    size_t in_len = nidat, out_len = raw_len;
    tinfl_status st = tinfl_decompress(inf, idat, &in_len, raw, raw, &out_len,
                                       TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    if (st < TINFL_STATUS_DONE || out_len != raw_len) goto done;
    free(idat); idat = NULL;

    if (!interlace) {
        size_t rb = ((size_t)g.w * g.bpp_bits + 7) / 8;
        if (!unfilter(raw, rb, g.h, bpp_bytes)) goto done;
        for (int y = 0; y < g.h; y++) {
            const uint8_t *p = raw + (size_t)y * (rb + 1) + 1;
            for (int x = 0; x < g.w; x++) pixel_rgb(&g, p, x, rgb + x * 3);
            memset(e1, 0, (g.w + 2) * 3 * sizeof(int16_t));
            img_dither_row(rgb, g.w, out + (size_t)y * g.w, e0, e1);
            int16_t *t = e0; e0 = e1; e1 = t;
        }
    } else {
        uint8_t *sub = raw;
        for (int p = 0; p < 7; p++) {
            int pw = (g.w - a7x0[p] + a7dx[p] - 1) / a7dx[p], ph = (g.h - a7y0[p] + a7dy[p] - 1) / a7dy[p];
            if (pw <= 0 || ph <= 0) continue;
            size_t rb = ((size_t)pw * g.bpp_bits + 7) / 8;
            if (!unfilter(sub, rb, ph, bpp_bytes)) goto done;
            for (int y = 0; y < ph; y++) {
                const uint8_t *row = sub + (size_t)y * (rb + 1) + 1;
                for (int x = 0; x < pw; x++)
                    pixel_rgb(&g, row, x, rgb + ((size_t)(a7y0[p] + y * a7dy[p]) * g.w + a7x0[p] + x * a7dx[p]) * 3);
            }
            sub += (size_t)ph * (rb + 1);
        }
        for (int y = 0; y < g.h; y++) {
            memset(e1, 0, (g.w + 2) * 3 * sizeof(int16_t));
            img_dither_row(rgb + (size_t)y * g.w * 3, g.w, out + (size_t)y * g.w, e0, e1);
            int16_t *t = e0; e0 = e1; e1 = t;
        }
    }
    *out_w = g.w; *out_h = g.h;
    *err = NULL;
done:
    if (*err) { free(out); out = NULL; }
    free(file); free(idat); free(raw); free(rgb); free(e0); free(e1); free(inf);
    fclose(f);
    return out;
}
