/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/store.h"
#include <glib/gstdio.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
static char *dir;
static void clean(void)
{
    GDir *d = g_dir_open(dir, 0, NULL); const char *n;
    while ((n = g_dir_read_name(d))) { g_autofree char *p = g_build_filename(dir, n, NULL); g_remove(p); }
    g_dir_close(d);
}
static Contact *sample(const char *name, const char *reading)
{
    Contact *c = contact_new(); g_free(c->name); c->name = g_strdup(name); g_free(c->reading); c->reading = g_strdup(reading); return c;
}
static void roundtrip(void)
{
    clean(); GError *e = NULL;
    GPtrArray *list = g_ptr_array_new_with_free_func((GDestroyNotify)contact_free);
    Contact *c = sample("試験用", "しけんよう");
    g_free(c->memo); c->memo = g_strdup("一行目\n二行目\\;=");
    for (int i = 0; i < 3; i++) { g_free(c->number[i]); c->number[i] = g_strdup("090-0000-0001"); c->label[i] = i; }
    g_ptr_array_add(list, c); g_assert_true(contacts_save(list, &e)); g_assert_no_error(e);
    GPtrArray *loaded = contacts_load(&e); g_assert_no_error(e); g_assert_cmpuint(loaded->len, ==, 1);
    Contact *r = g_ptr_array_index(loaded, 0);
    g_assert_cmpstr(r->id, ==, c->id); g_assert_cmpstr(r->name, ==, c->name); g_assert_cmpstr(r->reading, ==, c->reading); g_assert_cmpstr(r->memo, ==, c->memo);
    for (int i = 0; i < 3; i++) { g_assert_cmpstr(r->number[i], ==, c->number[i]); g_assert_cmpint(r->label[i], ==, i); }
    g_ptr_array_unref(list); g_ptr_array_unref(loaded);
}
static void atomic(void)
{
    clean(); GError *e = NULL; g_autofree char *path = g_build_filename(dir, "atomic", NULL);
    g_assert_true(store_atomic_write(path, "old", 3, &e));
    int old = open(path, O_RDONLY); struct stat before, after; g_assert_cmpint(fstat(old, &before), ==, 0);
    g_assert_true(store_atomic_write(path, "new", 3, &e)); g_assert_no_error(e);
    g_assert_cmpint(stat(path, &after), ==, 0); g_assert_cmpuint(after.st_mode & 0777, ==, 0600); g_assert_cmpuint(before.st_ino, !=, after.st_ino);
    char data[4] = {0}; g_assert_cmpint(read(old, data, 3), ==, 3); g_assert_cmpstr(data, ==, "old"); close(old);
    g_autofree char *fresh = NULL; g_file_get_contents(path, &fresh, NULL, NULL); g_assert_cmpstr(fresh, ==, "new");
    /* A failed rename must leave no temporary file and preserve the destination. */
    g_autofree char *target = g_build_filename(dir, "directory", NULL); g_mkdir(target, 0700);
    g_assert_false(store_atomic_write(target, "data", 4, &e)); g_clear_error(&e);
    GDir *d = g_dir_open(dir, 0, NULL); const char *name; int count = 0;
    while ((name = g_dir_read_name(d))) { g_assert_false(g_str_has_prefix(name, "directory.")); count++; }
    g_dir_close(d); g_assert_cmpint(count, ==, 2); g_rmdir(target);
}
static void corrupt(void)
{
    clean(); GError *e = NULL;
    g_autofree char *path = g_build_filename(dir, "contacts.ini", NULL);
    GPtrArray *empty = contacts_load(&e); g_assert_no_error(e); g_assert_cmpuint(empty->len, ==, 0); g_ptr_array_unref(empty);
    const char *bad[] = {"broken", "[形式]\n版=2\n", "[形式]\n版=1\n[invalid]\nname=試験用\n", "[形式]\n版=1\n[00000000-0000-4000-8000-000000000001]\nname=試験用\n"};
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_file_set_contents(path, bad[i], -1, NULL); g_assert_null(contacts_load(&e)); g_assert_nonnull(e); g_clear_error(&e);
        GPtrArray *replacement = g_ptr_array_new();
        g_assert_false(contacts_save(replacement, &e)); g_clear_error(&e); g_ptr_array_unref(replacement);
        g_autofree char *same = NULL; g_file_get_contents(path, &same, NULL, NULL); g_assert_cmpstr(same, ==, bad[i]);
    }
    g_autofree char *history = g_build_filename(dir, "call-history.ini", NULL); g_file_set_contents(history, "bad", -1, NULL);
    CallRecord r = {.id = "00000000-0000-4000-8000-000000000001", .number = "03-0000-0002", .direction = "missed", .started = 1};
    g_assert_false(history_append(&r, &e)); g_clear_error(&e); g_assert_false(history_delete(NULL, &e)); g_clear_error(&e);
    g_autofree char *same = NULL; g_file_get_contents(history, &same, NULL, NULL); g_assert_cmpstr(same, ==, "bad");
}
static void sorting(void)
{
    clean(); GPtrArray *list = g_ptr_array_new_with_free_func((GDestroyNotify)contact_free);
    g_ptr_array_add(list, sample("試験う", "ウ")); g_ptr_array_add(list, sample("試験あ", "ｱ")); g_ptr_array_add(list, sample("試験い", "い"));
    contacts_sort(list); g_assert_cmpstr(((Contact *)g_ptr_array_index(list, 0))->name, ==, "試験あ"); g_assert_cmpstr(((Contact *)g_ptr_array_index(list, 1))->name, ==, "試験い");
    g_autofree char *a = reading_key("ガ"), *b = reading_key("が"); g_assert_cmpstr(a, ==, b);
    g_ptr_array_unref(list);
}
static void matching(void)
{
    clean(); GPtrArray *list = g_ptr_array_new_with_free_func((GDestroyNotify)contact_free); Contact *c = sample("試験", "しけん");
    g_free(c->number[2]); c->number[2] = g_strdup("090-0000-0001"); g_ptr_array_add(list, c);
    g_assert_true(contacts_match(list, "+81 90 0000 0001") == c); g_assert_true(contacts_match(list, "090 0000-0001") == c);
    g_assert_null(contacts_match(list, "")); g_assert_null(contacts_match(list, "090-0000-0002"));
    g_ptr_array_unref(list);
}
static void history(void)
{
    clean(); GError *e = NULL;
    CallRecord a = {.id = "00000000-0000-4000-8000-000000000001", .number = "090-0000-0001", .direction = "outgoing", .started = 2, .duration = 3};
    CallRecord b = {.id = "00000000-0000-4000-8000-000000000002", .number = "03-0000-0002", .direction = "missed", .started = 5};
    g_assert_true(history_append(&a, &e)); g_assert_true(history_append(&b, &e)); g_assert_true(history_append(&a, &e)); g_assert_no_error(e);
    GPtrArray *list = history_load(&e); g_assert_no_error(e); g_assert_cmpuint(list->len, ==, 2);
    g_assert_cmpstr(((CallRecord *)g_ptr_array_index(list, 0))->id, ==, b.id); g_assert_cmpint(((CallRecord *)g_ptr_array_index(list, 1))->duration, ==, 3); g_ptr_array_unref(list);
    g_assert_true(history_delete(b.id, &e)); list = history_load(&e); g_assert_cmpuint(list->len, ==, 1); g_ptr_array_unref(list);
    g_assert_true(history_delete(NULL, &e)); list = history_load(&e); g_assert_cmpuint(list->len, ==, 0); g_ptr_array_unref(list);
}
static void concurrent(void)
{
    clean(); pid_t children[4];
    for (int i = 0; i < 4; i++) {
        /* Generate before fork: GLib random state is inherited by children. */
        g_autofree char *id = g_uuid_string_random();
        children[i] = fork(); g_assert_cmpint(children[i], >=, 0);
        if (!children[i]) {
            CallRecord r = {.id = id, .number = "090-0000-0001", .direction = "incoming", .started = i};
            _exit(history_append(&r, NULL) ? 0 : 1);
        }
    }
    for (int i = 0; i < 4; i++) { int s; waitpid(children[i], &s, 0); g_assert_true(WIFEXITED(s)); g_assert_cmpint(WEXITSTATUS(s), ==, 0); }
    GPtrArray *list = history_load(NULL); g_assert_nonnull(list); g_assert_cmpuint(list->len, ==, 4); g_ptr_array_unref(list);
}
int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL); dir = g_dir_make_tmp("contacts-tests-XXXXXX", NULL); g_setenv("BANANUI_CONTACTS_DIR", dir, TRUE);
    g_test_add_func("/storage/roundtrip", roundtrip); g_test_add_func("/storage/atomic", atomic); g_test_add_func("/storage/corrupt", corrupt);
    g_test_add_func("/storage/sorting", sorting); g_test_add_func("/storage/matching", matching); g_test_add_func("/storage/history", history); g_test_add_func("/storage/concurrent", concurrent);
    int result = g_test_run(); clean(); g_rmdir(dir); g_free(dir); return result;
}
