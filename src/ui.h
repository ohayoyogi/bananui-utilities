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
/* Rows ("heading" or "heading\ndetail") between top and bottom, scrolled to keep the
 * selected one visible. */
static inline void ui_list(bWindow *wnd, GPtrArray *rows, int selected, double top, double bottom)
{
    cairo_t *cr = wnd->renderer;
    const int row = 48;
    int visible = MAX(1, (int)(bottom - top - 4) / row);
    int start = MAX(0, selected - visible + 1);
    for (int i = start; i < (int)rows->len && i < start + visible; i++) {
        double y = top + (i - start) * row;
        if (i == selected) {
            cairo_set_source_rgb(cr, .09, .4, .52);
            cairo_rectangle(cr, 5, y, wnd->width - 10, row - 2); cairo_fill(cr);
        }
        cairo_set_source_rgb(cr, .94, .97, 1);
        const char *value = g_ptr_array_index(rows, i);
        const char *newline = strchr(value, '\n');
        cairo_save(cr);
        cairo_rectangle(cr, 5, y, wnd->width - 10, row - 2); cairo_clip(cr);
        if (newline) {
            g_autofree char *heading = g_strndup(value, newline - value);
            ui_line(cr, heading, 12, y + 1, wnd->width - 26, 14);
            ui_line(cr, newline + 1, 12, y + 24, wnd->width - 26, 12);
        } else ui_line(cr, value, 12, y + 4, wnd->width - 26, 14);
        cairo_restore(cr);
    }
    /* More rows than fit: a thin bar on the right shows where the view is. */
    if ((int)rows->len > visible) {
        double h = bottom - top - 4, bar = MAX(12, h * visible / rows->len);
        cairo_set_source_rgba(cr, .65, .86, .9, .6);
        cairo_rectangle(cr, wnd->width - 4, top + (h - bar) * start / (rows->len - visible), 3, bar);
        cairo_fill(cr);
    }
}
