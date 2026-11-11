#include "ini.h"
#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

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
