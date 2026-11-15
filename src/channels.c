#include "channels.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

void channel_free(Channel *channel)
{
    if (!channel) return;
    g_free(channel->name);
    g_free(channel);
}

static Channel *channel_new(int number, int rssi, const char *name)
{
    Channel *channel = g_new0(Channel, 1);
    channel->number = number;
    channel->rssi = rssi;
    channel->name = g_utf8_make_valid(name && *name ? name : "", -1);
    return channel;
}

Channel *channel_parse_scan_line(const char *line)
{
    g_auto(GStrv) parts = g_strsplit(line, " ", 5);
    if (g_strv_length(parts) < 4 || !g_str_equal(parts[2], "lock")) return NULL;
    char *end;
    long number = strtol(parts[0], &end, 10);
    if (*end || number < 13 || number > 62) return NULL;
    long rssi = strtol(parts[3], &end, 10);
    if (*end) return NULL;
    g_autofree char *name = g_strstrip(g_strdup(parts[4] ? parts[4] : ""));
    return channel_new((int)number, (int)rssi, name);
}

GPtrArray *channels_load(const char *path)
{
    GPtrArray *channels = g_ptr_array_new_with_free_func((GDestroyNotify)channel_free);
    g_autofree char *text = NULL;
    if (!g_file_get_contents(path, &text, NULL, NULL)) return channels;
    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        g_auto(GStrv) f = g_strsplit(lines[i], "\t", 3);
        if (g_strv_length(f) < 2) continue;
        int number = atoi(f[0]);
        if (number < 13 || number > 62 || channels_find(channels, number) >= 0) continue;
        g_ptr_array_add(channels, channel_new(number, atoi(f[1]), f[2]));
    }
    return channels;
}

gboolean channels_save(const char *path, GPtrArray *channels, GError **error)
{
    g_autoptr(GString) text = g_string_new(NULL);
    for (guint i = 0; i < channels->len; i++) {
        Channel *c = g_ptr_array_index(channels, i);
        /* A tab or newline in a name would break the format. */
        g_autofree char *name = g_strdelimit(g_strdup(c->name), "\t\n\r", ' ');
        g_string_append_printf(text, "%d\t%d\t%s\n", c->number, c->rssi, name);
    }
    g_autofree char *dir = g_path_get_dirname(path);
    if (g_mkdir_with_parents(dir, 0755) < 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "%s: %s", dir, g_strerror(errno));
        return FALSE;
    }
    return g_file_set_contents(path, text->str, text->len, error);
}

int channels_find(GPtrArray *channels, int number)
{
    for (guint i = 0; i < channels->len; i++)
        if (((Channel *)g_ptr_array_index(channels, i))->number == number) return (int)i;
    return -1;
}
