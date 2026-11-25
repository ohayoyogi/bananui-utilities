#include "ppm.h"
#include <stdio.h>
#include <stdint.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Header tokens skip comments, but raster bytes must never be skipped. */
static gboolean token(FILE *file, char *out, size_t capacity)
{
    int c;
    do {
        c = fgetc(file);
        if (c == '#') while (c != EOF && c != '\n') c = fgetc(file);
    } while (c != EOF && g_ascii_isspace(c));
    size_t n = 0;
    while (c != EOF && !g_ascii_isspace(c) && c != '#') {
        if (n + 1 >= capacity) return FALSE;
        out[n++] = c; c = fgetc(file);
    }
    if (c != EOF) ungetc(c, file);
    out[n] = 0;
    return n > 0;
}
static gboolean number(FILE *file, long *value)
{
    char buf[32], *end;
    if (!token(file, buf, sizeof buf)) return FALSE;
    errno = 0; *value = strtol(buf, &end, 10);
    return !errno && !*end && *value > 0;
}
cairo_surface_t *ppm_read(const char *path, GError **error)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        g_set_error_literal(error, G_FILE_ERROR, g_file_error_from_errno(errno), "プレビューを読み込めません");
        return NULL;
    }
    char magic[8]; long width, height, max;
    cairo_surface_t *surface = NULL;
    if (!token(file, magic, sizeof magic) || strcmp(magic, "P6") ||
        !number(file, &width) || !number(file, &height) || !number(file, &max) ||
        width > 4096 || height > 4096 || width * height > 4194304 || max != 255) goto invalid;
    int separator = fgetc(file);
    if (separator == EOF || !g_ascii_isspace(separator)) goto invalid;
    if (separator == '\r') { int c = fgetc(file); if (c != '\n' && c != EOF) ungetc(c, file); }
    surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, width, height);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) goto invalid;
    unsigned char *pixels = cairo_image_surface_get_data(surface);
    int stride = cairo_image_surface_get_stride(surface);
    unsigned char rgb[4096 * 3];
    for (long y = 0; y < height; y++) {
        uint32_t *row = (uint32_t *)(pixels + y * stride);
        if (fread(rgb, 3, width, file) != (size_t)width) goto invalid;
        for (long x = 0; x < width; x++) {
            row[x] = ((uint32_t)rgb[x * 3] << 16) | ((uint32_t)rgb[x * 3 + 1] << 8) | rgb[x * 3 + 2];
        }
    }
    cairo_surface_mark_dirty(surface);
    fclose(file); return surface;
invalid:
    if (surface) cairo_surface_destroy(surface);
    fclose(file);
    g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "プレビューの形式が正しくありません");
    return NULL;
}
