#include "../src/ini.h"
#include <glib/gstdio.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

static void rewrite(void)
{
    GError *error = NULL;
    char *dir = g_dir_make_tmp("bananui-ini-XXXXXX", &error);
    g_assert_no_error(error);
    char *path = g_build_filename(dir, "shell.ini", NULL);
    const char *original = "# preserved comment\n[unknown]\n# unknown key\nextra=keep\nName[ja]=日本語\n\n[power]\n# idle comment\ndim-after=15\n";
    g_assert_true(g_file_set_contents(path, original, -1, &error));
    g_chmod(path, 0600);
    int old = open(path, O_RDONLY);
    struct stat before, after;
    fstat(old, &before);
    g_assert_true(ini_set(path, "power", "dim-after", "60", &error));
    g_assert_no_error(error);
    stat(path, &after);
    g_assert_cmpuint(before.st_ino, !=, after.st_ino);
    g_assert_cmpint(after.st_mode & 0777, ==, 0600);
    char buf[1024] = {0};
    g_assert_cmpint(read(old, buf, sizeof buf - 1), ==, strlen(original));
    g_assert_cmpstr(buf, ==, original);
    close(old);
    char *result;
    g_file_get_contents(path, &result, NULL, NULL);
    g_assert_nonnull(strstr(result, "# preserved comment"));
    g_assert_nonnull(strstr(result, "# unknown key"));
    g_assert_nonnull(strstr(result, "# idle comment"));
    g_assert_nonnull(strstr(result, "extra=keep"));
    g_assert_nonnull(strstr(result, "Name[ja]=日本語"));
    g_assert_nonnull(strstr(result, "dim-after=60"));
    g_free(result);
    g_assert_true(ini_set(path, "shortcuts", "side", "home", &error));
    g_assert_no_error(error);
    /* Invalid existing files must never be silently replaced. */
    g_file_set_contents(path, "[broken", -1, NULL);
    g_assert_false(ini_set(path, "power", "dim-after", "0", &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    g_file_get_contents(path, &result, NULL, NULL);
    g_assert_cmpstr(result, ==, "[broken");
    g_free(result);
    g_remove(path);
    const char *keys[] = {"master", "muted"}, *values[] = {"5", "false"};
    g_assert_true(ini_set_many(path, "volume", keys, values, 2, &error));
    g_file_get_contents(path, &result, NULL, NULL);
    g_assert_nonnull(strstr(result, "master=5"));
    g_assert_nonnull(strstr(result, "muted=false"));
    g_free(result);
    g_assert_no_error(error);
    g_remove(path);
    char *lock = g_strconcat(path, ".lock", NULL);
    g_remove(lock);
    g_rmdir(dir);
    g_free(lock); g_free(path); g_free(dir);
}
int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/ini/preserve-atomic-invalid-new", rewrite);
    return g_test_run();
}
