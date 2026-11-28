#include "audio.h"
#include "ini.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>

static const char *const keys[] = {"master", "media", "ring", "muted"};
static const char *const commands[] = {"volume", "media", "ring", "mute"};

int audio_level(const char *path, int index)
{
    GKeyFile *file = g_key_file_new();
    g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, NULL);
    GError *error = NULL;
    int value = g_key_file_get_integer(file, "volume", keys[index], &error);
    if (error) { value = index == 0 ? 5 : 10; g_error_free(error); }
    g_key_file_unref(file);
    return CLAMP(value, 0, 10);
}

gboolean audio_save(const char *path, int index, int value, GError **error)
{
    g_autofree char *text = index == 3 ? g_strdup(value ? "true" : "false") :
        g_strdup_printf("%d", CLAMP(value, 0, 10));
    return ini_set(path, "volume", keys[index], text, error);
}

gboolean audio_send(const char *path, int index, int value)
{
    int fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return FALSE;
    g_autofree char *line = g_strdup_printf("%s %d\n", commands[index], index == 3 ? !!value : CLAMP(value, 0, 10));
    struct stat st;
    gboolean ok = fstat(fd, &st) == 0 && S_ISFIFO(st.st_mode) && write(fd, line, strlen(line)) == (ssize_t)strlen(line);
    close(fd);
    return ok;
}
