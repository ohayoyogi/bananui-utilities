#include "../src/audio.h"
#include <glib/gstdio.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static void audio(void)
{
    g_autofree char *dir = g_dir_make_tmp("settings-audio-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "audio.ini", NULL);
    g_autofree char *lock = g_strconcat(path, ".lock", NULL);
    g_autofree char *fifo = g_build_filename(dir, "request", NULL);
    g_assert_cmpint(audio_level(path, 0), ==, 5);
    g_assert_cmpint(audio_level(path, 1), ==, 10);
    g_assert_cmpint(audio_level(path, 2), ==, 10);
    g_assert_true(g_file_set_contents(path, "# comment\n[volume]\nmaster=-5\nmedia=99\nmuted=true\nextra=keep\n[other]\nkey=value\n", -1, NULL));
    g_assert_cmpint(audio_level(path, 0), ==, 0);
    g_assert_cmpint(audio_level(path, 1), ==, 10);
    g_assert_true(audio_save(path, 0, 7, NULL));
    g_autofree char *first = NULL;
    g_assert_true(g_file_get_contents(path, &first, NULL, NULL));
    g_assert_nonnull(strstr(first, "master=7"));
    g_assert_nonnull(strstr(first, "media=99"));
    g_assert_nonnull(strstr(first, "muted=true"));
    g_assert_null(strstr(first, "ring="));
    g_assert_true(audio_save(path, 1, -1, NULL));
    g_assert_true(audio_save(path, 2, 12, NULL));
    g_assert_true(audio_save(path, 3, 0, NULL));
    g_autofree char *data = NULL;
    g_assert_true(g_file_get_contents(path, &data, NULL, NULL));
    const char *expected[] = {"# comment", "master=7", "media=0", "ring=10", "muted=false", "extra=keep", "[other]", "key=value"};
    for (guint i = 0; i < G_N_ELEMENTS(expected); i++) g_assert_nonnull(strstr(data, expected[i]));
    g_assert_cmpint(mkfifo(fifo, 0600), ==, 0);
    int fd = open(fifo, O_RDONLY | O_NONBLOCK);
    g_assert_cmpint(fd, >=, 0);
    const char *lines[] = {"volume 7\n", "media 7\n", "ring 7\n", "mute 1\n"};
    for (int i = 0; i < 4; i++) {
        char buf[64] = {0};
        g_assert_true(audio_send(fifo, i, i == 3 ? 1 : 7));
        g_assert_cmpint(read(fd, buf, sizeof buf - 1), ==, strlen(lines[i]));
        g_assert_cmpstr(buf, ==, lines[i]);
    }
    close(fd);
    g_assert_false(audio_send(fifo, 0, 1));
    g_remove(fifo); g_remove(path); g_remove(lock); g_rmdir(dir);
}
int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/audio/settings-and-fifo", audio);
    return g_test_run();
}
