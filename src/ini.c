#include "ini.h"
#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>

/* Lock the stable companion file: locking the replaced inode is insufficient. */
gboolean ini_set_many(const char *path, const char *group, const char *const *keys, const char *const *values, gsize count, GError **error)
{
    g_autofree char *dir = g_path_get_dirname(path);
    g_autofree char *lock = g_strconcat(path, ".lock", NULL);
    if (g_mkdir_with_parents(dir, 0755) < 0) goto fail;
    int fd = open(lock, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) goto fail;
    if (flock(fd, LOCK_EX) < 0) { close(fd); goto fail; }
    GKeyFile *file = g_key_file_new();
    GError *local = NULL;
    gboolean ok = g_key_file_load_from_file(file, path,
        G_KEY_FILE_KEEP_COMMENTS | G_KEY_FILE_KEEP_TRANSLATIONS, &local);
    if (!ok && !g_error_matches(local, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
        g_propagate_error(error, local);
    } else {
        g_clear_error(&local);
        for (gsize i = 0; i < count; i++) g_key_file_set_string(file, group, keys[i], values[i]);
        gsize len;
        g_autofree char *data = g_key_file_to_data(file, &len, error);
        struct stat st;
        int mode = stat(path, &st) == 0 ? (st.st_mode & 0777) : 0644;
        ok = data && g_file_set_contents_full(path, data, len,
            G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE, mode, error);
    }
    g_key_file_unref(file);
    flock(fd, LOCK_UN);
    close(fd);
    return ok;
fail:
    g_set_error_literal(error, G_FILE_ERROR, g_file_error_from_errno(errno), "設定ファイルを保存できません");
    return FALSE;
}

gboolean ini_set(const char *path, const char *group, const char *key, const char *value, GError **error)
{
    return ini_set_many(path, group, &key, &value, 1, error);
}

static gboolean valid_apn(const char *value)
{
    if (strlen(value) > 100) return FALSE;
    for (const char *p = value; *p; p++)
        if (!g_ascii_isalnum(*p) && *p != '.' && *p != '-') return FALSE;
    return TRUE;
}

/* Return the value boundaries, leaving indentation, export, comments and EOLs
 * outside them. Unrelated lines are opaque and are never reserialized. */
static gboolean apn_assignment(const char *line, gsize *start, gsize *end)
{
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (g_str_has_prefix(p, "export") && (p[6] == ' ' || p[6] == '\t')) {
        p += 6;
        while (*p == ' ' || *p == '\t') p++;
    }
    const char *key = "WROOMD_DEFAULT_APN";
    if (!g_str_has_prefix(p, key)) return FALSE;
    p += strlen(key);
    while (*p == ' ' || *p == '\t') p++;
    if (*p++ != '=') return FALSE;
    const char *after_equal = p;
    while (*p == ' ' || *p == '\t') p++;
    if (p > after_equal && *p == '#') {
        *start = *end = after_equal - line;
        return TRUE;
    }
    *start = p - line;
    char quote = 0;
    while (*p && *p != '\r') {
        if (!quote && (*p == ' ' || *p == '\t')) break;
        if (*p == '\'' || *p == '"') {
            if (!quote) quote = *p;
            else if (*p == quote) quote = 0;
        }
        p++;
    }
    *end = p - line;
    return TRUE;
}

static char *read_defaults(const char *path, GError **error)
{
    char *data = NULL;
    gsize length;
    GError *local = NULL;
    if (!g_file_get_contents(path, &data, &length, &local)) {
        if (g_error_matches(local, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
            g_clear_error(&local);
            return g_strdup("");
        }
        g_propagate_error(error, local);
        return NULL;
    }
    if (memchr(data, '\0', length)) {
        g_free(data);
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "設定ファイルを読み取れません");
        return NULL;
    }
    return data;
}

char *defaults_get_apn(const char *path, GError **error)
{
    g_autofree char *data = read_defaults(path, error);
    if (!data) return NULL;
    g_auto(GStrv) lines = g_strsplit(data, "\n", -1);
    char *value = g_strdup("");
    for (guint i = 0; lines[i]; i++) {
        gsize start, end;
        if (!apn_assignment(lines[i], &start, &end)) continue;
        g_free(value);
        value = g_strndup(lines[i] + start, end - start);
        gsize len = strlen(value);
        if (len >= 2 && (value[0] == '\'' || value[0] == '"') && value[len - 1] == value[0]) {
            memmove(value, value + 1, len - 2);
            value[len - 2] = '\0';
        }
        if (!valid_apn(value)) {
            g_free(value);
            g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "APN の設定形式を読み取れません");
            return NULL;
        }
    }
    return value;
}

gboolean defaults_set_apn(const char *path, const char *value, GError **error)
{
    g_autofree char *data = NULL;
    if (!valid_apn(value)) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "APN は半角英数字・点・ハイフンの100文字以内です");
        return FALSE;
    }
    g_autofree char *dir = g_path_get_dirname(path);
    g_autofree char *lock = g_strconcat(path, ".lock", NULL);
    if (g_mkdir_with_parents(dir, 0755) < 0) goto fail;
    int fd = open(lock, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) goto fail;
    if (flock(fd, LOCK_EX) < 0) { close(fd); goto fail; }
    data = read_defaults(path, error);
    gboolean ok = FALSE;
    if (data) {
        g_auto(GStrv) lines = g_strsplit(data, "\n", -1);
        GString *result = g_string_new(NULL);
        gboolean found = FALSE;
        for (guint i = 0; lines[i]; i++) {
            gsize start, end;
            if (apn_assignment(lines[i], &start, &end)) {
                g_string_append_len(result, lines[i], start);
                g_string_append(result, value);
                g_string_append(result, lines[i] + end);
                found = TRUE;
            } else g_string_append(result, lines[i]);
            if (lines[i + 1]) g_string_append_c(result, '\n');
        }
        if (!found) {
            if (result->len && result->str[result->len - 1] != '\n') g_string_append_c(result, '\n');
            g_string_append_printf(result, "WROOMD_DEFAULT_APN=%s\n", value);
        }
        struct stat st;
        int mode = stat(path, &st) == 0 ? (st.st_mode & 0777) : 0644;
        ok = g_file_set_contents_full(path, result->str, result->len,
            G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE, mode, error);
        g_string_free(result, TRUE);
    }
    flock(fd, LOCK_UN);
    close(fd);
    return ok;
fail:
    g_set_error_literal(error, G_FILE_ERROR, g_file_error_from_errno(errno), "設定ファイルを保存できません");
    return FALSE;
}
