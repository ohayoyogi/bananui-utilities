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
    const char *power_keys[] = {"dim-after", "blank-after", "suspend-after-blank"};
    const char *power_values[] = {"0", "120", "300"};
    g_assert_true(ini_set_many(path, "power", power_keys, power_values, 3, &error));
    g_assert_true(ini_set(path, "display", "scale", "2.25", &error));
    g_assert_no_error(error);
    g_file_get_contents(path, &result, NULL, NULL);
    g_assert_nonnull(strstr(result, "dim-after=0"));
    g_assert_nonnull(strstr(result, "blank-after=120"));
    g_assert_nonnull(strstr(result, "suspend-after-blank=300"));
    g_assert_nonnull(strstr(result, "scale=2.25"));
    g_assert_nonnull(strstr(result, "# idle comment"));
    g_assert_nonnull(strstr(result, "# unknown key"));
    g_assert_nonnull(strstr(result, "Name[ja]=日本語"));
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
static void defaults(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("bananui-defaults-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *path = g_build_filename(dir, "wroomd", NULL);
    g_autofree char *lock = g_strconcat(path, ".lock", NULL);
    const char *original = "# untouched\r\nWROOMD_OTHER='keep $literal'\r\n"
        "# WROOMD_DEFAULT_APN=comment\r\nWROOMD_DEFAULT_APN_EXTRA=keep\r\n"
        "  export WROOMD_DEFAULT_APN='old.example'  # comment\r\n"
        "WROOMD_DEFAULT_APN=\"last.example\"\nLAST=value";
    g_assert_true(g_file_set_contents(path, original, -1, &error));
    g_assert_cmpint(g_chmod(path, 0600), ==, 0);
    g_autofree char *value = defaults_get_apn(path, &error);
    g_assert_no_error(error);
    g_assert_cmpstr(value, ==, "last.example");
    int old = open(path, O_RDONLY);
    struct stat before, after;
    g_assert_cmpint(fstat(old, &before), ==, 0);
    g_assert_true(defaults_set_apn(path, "new.example", &error));
    g_assert_no_error(error);
    g_assert_cmpint(stat(path, &after), ==, 0);
    g_assert_cmpuint(before.st_ino, !=, after.st_ino);
    g_assert_cmpint(after.st_mode & 0777, ==, 0600);
    char buf[1024] = {0};
    g_assert_cmpint(read(old, buf, sizeof buf - 1), ==, strlen(original));
    g_assert_cmpstr(buf, ==, original);
    close(old);
    g_autofree char *result = NULL;
    g_file_get_contents(path, &result, NULL, NULL);
    g_assert_cmpstr(result, ==, "# untouched\r\nWROOMD_OTHER='keep $literal'\r\n"
        "# WROOMD_DEFAULT_APN=comment\r\nWROOMD_DEFAULT_APN_EXTRA=keep\r\n"
        "  export WROOMD_DEFAULT_APN=new.example  # comment\r\n"
        "WROOMD_DEFAULT_APN=new.example\nLAST=value");
    const char *invalid[] = {"bad\nOTHER=changed", "bad apn", "$(command)", "日本語", "a;b"};
    for (guint i = 0; i < G_N_ELEMENTS(invalid); i++) {
        g_assert_false(defaults_set_apn(path, invalid[i], &error));
        g_assert_nonnull(error);
        g_clear_error(&error);
        g_autofree char *unchanged = NULL;
        g_file_get_contents(path, &unchanged, NULL, NULL);
        g_assert_cmpstr(unchanged, ==, result);
    }
    g_assert_true(defaults_set_apn(path, "", &error));
    g_clear_pointer(&value, g_free);
    value = defaults_get_apn(path, &error);
    g_assert_no_error(error);
    g_assert_cmpstr(value, ==, "");
    /* Append a missing assignment without losing the last line or its comment. */
    g_file_set_contents(path, "# comment\nOTHER=keep", -1, NULL);
    g_assert_true(defaults_set_apn(path, "test-1.example", &error));
    g_clear_pointer(&result, g_free);
    g_file_get_contents(path, &result, NULL, NULL);
    g_assert_cmpstr(result, ==, "# comment\nOTHER=keep\nWROOMD_DEFAULT_APN=test-1.example\n");
    /* Reading configuration never evaluates variable or command expansions. */
    g_file_set_contents(path, "WROOMD_DEFAULT_APN=${OTHER}\n", -1, NULL);
    g_clear_pointer(&value, g_free);
    value = defaults_get_apn(path, &error);
    g_assert_null(value);
    g_assert_nonnull(error);
    g_clear_error(&error);
    const char binary[] = "OTHER=keep\0hidden";
    g_file_set_contents(path, binary, sizeof binary - 1, NULL);
    g_assert_false(defaults_set_apn(path, "new", &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    g_remove(path);
    g_assert_true(defaults_set_apn(path, "new", &error));
    g_assert_no_error(error);
    g_remove(path);
    g_remove(lock);
    g_rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/ini/preserve-atomic-invalid-new", rewrite);
    g_test_add_func("/defaults/preserve-atomic-apn", defaults);
    return g_test_run();
}
