/* SPDX-License-Identifier: MIT */
#include "video-core.h"
#include <glib/gstdio.h>
#include <math.h>
#include <string.h>
#include <sys/stat.h>

static void video_file_free(gpointer data)
{
    VideoFile *file = data;
    g_free(file->path);
    g_free(file);
}

gboolean video_name_matches(const char *name)
{
    static const char *const extensions[] = {"mp4",  "m4v", "3gp", "3g2", "mkv",
                                             "webm", "avi", "mov", "mpg", "ts"};
    const char *dot = strrchr(name, '.');
    if (!dot)
        return FALSE;
    for (guint i = 0; i < G_N_ELEMENTS(extensions); i++)
        if (g_ascii_strcasecmp(dot + 1, extensions[i]) == 0)
            return TRUE;
    return FALSE;
}

static void scan_dir(GPtrArray *files, GHashTable *seen, const char *path)
{
    GStatBuf st;
    if (g_lstat(path, &st) < 0 || !S_ISDIR(st.st_mode))
        return;
    g_autofree char *identity = g_strdup_printf("%" G_GUINT64_FORMAT ":%" G_GUINT64_FORMAT,
                                                (guint64)st.st_dev, (guint64)st.st_ino);
    if (g_hash_table_contains(seen, identity))
        return;
    g_hash_table_add(seen, g_steal_pointer(&identity));
    g_autoptr(GDir) dir = g_dir_open(path, 0, NULL);
    if (!dir)
        return;
    const char *name;
    while ((name = g_dir_read_name(dir))) {
        g_autofree char *child = g_build_filename(path, name, NULL);
        if (g_lstat(child, &st) < 0)
            continue;
        if (S_ISDIR(st.st_mode))
            scan_dir(files, seen, child);
        else if (S_ISREG(st.st_mode) && video_name_matches(name)) {
            VideoFile *file = g_new0(VideoFile, 1);
            file->path = g_strdup(child);
            file->size = st.st_size;
            file->modified = st.st_mtime;
            file->duration = -1;
            g_ptr_array_add(files, file);
        }
    }
}

static gint compare_files(gconstpointer a, gconstpointer b)
{
    const VideoFile *left = *(VideoFile *const *)a, *right = *(VideoFile *const *)b;
    if (left->modified != right->modified)
        return left->modified > right->modified ? -1 : 1;
    return strcmp(left->path, right->path);
}

GPtrArray *video_scan(const char *const *roots)
{
    GPtrArray *files = g_ptr_array_new_with_free_func(video_file_free);
    g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (guint i = 0; roots[i]; i++)
        scan_dir(files, seen, roots[i]);
    g_ptr_array_sort(files, compare_files);
    return files;
}

char *video_format_time(double seconds)
{
    if (!isfinite(seconds) || seconds < 0)
        seconds = 0;
    guint64 s = (guint64)MIN(seconds, (double)G_MAXINT32);
    if (s >= 3600)
        return g_strdup_printf("%" G_GUINT64_FORMAT ":%02" G_GUINT64_FORMAT ":%02" G_GUINT64_FORMAT,
                               s / 3600, s / 60 % 60, s % 60);
    return g_strdup_printf("%" G_GUINT64_FORMAT ":%02" G_GUINT64_FORMAT, s / 60, s % 60);
}

void video_fit(double width, double height, double aspect, gboolean rotate, double *out_width,
               double *out_height)
{
    if (width <= 0 || height <= 0 || !isfinite(aspect) || aspect <= 0) {
        *out_width = *out_height = 0;
        return;
    }
    if (rotate)
        aspect = 1 / aspect;
    *out_width = MIN(width, height * aspect);
    *out_height = *out_width / aspect;
}

double video_audio_clock(double pts, int samples, int sample_rate, long delay, int output_rate)
{
    if (sample_rate <= 0 || output_rate <= 0)
        return pts;
    return pts + (double)samples / sample_rate - (double)MAX(delay, 0) / output_rate;
}

gboolean video_frame_late(double pts, double clock)
{
    return isfinite(pts) && isfinite(clock) && pts < clock - 0.1;
}
