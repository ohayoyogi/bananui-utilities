/* SPDX-License-Identifier: MIT */
#include "video-core.h"
#include <glib/gstdio.h>
#include <math.h>
#include <utime.h>

static void scan(void)
{
    g_autofree char *dir = g_dir_make_tmp("video-test-XXXXXX", NULL);
    g_assert_nonnull(dir);
    g_autofree char *old = g_build_filename(dir, "old.MP4", NULL);
    g_autofree char *newer = g_build_filename(dir, "new.mkv", NULL);
    g_autofree char *other = g_build_filename(dir, "other.txt", NULL);
    g_assert_true(g_file_set_contents(old, "abc", -1, NULL));
    g_assert_true(g_file_set_contents(newer, "abcd", -1, NULL));
    g_assert_true(g_file_set_contents(other, "x", -1, NULL));
    struct utimbuf times = {.actime = 10, .modtime = 10};
    g_assert_cmpint(utime(old, &times), ==, 0);
    const char *roots[] = {dir, dir, NULL};
    g_autoptr(GPtrArray) files = video_scan(roots);
    g_assert_cmpuint(files->len, ==, 2);
    VideoFile *first = g_ptr_array_index(files, 0);
    g_assert_cmpstr(first->path, ==, newer);
    g_assert_cmpuint(first->size, ==, 4);
    g_assert_false(video_name_matches("movie.mp4.txt"));
    g_unlink(old);
    g_unlink(newer);
    g_unlink(other);
    g_rmdir(dir);
}
static void math_checks(void)
{
    g_autofree char *time = video_format_time(3661);
    g_assert_cmpstr(time, ==, "1:01:01");
    double w, h;
    video_fit(240, 427, 4.0 / 3.0, FALSE, &w, &h);
    g_assert_cmpfloat_with_epsilon(w, 240, .01);
    g_assert_cmpfloat_with_epsilon(h, 180, .01);
    video_fit(240, 427, 4.0 / 3.0, TRUE, &w, &h);
    g_assert_cmpfloat_with_epsilon(h, 320, .01);
    g_assert_cmpfloat_with_epsilon(video_audio_clock(10, 4800, 48000, 2400, 48000), 10.05, .0001);
    g_assert_true(video_frame_late(1, 1.2));
    g_assert_false(video_frame_late(1, 1.05));
}
int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/video/scan", scan);
    g_test_add_func("/video/math", math_checks);
    return g_test_run();
}
