#pragma once
#include <bananui/bananui.h>
#include <pango/pangocairo.h>

static inline void ui_draw_text(cairo_t *cr, const char *value, double x, double y, int width, int size, gboolean single)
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
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, layout);
    pango_font_description_free(font);
    g_object_unref(layout);
}
static inline void ui_text(cairo_t *cr, const char *value, double x, double y, int width, int size)
{
    ui_draw_text(cr, value, x, y, width, size, FALSE);
}
static inline void ui_line(cairo_t *cr, const char *value, double x, double y, int width, int size)
{
    ui_draw_text(cr, value, x, y, width, size, TRUE);
}
static inline void ui_background(bWindow *wnd, const char *title, const char *footer)
{
    cairo_t *cr = wnd->renderer;
    cairo_set_source_rgb(cr, .055, .08, .12); cairo_paint(cr);
    cairo_set_source_rgb(cr, .12, .23, .32);
    cairo_rectangle(cr, 0, 0, wnd->width, 43); cairo_fill(cr);
    cairo_set_source_rgb(cr, .95, .98, 1);
    ui_text(cr, title, 10, 10, wnd->width - 20, 18);
    cairo_set_source_rgb(cr, .65, .8, .87);
    ui_text(cr, footer, 8, wnd->height - 27, wnd->width - 16, 12);
}
static inline void ui_list(bWindow *wnd, GPtrArray *rows, int selected, const char *status, gboolean system_bar)
{
    cairo_t *cr = wnd->renderer;
    int visible = MAX(1, (wnd->height - (system_bar ? 108 : 135)) / 48);
    int start = MAX(0, selected - visible + 1);
    for (int i = start; i < (int)rows->len && i < start + visible; i++) {
        int y = 48 + (i - start) * 48;
        if (i == selected) {
            cairo_set_source_rgb(cr, .09, .4, .52);
            cairo_rectangle(cr, 5, y, wnd->width - 10, 46); cairo_fill(cr);
        }
        cairo_set_source_rgb(cr, .94, .97, 1);
        const char *value = g_ptr_array_index(rows, i);
        const char *newline = strchr(value, '\n');
        cairo_save(cr);
        cairo_rectangle(cr, 5, y, wnd->width - 10, 46); cairo_clip(cr);
        if (newline) {
            g_autofree char *heading = g_strndup(value, newline - value);
            ui_line(cr, heading, 12, y + 1, wnd->width - 26, 14);
            ui_line(cr, newline + 1, 12, y + 24, wnd->width - 26, 12);
        } else ui_line(cr, value, 12, y + 4, wnd->width - 26, 14);
        cairo_restore(cr);
    }
    cairo_set_source_rgb(cr, .65, .86, .9);
    ui_text(cr, status, 10, wnd->height - (system_bar ? 49 : 76), wnd->width - 20, 12);
}
