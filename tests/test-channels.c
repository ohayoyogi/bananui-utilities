#include "../src/channels.h"
#include <glib/gstdio.h>

static void test_parse(void)
{
    Channel *c = channel_parse_scan_line("27 557143 lock -81 NHK携帯G・東京");
    g_assert_nonnull(c);
    g_assert_cmpint(c->number, ==, 27);
    g_assert_cmpint(c->rssi, ==, -81);
    g_assert_cmpstr(c->name, ==, "NHK携帯G・東京");
    channel_free(c);
    /* A name with spaces stays whole; a channel without a name is still a channel. */
    c = channel_parse_scan_line("21 521143 lock -88 TOKYO MX 1");
    g_assert_cmpstr(c->name, ==, "TOKYO MX 1");
    channel_free(c);
    c = channel_parse_scan_line("22 527143 lock -87");
    g_assert_cmpstr(c->name, ==, "");
    channel_free(c);
    g_assert_null(channel_parse_scan_line("23 533143 none -87"));
    g_assert_null(channel_parse_scan_line("ch 23: 533143 kHz: no lock"));
    g_assert_null(channel_parse_scan_line("99 1 lock -1 x"));
}

static void test_round_trip(void)
{
    g_autofree char *dir = g_dir_make_tmp("tv-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "sub", "channels", NULL);
    GPtrArray *list = g_ptr_array_new_with_free_func((GDestroyNotify)channel_free);
    g_ptr_array_add(list, channel_parse_scan_line("21 521143 lock -88 名前\tタブ"));
    g_ptr_array_add(list, channel_parse_scan_line("27 557143 lock -81 NHK携帯G・東京"));
    g_assert_true(channels_save(path, list, NULL));
    GPtrArray *loaded = channels_load(path);
    g_assert_cmpuint(loaded->len, ==, 2);
    g_assert_cmpstr(((Channel *)g_ptr_array_index(loaded, 0))->name, ==, "名前 タブ");
    g_assert_cmpint(channels_find(loaded, 27), ==, 1);
    g_assert_cmpint(channels_find(loaded, 30), ==, -1);
    g_ptr_array_unref(list);
    g_ptr_array_unref(loaded);
    g_autofree char *sub = g_path_get_dirname(path);
    g_unlink(path); g_rmdir(sub); g_rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/channels/parse", test_parse);
    g_test_add_func("/channels/round-trip", test_round_trip);
    return g_test_run();
}
