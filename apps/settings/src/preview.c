#include "preview.h"
#ifdef HAVE_GSOUND
#include <gsound.h>
#endif

const char *preview_sound(int row, int level, gboolean muted)
{
    if (row < 0 || row > 2 || level <= 0 || muted) return NULL;
    return row == 2 ? "message-new-instant" : "bell";
}

const char *preview_channel(int row)
{
    return row == 2 ? "ring" : "media";
}

void preview_init(AudioPreview *preview)
{
    preview->executable = g_file_read_link("/proc/self/exe", NULL);
}

void preview_cancel(AudioPreview *preview)
{
    if (preview->timer) { g_source_remove(preview->timer); preview->timer = 0; }
    if (preview->child) {
        g_subprocess_force_exit(preview->child);
        g_clear_object(&preview->child);
    }
}

#ifdef HAVE_GSOUND
static void child_done(GObject *object, GAsyncResult *result, gpointer data)
{
    AudioPreview *preview = data;
    g_subprocess_wait_finish(G_SUBPROCESS(object), result, NULL);
    if (preview->child == G_SUBPROCESS(object)) g_clear_object(&preview->child);
}

static gboolean play_preview(gpointer data)
{
    AudioPreview *preview = data;
    preview->timer = 0;
    if (!preview->executable) return G_SOURCE_REMOVE;
    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE);
    g_subprocess_launcher_setenv(launcher, "KYF31_SOUND", preview_channel(preview->row), TRUE);
    preview->child = g_subprocess_launcher_spawn(launcher, NULL, preview->executable,
        "--volume-preview", preview_sound(preview->row, 1, FALSE), NULL);
    if (preview->child) g_subprocess_wait_async(preview->child, NULL, child_done, preview);
    return G_SOURCE_REMOVE;
}
#endif

void preview_schedule(AudioPreview *preview, int row, int level, gboolean muted)
{
    preview_cancel(preview);
#ifdef HAVE_GSOUND
    if (preview_sound(row, level, muted)) {
        preview->row = row;
        preview->timer = g_timeout_add(300, play_preview, preview);
    }
#else
    (void)row; (void)level; (void)muted;
#endif
}

#ifdef HAVE_GSOUND
static void play_done(GObject *object, GAsyncResult *result, gpointer data)
{
    gsound_context_play_full_finish(GSOUND_CONTEXT(object), result, NULL);
    g_main_loop_quit(data);
}
#endif

int preview_child(const char *sound)
{
#ifdef HAVE_GSOUND
    if (g_strcmp0(sound, "bell") && g_strcmp0(sound, "message-new-instant")) return 1;
    GSoundContext *context = gsound_context_new(NULL, NULL);
    if (!context) return 1;
    if (!gsound_context_set_driver(context, "alsa", NULL)) { g_object_unref(context); return 1; }
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    gsound_context_play_full(context, NULL, play_done, loop, GSOUND_ATTR_EVENT_ID, sound, NULL);
    g_main_loop_run(loop);
    g_object_unref(context);
    return 0;
#else
    (void)sound;
    return 1;
#endif
}
