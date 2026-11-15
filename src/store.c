/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "store.h"
#include <errno.h>
#include <stdio.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>

const char *store_dir(void)
{
    const char *dir = g_getenv("BANANUI_CONTACTS_DIR");
    return dir && *dir ? dir : "/var/lib/bananui";
}
static gboolean fail(GError **error)
{
    g_set_error_literal(error, G_FILE_ERROR, g_file_error_from_errno(errno), "保存領域を読み書きできません");
    return FALSE;
}
static gboolean invalid(GError **error)
{
    g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "保存ファイルの形式が正しくありません");
    return FALSE;
}
int store_lock(const char *name, gboolean nonblock, GError **error)
{
    if (g_mkdir_with_parents(store_dir(), 0700)) { fail(error); return -1; }
    g_autofree char *path = g_build_filename(store_dir(), name, NULL);
    int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) { fail(error); return -1; }
    if (fchmod(fd, 0600) || flock(fd, LOCK_EX | (nonblock ? LOCK_NB : 0))) {
        fail(error); close(fd); return -1;
    }
    return fd;
}
gboolean store_atomic_write(const char *path, const char *data, gsize length, GError **error)
{
    g_autofree char *dir = g_path_get_dirname(path);
    if (g_mkdir_with_parents(dir, 0700)) return fail(error);
    g_autofree char *tmp = g_strconcat(path, ".XXXXXX", NULL);
    int fd = g_mkstemp_full(tmp, O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) return fail(error);
    gboolean ok = TRUE;
    for (gsize offset = 0; offset < length;) {
        ssize_t n = write(fd, data + offset, length - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ok = FALSE; break; }
        offset += n;
    }
    if (ok && fsync(fd)) ok = FALSE;
    if (close(fd)) ok = FALSE;
    if (ok && rename(tmp, path)) ok = FALSE;
    if (ok) {
        int parent = open(dir, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
        if (parent < 0) ok = FALSE;
        else { if (fsync(parent)) ok = FALSE; close(parent); }
    }
    if (!ok) { int saved = errno; unlink(tmp); errno = saved; return fail(error); }
    return TRUE;
}
Contact *contact_new(void)
{
    Contact *c = g_new0(Contact, 1);
    c->id = g_uuid_string_random(); c->name = g_strdup(""); c->reading = g_strdup(""); c->memo = g_strdup("");
    for (int i = 0; i < 3; i++) c->number[i] = g_strdup("");
    return c;
}
Contact *contact_copy(const Contact *c)
{
    Contact *copy = contact_new();
    g_free(copy->id); copy->id = g_strdup(c->id);
    g_free(copy->name); copy->name = g_strdup(c->name);
    g_free(copy->reading); copy->reading = g_strdup(c->reading);
    g_free(copy->memo); copy->memo = g_strdup(c->memo);
    for (int i = 0; i < 3; i++) { g_free(copy->number[i]); copy->number[i] = g_strdup(c->number[i]); copy->label[i] = c->label[i]; }
    return copy;
}
void contact_free(Contact *c)
{
    g_free(c->id); g_free(c->name); g_free(c->reading); g_free(c->memo);
    for (int i = 0; i < 3; i++) g_free(c->number[i]);
    g_free(c);
}
void record_free(CallRecord *r) { g_free(r->id); g_free(r->number); g_free(r->direction); g_free(r); }
char *number_normalize(const char *number)
{
    GString *s = g_string_new("");
    for (const char *p = number; p && *p; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        if (c == '-' || c == 0x2010 || c == 0xff0d || g_unichar_isspace(c)) continue;
        g_string_append_unichar(s, c);
    }
    if (g_str_has_prefix(s->str, "+81")) { g_string_erase(s, 0, 3); g_string_prepend_c(s, '0'); }
    return g_string_free(s, FALSE);
}
char *reading_key(const char *reading)
{
    g_autofree char *n = g_utf8_normalize(reading, -1, G_NORMALIZE_NFKC);
    GString *s = g_string_new("");
    for (const char *p = n; *p; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        if (c >= 0x30a1 && c <= 0x30f6) c -= 0x60;
        g_string_append_unichar(s, g_unichar_tolower(c));
    }
    return g_string_free(s, FALSE);
}
static gint compare(gconstpointer a, gconstpointer b)
{
    const Contact *x = *(Contact *const *)a, *y = *(Contact *const *)b;
    g_autofree char *kx = reading_key(*x->reading ? x->reading : x->name);
    g_autofree char *ky = reading_key(*y->reading ? y->reading : y->name);
    int n = strcmp(kx, ky);
    return n ? n : strcmp(x->id, y->id);
}
void contacts_sort(GPtrArray *contacts) { g_ptr_array_sort(contacts, compare); }
Contact *contacts_match(GPtrArray *contacts, const char *number)
{
    g_autofree char *key = number_normalize(number);
    if (!*key) return NULL;
    for (guint i = 0; i < contacts->len; i++) {
        Contact *c = g_ptr_array_index(contacts, i);
        for (int n = 0; n < 3; n++) {
            g_autofree char *other = number_normalize(c->number[n]);
            if (g_str_equal(key, other)) return c;
        }
    }
    return NULL;
}
static GKeyFile *load_file(const char *name, GError **error)
{
    g_autofree char *path = g_build_filename(store_dir(), name, NULL);
    GKeyFile *f = g_key_file_new();
    GError *local = NULL;
    if (!g_key_file_load_from_file(f, path, G_KEY_FILE_NONE, &local)) {
        if (g_error_matches(local, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
            g_clear_error(&local); g_key_file_set_integer(f, "形式", "版", 1); return f;
        }
        g_clear_error(&local); invalid(error); g_key_file_unref(f); return NULL;
    }
    if (g_key_file_get_integer(f, "形式", "版", NULL) != 1) { invalid(error); g_key_file_unref(f); return NULL; }
    return f;
}
static char *get(GKeyFile *f, const char *group, const char *key, gboolean *ok)
{
    char *s = g_key_file_get_string(f, group, key, NULL);
    if (!s || !g_utf8_validate(s, -1, NULL)) { *ok = FALSE; g_free(s); return g_strdup(""); }
    return s;
}
GPtrArray *contacts_load(GError **error)
{
    g_autoptr(GKeyFile) f = load_file("contacts.ini", error);
    if (!f) return NULL;
    GPtrArray *list = g_ptr_array_new_with_free_func((GDestroyNotify)contact_free);
    g_auto(GStrv) groups = g_key_file_get_groups(f, NULL);
    gboolean ok = TRUE;
    for (int i = 0; groups[i]; i++) {
        const char *g = groups[i];
        if (g_str_equal(g, "形式")) continue;
        if (!g_uuid_string_is_valid(g)) { ok = FALSE; break; }
        Contact *c = g_new0(Contact, 1); c->id = g_strdup(g);
        c->name = get(f, g, "name", &ok); c->reading = get(f, g, "reading", &ok); c->memo = get(f, g, "memo", &ok);
        if (!*c->name) ok = FALSE;
        for (int n = 0; n < 3; n++) {
            char key[24]; g_snprintf(key, sizeof key, "number%d", n); c->number[n] = get(f, g, key, &ok);
            g_snprintf(key, sizeof key, "label%d", n);
            GError *e = NULL; c->label[n] = g_key_file_get_integer(f, g, key, &e);
            if (e || c->label[n] < 0 || c->label[n] > 3) ok = FALSE;
            g_clear_error(&e);
        }
        g_ptr_array_add(list, c);
    }
    if (!ok) { invalid(error); g_ptr_array_unref(list); return NULL; }
    contacts_sort(list); return list;
}
static gboolean save_file(GKeyFile *f, const char *name, GError **error)
{
    g_key_file_set_integer(f, "形式", "版", 1);
    gsize length; g_autofree char *data = g_key_file_to_data(f, &length, NULL);
    g_autofree char *path = g_build_filename(store_dir(), name, NULL);
    return store_atomic_write(path, data, length, error);
}
gboolean contacts_save(GPtrArray *contacts, GError **error)
{
    /* Refuse to overwrite an existing corrupt file, even after startup. */
    GPtrArray *existing = contacts_load(error);
    if (!existing) return FALSE;
    g_ptr_array_unref(existing);
    g_autoptr(GKeyFile) f = g_key_file_new();
    for (guint i = 0; i < contacts->len; i++) {
        Contact *c = g_ptr_array_index(contacts, i); const char *g = c->id;
        g_key_file_set_string(f, g, "name", c->name); g_key_file_set_string(f, g, "reading", c->reading); g_key_file_set_string(f, g, "memo", c->memo);
        for (int n = 0; n < 3; n++) {
            char key[24]; g_snprintf(key, sizeof key, "number%d", n); g_key_file_set_string(f, g, key, c->number[n]);
            g_snprintf(key, sizeof key, "label%d", n); g_key_file_set_integer(f, g, key, c->label[n]);
        }
    }
    return save_file(f, "contacts.ini", error);
}
static gint newest(gconstpointer a, gconstpointer b)
{
    const CallRecord *x = *(CallRecord *const *)a, *y = *(CallRecord *const *)b;
    if (x->started != y->started) return x->started > y->started ? -1 : 1;
    return strcmp(y->id, x->id);
}
GPtrArray *history_load(GError **error)
{
    g_autoptr(GKeyFile) f = load_file("call-history.ini", error);
    if (!f) return NULL;
    GPtrArray *list = g_ptr_array_new_with_free_func((GDestroyNotify)record_free);
    g_auto(GStrv) groups = g_key_file_get_groups(f, NULL);
    gboolean ok = TRUE;
    for (int i = 0; groups[i]; i++) {
        const char *g = groups[i]; if (g_str_equal(g, "形式")) continue;
        if (!g_uuid_string_is_valid(g)) { ok = FALSE; break; }
        CallRecord *r = g_new0(CallRecord, 1); r->id = g_strdup(g);
        r->number = get(f, g, "number", &ok); r->direction = get(f, g, "direction", &ok);
        GError *e = NULL; r->started = g_key_file_get_int64(f, g, "started", &e);
        if (e || r->started < 0) ok = FALSE;
        g_clear_error(&e); r->duration = g_key_file_get_int64(f, g, "duration", &e);
        if (e || r->duration < 0) ok = FALSE;
        g_clear_error(&e);
        if (!g_str_equal(r->direction, "incoming") && !g_str_equal(r->direction, "outgoing") && !g_str_equal(r->direction, "missed")) ok = FALSE;
        g_ptr_array_add(list, r);
    }
    if (!ok) { invalid(error); g_ptr_array_unref(list); return NULL; }
    g_ptr_array_sort(list, newest); return list;
}
static gboolean history_save(GPtrArray *list, GError **error)
{
    g_autoptr(GKeyFile) f = g_key_file_new();
    for (guint i = 0; i < list->len; i++) {
        CallRecord *r = g_ptr_array_index(list, i); const char *g = r->id;
        g_key_file_set_string(f, g, "number", r->number); g_key_file_set_string(f, g, "direction", r->direction);
        g_key_file_set_int64(f, g, "started", r->started); g_key_file_set_int64(f, g, "duration", r->duration);
    }
    return save_file(f, "call-history.ini", error);
}
static gboolean history_change(CallRecord *record, const char *id, GError **error)
{
    int fd = store_lock("call-history.lock", FALSE, error); if (fd < 0) return FALSE;
    GPtrArray *list = history_load(error);
    gboolean ok = list != NULL;
    if (list) {
        gboolean added = FALSE;
        if (record) {
            gboolean exists = FALSE;
            for (guint i = 0; i < list->len; i++) if (g_str_equal(((CallRecord *)g_ptr_array_index(list, i))->id, record->id)) exists = TRUE;
            if (!exists) { g_ptr_array_add(list, record); added = TRUE; }
        } else {
            for (guint i = list->len; i > 0; i--) {
                CallRecord *r = g_ptr_array_index(list, i - 1);
                if (!id || g_str_equal(id, r->id)) g_ptr_array_remove_index(list, i - 1);
            }
        }
        ok = history_save(list, error);
        if (added) g_ptr_array_steal_index(list, list->len - 1);
        g_ptr_array_unref(list);
    }
    close(fd); return ok;
}
gboolean history_append(CallRecord *record, GError **error) { return history_change(record, NULL, error); }
gboolean history_delete(const char *id, GError **error) { return history_change(NULL, id, error); }
