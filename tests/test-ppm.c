#include "../src/ppm.h"
#include <glib/gstdio.h>
#include <stdint.h>
#include <unistd.h>
static char *path;
static void valid(void)
{
    const char data[] = "P6\r\n# comment\r\n2 1\r\n255\r\n\x20\x0a\x23\xff\x00\x7f";
    g_file_set_contents(path, data, sizeof data - 1, NULL);
    GError *error = NULL;
    cairo_surface_t *s = ppm_read(path, &error);
    g_assert_no_error(error); g_assert_nonnull(s);
    g_assert_cmpint(cairo_image_surface_get_width(s), ==, 2);
    uint32_t *pixels = (uint32_t *)cairo_image_surface_get_data(s);
    g_assert_cmphex(pixels[0], ==, 0x200a23);
    g_assert_cmphex(pixels[1], ==, 0xff007f);
    cairo_surface_destroy(s);
}
static void invalid(void)
{
    const char *bad[] = {"", "P3 1 1 255\nabc", "P6 -1 1 255\nabc", "P6 1 1 65535\nabc", "P6 9999999999999 1 255\nabc", "P6 4096 4096 255\n", "P6 1 1 255", "P6 1 1 255\nab", "P6 1 x 255\nabc", "P6 1 1 255#oops\nabc"};
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        GError *error = NULL;
        g_file_set_contents(path, bad[i], -1, NULL);
        g_assert_null(ppm_read(path, &error));
        g_assert_error(error, G_FILE_ERROR, G_FILE_ERROR_INVAL);
        g_clear_error(&error);
    }
}
int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    int fd = g_file_open_tmp("bananui-ppm-XXXXXX", &path, NULL);
    close(fd);
    g_test_add_func("/ppm/comments-crlf-binary", valid);
    g_test_add_func("/ppm/reject-malformed-truncated-oversize", invalid);
    int result = g_test_run(); g_remove(path); g_free(path); return result;
}
