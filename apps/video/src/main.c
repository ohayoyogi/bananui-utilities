/* SPDX-License-Identifier: MIT */
#include "app.h"
#include <bananui/systemsoftkeys.h>
#include <glib-unix.h>
#include <libavutil/log.h>
#include <signal.h>
#include <math.h>
struct VideoApp app;
static gboolean quit(gpointer data)
{
    g_main_loop_quit(app.loop);
    return G_SOURCE_REMOVE;
}
static int focusout(void *param, void *data)
{
    g_mutex_lock(&app.lock);
    if (app.player)
        app.paused = TRUE;
    g_mutex_unlock(&app.lock);
    awake(FALSE);
    bRequestFrame(app.wnd);
    return 0;
}
static int keydown(void *param, void *data)
{
    bKeyEvent *e = param;
    xkb_keysym_t k = e->sym;
    gboolean back = k == BANANUI_KEY_Back || k == XKB_KEY_Escape;
    gboolean left = k == BANANUI_KEY_SoftLeft || k == XKB_KEY_F1,
             right = k == BANANUI_KEY_SoftRight || k == XKB_KEY_F2;
    if (!app.player) {
        if (back)
            quit(NULL);
        else if (k == XKB_KEY_Up)
            app.selected = MAX(0, app.selected - 1);
        else if (k == XKB_KEY_Down)
            app.selected = MIN((int)app.files->len - 1, app.selected + 1);
        else if (k == XKB_KEY_Return && app.files->len)
            play(((VideoFile *)g_ptr_array_index(app.files, app.selected))->path);
    } else if (back || left) {
        stop_player();
        if (app.direct)
            quit(NULL);
        else
            app.player = FALSE;
        app.menu = app.info = FALSE;
    } else if (right) {
        app.menu = !app.menu;
        app.info = FALSE;
    } else if (app.menu) {
        if (k == XKB_KEY_Up || k == XKB_KEY_Down)
            app.info = !app.info;
        else if (k == XKB_KEY_Return) {
            if (!app.info) {
                g_mutex_lock(&app.lock);
                app.rotate = !app.rotate;
                g_mutex_unlock(&app.lock);
                app.menu = FALSE;
            }
        }
    } else {
        g_mutex_lock(&app.lock);
        if (k == XKB_KEY_Return) {
            if (app.ended) {
                /* At the end, play starts again from the beginning. */
                app.seek = 0;
                app.paused = FALSE;
                app.ended = FALSE;
            } else
                app.paused = !app.paused;
            g_cond_signal(&app.cond);
            awake(!app.paused);
        } else if ((k == XKB_KEY_asterisk || k == BANANUI_KEY_Star))
            app.rotate = !app.rotate;
        else if (k == XKB_KEY_Up)
            app.volume = MIN(150, app.volume + 10);
        else if (k == XKB_KEY_Down)
            app.volume = MAX(0, app.volume - 10);
        else if (k == XKB_KEY_Left || k == XKB_KEY_Right || k == XKB_KEY_1 || k == XKB_KEY_3 ||
                 k == XKB_KEY_0) {
            double delta = k == XKB_KEY_Left    ? -10
                           : k == XKB_KEY_Right ? 10
                           : k == XKB_KEY_1     ? -60
                                                : 60;
            app.seek = k == XKB_KEY_0 ? 0
                                      : CLAMP((app.seek >= 0 ? app.seek : app.position) + delta, 0,
                                              app.duration > 0 ? app.duration : G_MAXDOUBLE);
            if (app.ended) {
                /* Seeking back from the end resumes playback. */
                app.ended = FALSE;
                app.paused = FALSE;
                awake(TRUE);
            }
            g_cond_signal(&app.cond);
        }
        g_mutex_unlock(&app.lock);
    }
    app.overlay = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
    if (app.player)
        schedule_overlay();
    else if (app.overlay_timer) {
        g_source_remove(app.overlay_timer);
        app.overlay_timer = 0;
    }
    bRequestFrame(app.wnd);
    return 0;
}
static int render(void *param, void *data)
{
    bWindow *w = app.wnd;
    cairo_t *cr = w->renderer;
    bSetSystemSoftkeys(w, app.player ? "一覧" : "", app.player ? "メニュー" : "", "", "");
    if (!app.player) {
        double bottom = ui_background(w, "動画", "");
        if (!app.files->len) {
            cairo_set_source_rgb(cr, 1, 1, 1);
            ui_text(cr, "動画がありません", 12, 60, w->width - 24, 15);
        } else {
            g_autoptr(GPtrArray) rows = g_ptr_array_new_with_free_func(g_free);
            for (guint i = 0; i < app.files->len; i++) {
                VideoFile *f = g_ptr_array_index(app.files, i);
                g_autofree char *base = g_path_get_basename(f->path),
                                *size = g_format_size(f->size);
                g_mutex_lock(&app.lock);
                double duration = f->duration;
                g_mutex_unlock(&app.lock);
                g_autofree char *time =
                    duration < 0 ? g_strdup("確認中") : video_format_time(duration);
                g_ptr_array_add(rows, g_strdup_printf("%s\n%s　%s", base, time, size));
            }
            ui_list(w, rows, app.selected, 48, bottom);
        }
        return 1;
    }
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_paint(cr);
    g_mutex_lock(&app.lock);
    double sx, sy;
    cairo_surface_get_device_scale(cairo_get_target(cr), &sx, &sy);
    app.pixel_width = MAX(1, (int)round(w->width * sx));
    app.pixel_height = MAX(1, (int)round(w->height * sy));
    if (app.frame) {
        int fw = cairo_image_surface_get_width(app.frame),
            fh = cairo_image_surface_get_height(app.frame);
        cairo_save(cr);
        cairo_scale(cr, 1 / sx, 1 / sy);
        int x = (app.pixel_width - (app.rotate ? fh : fw)) / 2,
            y = (app.pixel_height - (app.rotate ? fw : fh)) / 2;
        if (app.rotate) {
            cairo_translate(cr, x + fh, y);
            cairo_rotate(cr, G_PI / 2);
        } else
            cairo_translate(cr, x, y);
        cairo_set_source_surface(cr, app.frame, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_NEAREST);
        cairo_paint(cr);
        cairo_restore(cr);
    }
    if (app.error && (!app.warning_until || g_get_monotonic_time() < app.warning_until)) {
        cairo_set_source_rgb(cr, 1, 1, 1);
        ui_text(cr, app.error, 12, w->height / 2, w->width - 24, 14);
    }
    if (app.paused || g_get_monotonic_time() < app.overlay || app.menu) {
        cairo_set_source_rgba(cr, .02, .06, .1, .85);
        cairo_rectangle(cr, 0, 0, w->width, 45);
        cairo_rectangle(cr, 0, w->height - 100, w->width, 100);
        cairo_fill(cr);
        cairo_set_source_rgb(cr, 1, 1, 1);
        g_autofree char *name = g_path_get_basename(app.path),
                        *pos = video_format_time(app.position),
                        *dur = video_format_time(app.duration),
                        *line = g_strdup_printf("%s  %s / %s  音量 %d%%",
                                                app.paused ? "Ⅱ 一時停止" : "▶ 再生", pos, dur,
                                                app.volume);
        ui_line(cr, name, 10, 10, w->width - 20, 15);
        ui_line(cr, line, 10, w->height - 90, w->width - 20, 12);
        cairo_rectangle(
            cr, 10, w->height - 65,
            (w->width - 20) * (app.duration > 0 ? CLAMP(app.position / app.duration, 0, 1) : 0), 5);
        cairo_fill(cr);
        if (app.menu) {
            g_autofree char *s =
                g_strdup_printf("%s\n%s\n破棄: %d", app.info ? "情報" : "回転：決定",
                                app.details ? app.details : "", app.dropped);
            ui_text(cr, s, 10, 50, w->width - 20, 13);
        }
    }
    g_mutex_unlock(&app.lock);
    cairo_set_source_rgba(cr, .02, .06, .1, .85);
    cairo_rectangle(cr, 0, w->height - 24, w->width, 24);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 1, 1, 1);
    ui_line(cr, "一覧", 10, w->height - 21, w->width / 2 - 20, 12);
    ui_line(cr, "メニュー", w->width / 2, w->height - 21, w->width / 2 - 10, 12);
    return 1;
}
static gboolean overlay_expired(gpointer data)
{
    app.overlay_timer = 0;
    bRequestFrame(app.wnd);
    g_mutex_lock(&app.lock);
    gint64 deadline = MAX(app.overlay, app.warning_until);
    g_mutex_unlock(&app.lock);
    gint64 remaining = deadline - g_get_monotonic_time();
    if (app.player && remaining > 0)
        app.overlay_timer = g_timeout_add((guint)(remaining / 1000 + 1), overlay_expired, NULL);
    return G_SOURCE_REMOVE;
}
void schedule_overlay(void)
{
    if (app.overlay_timer)
        g_source_remove(app.overlay_timer);
    app.overlay_timer = g_timeout_add(3100, overlay_expired, NULL);
}
static gboolean redraw_idle(gpointer data)
{
    g_atomic_int_set(&app.redraw_pending, 0);
    g_mutex_lock(&app.lock);
    gboolean paused = app.paused;
    gboolean warning = app.warning_until > g_get_monotonic_time();
    g_mutex_unlock(&app.lock);
    if (paused)
        awake(FALSE);
    if (app.player && warning && !app.overlay_timer)
        schedule_overlay();
    bRequestFrame(app.wnd);
    return G_SOURCE_REMOVE;
}
void request_redraw(void)
{
    if (g_atomic_int_compare_and_exchange(&app.redraw_pending, 0, 1))
        g_idle_add(redraw_idle, NULL);
}
static int close_requested(void *param, void *data)
{
    quit(NULL);
    return 0;
}
int main(int argc, char **argv)
{
    av_log_set_level(AV_LOG_FATAL);
    g_mutex_init(&app.lock);
    g_cond_init(&app.cond);
    app.volume = 100;
    app.awake = g_build_filename(g_get_user_runtime_dir(), "keep-awake", "bananui-video", NULL);
    g_autofree char *videos = g_build_filename(g_get_home_dir(), "Videos", NULL),
                    *storage =
                        g_build_filename(g_get_user_data_dir(), "bananui-utils", "files", NULL);
    const char *roots[] = {videos, storage, "/root/Pictures", NULL};
    app.files = video_scan(roots);
    app.direct = argc > 1;
    app.loop = g_main_loop_new(NULL, FALSE);
    app.wnd = bCreateFullscreenWindow("動画", "org.bananui.Video");
    if (!app.wnd)
        return 1;
    bRegisterEventHandler(&app.wnd->keydown, keydown, NULL);
    bRegisterEventHandler(&app.wnd->redraw, render, NULL);
    bRegisterEventHandler(&app.wnd->focusout, focusout, NULL);
    g_unix_signal_add(SIGTERM, quit, NULL);
    g_unix_signal_add(SIGINT, quit, NULL);
    if (app.direct)
        play(argv[1]);
    else
        app.probe = g_thread_new("video-probe", probe_library, NULL);
    if (app.direct)
        schedule_overlay();
    bRegisterEventHandler(&app.wnd->closereq, close_requested, NULL);
    bRequestFrame(app.wnd);
    g_main_loop_run(app.loop);
    app.player = FALSE;
    stop_player();
    if (app.probe)
        g_thread_join(app.probe);
    while (g_atomic_int_get(&app.redraw_pending))
        g_main_context_iteration(NULL, FALSE);
    if (app.overlay_timer)
        g_source_remove(app.overlay_timer);
    bDestroyWindow(app.wnd);
    g_ptr_array_unref(app.files);
    g_main_loop_unref(app.loop);
    g_free(app.awake);
    g_free(app.details);
    g_cond_clear(&app.cond);
    g_mutex_clear(&app.lock);
    return 0;
}
