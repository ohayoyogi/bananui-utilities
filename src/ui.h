/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Drawing helpers shared with the settings application. */
#pragma once
#include <bananui/bananui.h>
#include <pango/pangocairo.h>

static inline PangoLayout *ui_layout(cairo_t *cr, const char *value, int width, int size, gboolean single)
{
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *font = pango_font_description_from_string("Sans");
    pango_font_description_set_absolute_size(font, size * PANGO_SCALE);
    pango_layout_set_font_description(layout, font);
    pango_layout_set_text(layout, value ? value : "", -1);
    pango_layout_set_width(layout, MAX(1, width) * PANGO_SCALE);
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    pango_layout_set_single_paragraph_mode(layout, single);
    pango_layout_set_height(layout, single ? -1 : -2);
    pango_font_description_free(font);
    return layout;
}
static inline void ui_draw_text(cairo_t *cr, const char *value, double x, double y, int width, int size, gboolean single)
{
    PangoLayout *layout = ui_layout(cr, value, width, size, single);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
}
/* The height ui_text (up to two lines) or ui_line takes. */
static inline int ui_text_height(cairo_t *cr, const char *value, int width, int size, gboolean single)
{
    PangoLayout *layout = ui_layout(cr, value, width, size, single);
    int w, h;
    pango_layout_get_pixel_size(layout, &w, &h);
    g_object_unref(layout);
    return h;
}
static inline void ui_text(cairo_t *cr, const char *value, double x, double y, int width, int size)
{
    ui_draw_text(cr, value, x, y, width, size, FALSE);
}
static inline void ui_line(cairo_t *cr, const char *value, double x, double y, int width, int size)
{
    ui_draw_text(cr, value, x, y, width, size, TRUE);
}
/* Draws the page with its title and the key help at the bottom (wrapped to two lines
 * on narrow screens); returns where the help begins. */
static inline double ui_background(bWindow *wnd, const char *title, const char *footer)
{
    cairo_t *cr = wnd->renderer;
    cairo_set_source_rgb(cr, .055, .08, .12); cairo_paint(cr);
    cairo_set_source_rgb(cr, .12, .23, .32);
    cairo_rectangle(cr, 0, 0, wnd->width, 43); cairo_fill(cr);
    cairo_set_source_rgb(cr, .95, .98, 1);
    ui_line(cr, title, 10, 10, wnd->width - 20, 18);
    if (!footer || !*footer) return wnd->height - 4;
    /* Too long for one line: break between the items (separated by "　"), not inside one. */
    g_autofree char *text = g_strdup(footer ? footer : "");
    if (ui_text_height(cr, text, wnd->width - 16, 12, FALSE) > ui_text_height(cr, "", wnd->width - 16, 12, FALSE)) {
        g_auto(GStrv) items = g_strsplit(text, "　", -1);
        g_free(text);
        text = g_strjoinv("\n", items);
    }
    double top = wnd->height - ui_text_height(cr, text, wnd->width - 16, 12, FALSE) - 6;
    cairo_set_source_rgb(cr, .65, .8, .87);
    ui_text(cr, text, 8, top, wnd->width - 16, 12);
    return top;
}
/* One line with its baseline at y: lines in Latin and in Japanese fonts then sit alike. */
static inline void ui_line_at_baseline(cairo_t *cr, const char *value, double x, double y, int width, int size)
{
    PangoLayout *layout = ui_layout(cr, value, width, size, TRUE);
    cairo_move_to(cr, x, y - pango_layout_get_baseline(layout) / (double)PANGO_SCALE);
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
}
static inline int ui_baseline(cairo_t *cr, const char *value, int size)
{
    PangoLayout *layout = ui_layout(cr, value, 1000, size, TRUE);
    int baseline = pango_layout_get_baseline(layout) / PANGO_SCALE;
    g_object_unref(layout);
    return baseline;
}
/* Rows ("heading" or "heading\ndetail") between top and bottom, scrolled to keep the
 * selected one visible. Each row is as tall as its text, plus a little padding. */
static inline void ui_list(bWindow *wnd, GPtrArray *rows, int selected, double top, double bottom)
{
    cairo_t *cr = wnd->renderer;
    const int pad = 5, gap = 2, width = wnd->width - 26;
    const int h1 = ui_text_height(cr, "Agあ", width, 14, TRUE);
    const int h2 = ui_text_height(cr, "Agあ", width, 12, TRUE);
    const int b1 = ui_baseline(cr, "Agあ", 14), b2 = ui_baseline(cr, "Agあ", 12);
    int n = rows->len;
    g_autofree int *height = g_new0(int, MAX(1, n));
    for (int i = 0; i < n; i++)
        height[i] = pad * 2 + h1 + (strchr(g_ptr_array_index(rows, i), '\n') ? h2 + 1 : 0);
    double avail = bottom - top - 4;
    /* The first row shown: as early as possible with the selected one still in view. */
    int start = MAX(0, MIN(selected, n - 1));
    for (double used = start < n ? height[start] + gap : 0;
         start > 0 && used + height[start - 1] + gap <= avail; start--)
        used += height[start - 1] + gap;
    if (selected < 0 || selected >= n) start = 0;
    double y = top;
    int end = start;
    for (; end < n && y + height[end] <= top + avail + 0.5; end++) {
        int h = height[end];
        if (end == selected) {
            cairo_set_source_rgb(cr, .09, .4, .52);
            cairo_rectangle(cr, 5, y, wnd->width - 10, h); cairo_fill(cr);
        }
        cairo_set_source_rgb(cr, .94, .97, 1);
        const char *value = g_ptr_array_index(rows, end);
        const char *newline = strchr(value, '\n');
        cairo_save(cr);
        cairo_rectangle(cr, 5, y, wnd->width - 10, h); cairo_clip(cr);
        if (newline) {
            g_autofree char *heading = g_strndup(value, newline - value);
            ui_line_at_baseline(cr, heading, 12, y + pad + b1, width, 14);
            cairo_set_source_rgb(cr, .7, .8, .86);
            ui_line_at_baseline(cr, newline + 1, 12, y + pad + h1 + 1 + b2, width, 12);
        } else ui_line_at_baseline(cr, value, 12, y + pad + b1, width, 14);
        cairo_restore(cr);
        y += h + gap;
    }
    /* More rows than fit: a thin bar on the right shows where the view is. */
    int visible = MAX(1, end - start);
    if (n > visible) {
        double h = avail, bar = MAX(12, h * visible / n);
        cairo_set_source_rgba(cr, .65, .86, .9, .6);
        cairo_rectangle(cr, wnd->width - 4, top + (h - bar) * start / (n - visible), 3, bar);
        cairo_fill(cr);
    }
}
