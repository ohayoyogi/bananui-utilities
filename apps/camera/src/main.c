#include "ui.h"
#include <bananui/systemsoftkeys.h>
#include "ppm.h"
#include <glib-unix.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>

static struct {
    bWindow *wnd;
    GMainLoop *loop;
    char *request, *preview, *status_path, *id, *message, *detail, *bridge, *carry;
    cairo_surface_t *frame, *thumbnail;
    GPtrArray *photos;
    gboolean gallery, stopping;
    int selected;
    gint64 started, shooting;
    struct stat stamp, status_stamp;
    off_t offset;
} app;
static const char *env_path(const char *name, const char *fallback)
{
    const char *value = g_getenv(name); return value && *value ? value : fallback;
}
static gboolean request(const char *format, ...)
{
    va_list args; va_start(args, format);
    g_autofree char *command = g_strdup_vprintf(format, args); va_end(args);
    int fd = open(app.request, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return FALSE;
    struct stat st;
    gboolean ok = fstat(fd, &st) == 0 && S_ISFIFO(st.st_mode) &&
        write(fd, command, strlen(command)) == (ssize_t)strlen(command);
    close(fd); return ok;
}
static void message(const char *value, const char *detail)
{
    g_free(app.message); app.message = g_strdup(value);
    g_free(app.detail); app.detail = g_utf8_make_valid(detail ? detail : "", -1);
    bRequestFrame(app.wnd);
}
static void shutdown_preview(void)
{
    if (!app.stopping) { app.stopping = TRUE; request("preview-stop\n"); }
}
static gboolean stop(gpointer data)
{
    shutdown_preview(); g_main_loop_quit(app.loop); return G_SOURCE_REMOVE;
}

static void display_error(const gchar *domain, GLogLevelFlags level, const gchar *text, gpointer data)
{
    shutdown_preview();
    g_log_default_handler(domain, level, text, data);
}
static void handle_line(const char *line)
{
    /* Paths and error messages may contain spaces. Match only the current ID. */
    g_auto(GStrv) parts = g_strsplit(line, " ", 3);
    if (!parts[0] || !parts[1]) {
        g_free(app.bridge); app.bridge = g_utf8_make_valid(line, -1); return;
    }
    if (!app.id || !g_str_equal(parts[1], app.id)) {
        g_free(app.bridge);
        app.bridge = g_utf8_make_valid(g_str_equal(parts[0], "error") && parts[2] ? parts[2] : line, -1);
        return;
    }
    if (g_str_equal(parts[0], "focusing")) message("ピント合わせ中", "少々お待ちください");
    else if (g_str_equal(parts[0], "shooting")) message("撮影中", "端末を動かさないでください");
    else if (g_str_equal(parts[0], "done") && parts[2] && *parts[2]) {
        g_ptr_array_add(app.photos, g_utf8_make_valid(parts[2], -1));
        if (app.thumbnail) cairo_surface_destroy(app.thumbnail);
        app.thumbnail = app.frame ? cairo_surface_reference(app.frame) : NULL;
        message("保存しました", parts[2]); app.shooting = 0; g_clear_pointer(&app.id, g_free);
    } else if (g_str_equal(parts[0], "error")) {
        message("撮影できません", parts[2] ? parts[2] : "ブリッジでエラーが発生しました");
        app.shooting = 0; g_clear_pointer(&app.id, g_free);
    }
}
static void read_status(void)
{
    struct stat st;
    if (stat(app.status_path, &st) != 0 || !S_ISREG(st.st_mode)) return;
    if (st.st_ino != app.status_stamp.st_ino || st.st_dev != app.status_stamp.st_dev || st.st_size < app.offset) {
        app.offset = 0; g_clear_pointer(&app.carry, g_free);
    }
    app.status_stamp = st;
    int fd = open(app.status_path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return;
    if (lseek(fd, app.offset, SEEK_SET) < 0) { close(fd); return; }
    char buf[4097]; ssize_t n;
    /* Bound each poll so a busy bridge cannot starve input dispatch. */
    for (int chunk = 0; chunk < 16 && (n = read(fd, buf, sizeof buf - 1)) > 0; chunk++) {
        app.offset += n; buf[n] = 0;
        char *combined = g_strconcat(app.carry ? app.carry : "", buf, NULL);
        g_clear_pointer(&app.carry, g_free);
        char *start = combined, *newline;
        while ((newline = strchr(start, '\n'))) {
            *newline = 0; g_strchomp(start); handle_line(start); start = newline + 1;
        }
        if (strlen(start) < 8192) app.carry = g_strdup(start);
        g_free(combined);
    }
    close(fd);
}
static gboolean tick(gpointer data)
{
    if (app.wnd->closing) { stop(NULL); return G_SOURCE_CONTINUE; }
    read_status();
    struct stat st;
    if (stat(app.preview, &st) == 0 && S_ISREG(st.st_mode) &&
        (st.st_ino != app.stamp.st_ino || st.st_mtim.tv_sec != app.stamp.st_mtim.tv_sec || st.st_mtim.tv_nsec != app.stamp.st_mtim.tv_nsec)) {
        app.stamp = st;
        GError *error = NULL;
        cairo_surface_t *frame = ppm_read(app.preview, &error);
        if (frame) {
            if (app.frame) cairo_surface_destroy(app.frame);
            app.frame = frame;
            if (!app.id && (!app.message || g_str_equal(app.message, "カメラを起動しています") || g_str_equal(app.message, "カメラを起動できません")))
                message("撮影できます", "決定または側面キーで撮影");
            bRequestFrame(app.wnd);
        } else {
            g_free(app.bridge); app.bridge = g_strdup("プレビューの形式が正しくありません");
            g_clear_error(&error);
        }
    }
    gint64 now = g_get_monotonic_time();
    if (!app.frame && now - app.started >= 5 * G_USEC_PER_SEC) message("カメラを起動できません", app.bridge ? app.bridge : "ブリッジから応答がありません");
    if (app.shooting && now - app.shooting >= 30 * G_USEC_PER_SEC) {
        message("撮影できません", "ブリッジから応答がありません");
        app.shooting = 0; g_clear_pointer(&app.id, g_free);
    }
    return G_SOURCE_CONTINUE;
}
static int keydown(void *param, void *data)
{
    bKeyEvent *event = param;
    if (event->is_repeat) return 0;
    xkb_keysym_t key = event->sym;
    if (key == BANANUI_KEY_EndCall) stop(NULL);
    else if (key == BANANUI_KEY_Back || key == XKB_KEY_Escape) {
        if (app.gallery) app.gallery = FALSE; else stop(NULL);
    } else if (key == BANANUI_KEY_SoftRight || key == XKB_KEY_F2) app.gallery = !app.gallery;
    else if (app.gallery) {
        if (key == XKB_KEY_Down) app.selected = MIN((int)app.photos->len - 1, app.selected + 1);
        if (key == XKB_KEY_Up) app.selected = MAX(0, app.selected - 1);
    } else if (key == XKB_KEY_Return || key == XKB_KEY_XF86WebCam || event->keycode == 212 + 8) {
        if (!app.id && app.frame) {
            app.id = g_strdup_printf("%u-%" G_GINT64_FORMAT, (unsigned)getpid(), g_get_monotonic_time());
            if (request("shoot %s\n", app.id)) {
                app.shooting = g_get_monotonic_time(); message("ピント合わせ中", "ブリッジの応答を待っています");
            } else { message("撮影できません", "ブリッジに接続できません"); g_clear_pointer(&app.id, g_free); }
        }
    }
    bRequestFrame(app.wnd); return 0;
}
static void draw_frame(cairo_t *cr, cairo_surface_t *surface, double x, double y, double w, double h)
{
    if (!surface) return;
    int sw = cairo_image_surface_get_width(surface), sh = cairo_image_surface_get_height(surface);
    double scale = MIN(w / sw, h / sh);
    cairo_save(cr); cairo_translate(cr, x + (w - sw * scale) / 2, y + (h - sh * scale) / 2);
    cairo_scale(cr, scale, scale); cairo_set_source_surface(cr, surface, 0, 0); cairo_paint(cr); cairo_restore(cr);
}
static int render(void *param, void *data)
{
    bWindow *wnd = app.wnd; cairo_t *cr = wnd->renderer;
    static int previous_gallery = -1;
    static gboolean system_bar;
    if (previous_gallery != (int)app.gallery) {
        system_bar = bSetSystemSoftkeys(wnd, "", app.gallery ? "カメラ" : "写真", "", "");
        previous_gallery = app.gallery;
    }
    /* Fullscreen ignores the reserved layer-shell zone. Keep drawing above it. */
    bWindow canvas = *wnd;
    if (system_bar) canvas.height = MAX(1, canvas.height - 40);
    wnd = &canvas;
    cairo_save(cr);
    cairo_rectangle(cr, 0, 0, wnd->width, wnd->height);
    cairo_clip(cr);
    if (app.gallery) {
        ui_background(wnd, "撮った写真", system_bar ? "" : "↑↓ 選択　戻る：カメラ");
        if (app.photos->len) {
            GPtrArray *rows = g_ptr_array_new_with_free_func(g_free);
            for (guint i = 0; i < app.photos->len; i++) {
                const char *path = g_ptr_array_index(app.photos, i);
                g_autofree char *name = g_path_get_basename(path);
                g_ptr_array_add(rows, g_strdup_printf("%s\n%s", name, path));
            }
            ui_list(wnd, rows, MAX(0, app.selected), "この起動中に保存した写真", system_bar);
            g_ptr_array_unref(rows);
        } else {
            cairo_set_source_rgb(cr, 1, 1, 1); ui_text(cr, "まだ写真がありません", 12, 65, wnd->width - 24, 15);
        }
    } else {
        cairo_set_source_rgb(cr, .02, .03, .05); cairo_paint(cr);
        draw_frame(cr, app.frame, 0, 0, wnd->width, wnd->height);
        cairo_set_source_rgba(cr, .02, .06, .1, .86);
        cairo_rectangle(cr, 0, 0, wnd->width, 42); cairo_fill(cr);
        cairo_rectangle(cr, 0, wnd->height - (system_bar ? 58 : 104), wnd->width, system_bar ? 58 : 104); cairo_fill(cr);
        cairo_set_source_rgb(cr, 1, 1, 1);
        ui_text(cr, app.message, 10, 10, wnd->width - 20, 17);
        const char *detail = system_bar && g_strcmp0(app.detail, "決定または側面キーで撮影") == 0 ? "" : app.detail;
        ui_text(cr, detail, 10, wnd->height - (system_bar ? 50 : 96), wnd->width - 20, 13);
        if (!system_bar) {
            ui_text(cr, "戻る：終了　決定：撮影", 8, wnd->height - 47, wnd->width - 16, 12);
            ui_text(cr, "右ソフト：撮った写真", 8, wnd->height - 25, wnd->width - 16, 12);
        }
        if (app.thumbnail) draw_frame(cr, app.thumbnail, wnd->width - 48, 48, 40, 54);
    }
    cairo_restore(cr);
    return 1;
}
int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    app.request = g_strdup(env_path("BANANUI_CAMERA_REQUEST", "/run/bananui/camera-request"));
    const char *directory = env_path("BANANUI_CAMERA_DIR", "/run/bananui/camera");
    app.preview = g_build_filename(directory, "preview.ppm", NULL);
    app.status_path = g_build_filename(directory, "status", NULL);
    app.photos = g_ptr_array_new_with_free_func(g_free);
    app.loop = g_main_loop_new(NULL, FALSE);
    atexit(shutdown_preview);
    g_log_set_handler("bananui-display", G_LOG_LEVEL_ERROR | G_LOG_FLAG_FATAL | G_LOG_FLAG_RECURSION, display_error, NULL);
    app.wnd = bCreateFullscreenWindow("カメラ", "org.bananui.Camera");
    if (!app.wnd) return 1;
    bRegisterEventHandler(&app.wnd->keydown, keydown, NULL);
    bRegisterEventHandler(&app.wnd->redraw, render, NULL);
    g_unix_signal_add(SIGTERM, stop, NULL); g_unix_signal_add(SIGINT, stop, NULL); g_unix_signal_add(SIGHUP, stop, NULL);
    app.started = g_get_monotonic_time();
    /* A stale frame from an earlier session does not count as bridge startup. */
    stat(app.preview, &app.stamp);
    if (stat(app.status_path, &app.status_stamp) == 0) app.offset = app.status_stamp.st_size;
    message("カメラを起動しています", "少々お待ちください");
    if (!request("preview-start 240 427\n")) app.bridge = g_strdup("ブリッジに接続できません");
    guint timer = g_timeout_add(200, tick, NULL);
    g_main_loop_run(app.loop);
    shutdown_preview(); g_source_remove(timer); bDestroyWindow(app.wnd);
    if (app.frame) cairo_surface_destroy(app.frame);
    if (app.thumbnail) cairo_surface_destroy(app.thumbnail);
    g_ptr_array_unref(app.photos); g_main_loop_unref(app.loop);
    /* atexit observes stopping and does not use the released request path. */
    g_free(app.request); g_free(app.preview); g_free(app.status_path); g_free(app.message); g_free(app.detail); g_free(app.bridge); g_free(app.carry); g_free(app.id);
    return 0;
}
