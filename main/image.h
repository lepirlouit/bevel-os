// Picture loading for the Picture Viewer: BMP (app_misc.c) and PNG (png.c), both returned as
// w x h RGB222 pixels in PSRAM (caller frees), dithered with Floyd-Steinberg.
#pragma once
#include <stdint.h>

uint8_t *bmp_load(const char *path, int *out_w, int *out_h, const char **err);
uint8_t *png_load(const char *path, int *out_w, int *out_h, const char **err);
// BMP or PNG, chosen by the file's first bytes
uint8_t *img_load(const char *path, int *out_w, int *out_h, const char **err);
void img_dither_row(const uint8_t *rgb, int w, uint8_t *dst, int16_t *e0, int16_t *e1);
