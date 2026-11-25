#include "ui.h"
#include <bananui/systemsoftkeys.h>
#include "channels.h"
#include "player.h"
#include <fcntl.h>
#include <glib-unix.h>
#include <glib/gstdio.h>
#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define OVERLAY_US (5 * G_USEC_PER_SEC)
#define VOLUME_US (2 * G_USEC_PER_SEC)
/* Channel keys tune after this pause, so that a run of presses tunes once. */
#define TUNE_DELAY_MS 600

enum page { PAGE_TV, PAGE_LIST, PAGE_SCAN };

static struct {
    bWindow *wnd;
    GMainLoop *loop;
    Player *player;
    GPtrArray *channels;
    int current, selected;
    enum page page;
    char *channels_path, *last_path, *audio_ini, *keep_awake, *message;
    cairo_surface_t *frame;
    double aspect;
    gint64 overlay_until, volume_until;
    gboolean overlay_shown;
    PlayerState last_state;
    guint tune_timer;
    /* Scan. */
    GPid scan_pid;
    GIOChannel *scan_out;
    guint scan_watch, scan_child;
    GPtrArray *found;
    int scan_at;
} app;

static const char *env_path(const char *name, const char *fallback)
{
    const char *value = g_getenv(name);
    return value && *value ? value : fallback;
}

static Channel *current_channel(void)
{
    return app.current >= 0 && app.current < (int)app.channels->len ? g_ptr_array_index(app.channels, app.current) : NULL;
}

static void redraw(void)
{
    bRequestFrame(app.wnd);
}

static void show_overlay(void)
{
    app.overlay_until = g_get_monotonic_time() + OVERLAY_US;
    redraw();
}

static void player_changed(gpointer data)
{
    redraw();
}

/* ------------------------------------------------------------------ screen on */

/* While this file names a live process, the shell keeps the screen from dimming and
 * blanking (bananui-shell's keep-awake directory). */
static void keep_awake(gboolean on)
{
    if (!app.keep_awake) return;
    if (on) {
        g_autofree char *dir = g_path_get_dirname(app.keep_awake);
        g_autofree char *pid = g_strdup_printf("%d\n", (int)getpid());
        g_mkdir_with_parents(dir, 0755);
        g_file_set_contents(app.keep_awake, pid, -1, NULL);
    } else {
        g_unlink(app.keep_awake);
    }
}

static void release_keep_awake(void)
{
    keep_awake(FALSE);
}

/* ------------------------------------------------------------------ volume */

static int volume_get(gboolean *muted)
{
    g_autoptr(GKeyFile) file = g_key_file_new();
    int v = 5;
    if (muted) *muted = FALSE;
    if (g_key_file_load_from_file(file, app.audio_ini, G_KEY_FILE_KEEP_COMMENTS, NULL)) {
        GError *error = NULL;
        int value = g_key_file_get_integer(file, "volume", "master", &error);
        if (!error) v = CLAMP(value, 0, 10);
        g_clear_error(&error);
        if (muted) *muted = g_key_file_get_boolean(file, "volume", "muted", NULL);
    }
    return v;
}

static gboolean audio_request(const char *command)
{
    int fd = open(env_path("BANANUI_AUDIO_REQUEST", "/run/bananui/audio-request"), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return FALSE;
    struct stat st;
    gboolean ok = fstat(fd, &st) == 0 && S_ISFIFO(st.st_mode) && write(fd, command, strlen(command)) == (ssize_t)strlen(command);
    close(fd);
    return ok;
}

/* Changes the system volume, as the settings app does: audio.ini and the audio bridge. */
static void volume_step(int step)
{
    gboolean muted;
    int v = CLAMP(volume_get(&muted) + step, 0, 10);
    g_autoptr(GKeyFile) file = g_key_file_new();
    g_key_file_load_from_file(file, app.audio_ini, G_KEY_FILE_KEEP_COMMENTS, NULL);
    g_key_file_set_integer(file, "volume", "master", v);
    g_key_file_set_boolean(file, "volume", "muted", FALSE);
    if (!g_key_file_save_to_file(file, app.audio_ini, NULL)) g_warning("cannot save %s", app.audio_ini);
    if (muted) audio_request("mute 0\n");
    g_autofree char *command = g_strdup_printf("volume %d\n", v);
    audio_request(command);
    app.volume_until = g_get_monotonic_time() + VOLUME_US;
    redraw();
}

/* ------------------------------------------------------------------ playing */

static void clear_frame(void)
{
    if (app.frame) cairo_surface_destroy(app.frame);
    app.frame = NULL;
}

static void play_current(void)
{
    Channel *c = current_channel();
    GError *error = NULL;
    clear_frame();
    if (!c) { player_stop(app.player); return; }
    if (!player_start(app.player, c->number, &error)) {
        g_free(app.message);
        app.message = g_strdup_printf("受信を始められません：%s", error->message);
        g_clear_error(&error);
    } else {
        g_clear_pointer(&app.message, g_free);
        g_autofree char *last = g_strdup_printf("%d\n", c->number);
        g_file_set_contents(app.last_path, last, -1, NULL);
    }
    show_overlay();
}

static gboolean tune_now(gpointer data)
{
    app.tune_timer = 0;
    play_current();
    return G_SOURCE_REMOVE;
}

static void tune_later(void)
{
    if (app.tune_timer) g_source_remove(app.tune_timer);
    app.tune_timer = g_timeout_add(TUNE_DELAY_MS, tune_now, NULL);
    player_stop(app.player);
    clear_frame();
    show_overlay();
}

/* ------------------------------------------------------------------ scan */

static void scan_finish(gboolean complete)
{
    if (app.scan_watch) { g_source_remove(app.scan_watch); app.scan_watch = 0; }
    if (app.scan_child) { g_source_remove(app.scan_child); app.scan_child = 0; }
    if (app.scan_pid) {
        kill(app.scan_pid, SIGTERM);
        waitpid(app.scan_pid, NULL, 0);
        g_spawn_close_pid(app.scan_pid);
        app.scan_pid = 0;
    }
    if (app.scan_out) { g_io_channel_unref(app.scan_out); app.scan_out = NULL; }
    if (complete) {
        GError *error = NULL;
        g_ptr_array_unref(app.channels);
        app.channels = g_steal_pointer(&app.found);
        if (!channels_save(app.channels_path, app.channels, &error)) {
            g_warning("%s", error->message);
            g_clear_error(&error);
        }
        app.current = app.channels->len ? 0 : -1;
        g_free(app.message);
        app.message = app.channels->len ? NULL : g_strdup("受信できる局が見つかりませんでした");
    }
    g_clear_pointer(&app.found, g_ptr_array_unref);
    app.page = PAGE_TV;
    play_current();
}

static gboolean scan_output(GIOChannel *channel, GIOCondition condition, gpointer data)
{
    char *line = NULL;
    GIOStatus status;
    while ((status = g_io_channel_read_line(channel, &line, NULL, NULL, NULL)) == G_IO_STATUS_NORMAL) {
        g_strchomp(line);
        int number = atoi(line);
        if (number >= 13 && number <= 62) app.scan_at = number;
        Channel *c = channel_parse_scan_line(line);
        if (c) g_ptr_array_add(app.found, c);
        g_free(line);
        redraw();
    }
    if (status == G_IO_STATUS_EOF || status == G_IO_STATUS_ERROR || (condition & (G_IO_HUP | G_IO_ERR))) {
        app.scan_watch = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void scan_exited(GPid pid, gint status, gpointer data)
{
    app.scan_child = 0;
    g_spawn_close_pid(pid);
    app.scan_pid = 0;
    /* Read what is left in the pipe, then take the list. */
    if (app.scan_out) scan_output(app.scan_out, G_IO_HUP, NULL);
    gboolean ok = g_spawn_check_wait_status(status, NULL);
    if (!ok && !app.found->len) {
        g_free(app.message);
        app.message = g_strdup("スキャンできません（受信機を起動できません）");
        g_clear_pointer(&app.found, g_ptr_array_unref);
        scan_finish(FALSE);
        return;
    }
    scan_finish(TRUE);
}

static void scan_start(void)
{
    const char *isdbt = env_path("BANANUI_TV_TUNER", env_path("KYF31_ISDBT", "kyf31-isdbt"));
    char *argv[] = { (char *)isdbt, "-S", "-n", NULL };
    GError *error = NULL;
    int out_fd;
    if (app.tune_timer) { g_source_remove(app.tune_timer); app.tune_timer = 0; }
    player_stop(app.player);
    clear_frame();
    if (!g_spawn_async_with_pipes(NULL, argv, NULL, G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL,
                                  NULL, NULL, &app.scan_pid, NULL, &out_fd, NULL, &error)) {
        g_free(app.message);
        app.message = g_strdup_printf("スキャンできません：%s", error->message);
        g_clear_error(&error);
        redraw();
        return;
    }
    app.found = g_ptr_array_new_with_free_func((GDestroyNotify)channel_free);
    app.scan_at = 13;
    app.scan_out = g_io_channel_unix_new(out_fd);
    g_io_channel_set_close_on_unref(app.scan_out, TRUE);
    g_io_channel_set_flags(app.scan_out, G_IO_FLAG_NONBLOCK, NULL);
    app.scan_watch = g_io_add_watch(app.scan_out, G_IO_IN | G_IO_HUP | G_IO_ERR, scan_output, NULL);
    app.scan_child = g_child_watch_add(app.scan_pid, scan_exited, NULL);
    app.page = PAGE_SCAN;
    redraw();
}

/* ------------------------------------------------------------------ UI */

static gboolean stop(gpointer data)
{
    g_main_loop_quit(app.loop);
    return G_SOURCE_REMOVE;
}

static gboolean tick(gpointer data)
{
    if (app.wnd->closing) { stop(NULL); return G_SOURCE_CONTINUE; }
    if (app.page != PAGE_TV) return G_SOURCE_CONTINUE;
    double aspect = 0;
    cairo_surface_t *frame = player_take_frame(app.player, &aspect);
    if (frame) {
        clear_frame();
        app.frame = frame;
        app.aspect = aspect;
        redraw();
    }
    PlayerState state = player_state(app.player);
    if (state != app.last_state) { app.last_state = state; redraw(); }
    gint64 now = g_get_monotonic_time();
    gboolean shown = now < app.overlay_until || now < app.volume_until;
    if (shown != app.overlay_shown) { app.overlay_shown = shown; redraw(); }
    return G_SOURCE_CONTINUE;
}

static void step_channel(int step)
{
    if (!app.channels->len) return;
    app.current = (app.current + step + (int)app.channels->len) % (int)app.channels->len;
    tune_later();
}

static int keydown(void *param, void *data)
{
    bKeyEvent *event = param;
    xkb_keysym_t key = event->sym;
    gboolean back = key == BANANUI_KEY_Back || key == XKB_KEY_Escape;
    gboolean soft_right = key == BANANUI_KEY_SoftRight || key == XKB_KEY_F2;

    if (key == BANANUI_KEY_EndCall) { stop(NULL); return 0; }
    if (event->is_repeat && key != XKB_KEY_Left && key != XKB_KEY_Right) return 0;
    switch (app.page) {
    case PAGE_SCAN:
        if (back) scan_finish(FALSE);
        break;
    case PAGE_LIST:
        if (back) app.page = PAGE_TV;
        else if (key == XKB_KEY_Up) app.selected = MAX(0, app.selected - 1);
        else if (key == XKB_KEY_Down) app.selected = MIN((int)app.channels->len - 1, app.selected + 1);
        else if (key == XKB_KEY_Return && app.channels->len) {
            app.page = PAGE_TV;
            if (app.selected != app.current || player_state(app.player) == PLAYER_IDLE) {
                app.current = app.selected;
                play_current();
            }
        } else if (soft_right) scan_start();
        break;
    case PAGE_TV:
        if (back) stop(NULL);
        else if (key == XKB_KEY_Up) step_channel(1);
        else if (key == XKB_KEY_Down) step_channel(-1);
        else if (key == XKB_KEY_Left) volume_step(-1);
        else if (key == XKB_KEY_Right) volume_step(1);
        else if (key >= XKB_KEY_1 && key <= XKB_KEY_9 && (int)(key - XKB_KEY_1) < (int)app.channels->len) {
            app.current = key - XKB_KEY_1;
            tune_later();
        } else if (key == XKB_KEY_Return) {
            if (!app.channels->len) scan_start();
            else if (g_get_monotonic_time() < app.overlay_until) app.overlay_until = 0;
            else show_overlay();
        } else if (soft_right) {
            app.page = PAGE_LIST;
            app.selected = MAX(0, app.current);
        }
        break;
    }
    redraw();
    return 0;
}

static void draw_video(cairo_t *cr, double w, double h)
{
    if (!app.frame) return;
    int fw = cairo_image_surface_get_width(app.frame), fh = cairo_image_surface_get_height(app.frame);
    double aspect = app.aspect > 0 ? app.aspect : (double)fw / fh;
    /* Fit the picture's display aspect into the window. */
    double dw = w, dh = w / aspect;
    if (dh > h) { dh = h; dw = h * aspect; }
    cairo_save(cr);
    cairo_translate(cr, (w - dw) / 2, (h - dh) / 2);
    cairo_scale(cr, dw / fw, dh / fh);
    cairo_set_source_surface(cr, app.frame, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_restore(cr);
}

static const char *state_message(PlayerState state)
{
    switch (state) {
    case PLAYER_TUNING: return "受信しています";
    case PLAYER_NO_SIGNAL: return "電波を受信できません";
    case PLAYER_FAILED: return "受信できません";
    default: return NULL;
    }
}

static void render_tv(bWindow *wnd, cairo_t *cr, gboolean system_bar)
{
    gint64 now = g_get_monotonic_time();
    PlayerState state = player_state(app.player);
    Channel *c = current_channel();
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_paint(cr);
    if (state == PLAYER_PLAYING) draw_video(cr, wnd->width, wnd->height);

    const char *center = app.message;
    g_autofree char *detail = player_dup_detail(app.player);
    if (!center && !app.channels->len) center = "チャンネルがありません";
    if (!center && !app.tune_timer) center = state_message(state);
    if (center) {
        cairo_set_source_rgb(cr, 1, 1, 1);
        ui_text(cr, center, 12, wnd->height / 2 - 30, wnd->width - 24, 16);
        cairo_set_source_rgb(cr, .7, .8, .87);
        if (!app.channels->len) ui_text(cr, "決定：チャンネルを探す", 12, wnd->height / 2 + 2, wnd->width - 24, 13);
        else if (detail) ui_text(cr, detail, 12, wnd->height / 2 + 2, wnd->width - 24, 13);
    }
    if (now < app.overlay_until || center || app.tune_timer) {
        cairo_set_source_rgba(cr, .02, .06, .1, .82);
        cairo_rectangle(cr, 0, 0, wnd->width, 42); cairo_fill(cr);
        if (!system_bar) { cairo_rectangle(cr, 0, wnd->height - 50, wnd->width, 50); cairo_fill(cr); }
        cairo_set_source_rgb(cr, 1, 1, 1);
        if (c) {
            g_autofree char *title = g_strdup_printf("%dch　%s", c->number, *c->name ? c->name : "（名前なし）");
            ui_line(cr, title, 10, 10, wnd->width - 20, 16);
        } else ui_line(cr, "テレビ", 10, 10, wnd->width - 20, 16);
        cairo_set_source_rgb(cr, .7, .85, .92);
        if (!system_bar) {
            ui_text(cr, "↑↓ チャンネル　←→ 音量", 8, wnd->height - 46, wnd->width - 16, 12);
            ui_text(cr, "右ソフト：一覧", 8, wnd->height - 24, wnd->width - 16, 12);
        }
    }
    if (now < app.volume_until) {
        int v = volume_get(NULL);
        double bw = wnd->width - 40, y = wnd->height - 92;
        cairo_set_source_rgba(cr, .02, .06, .1, .82);
        cairo_rectangle(cr, 10, y - 26, wnd->width - 20, 44); cairo_fill(cr);
        cairo_set_source_rgb(cr, 1, 1, 1);
        g_autofree char *label = g_strdup_printf("音量 %d", v);
        ui_line(cr, label, 20, y - 22, wnd->width - 40, 13);
        cairo_set_source_rgb(cr, .25, .35, .42);
        cairo_rectangle(cr, 20, y + 2, bw, 8); cairo_fill(cr);
        cairo_set_source_rgb(cr, .35, .8, .95);
        cairo_rectangle(cr, 20, y + 2, bw * v / 10, 8); cairo_fill(cr);
    }
}

static void render_list(bWindow *wnd, gboolean system_bar)
{
    double bottom = ui_background(wnd, "チャンネル", system_bar ? "" : "右ソフト：探し直す");
    if (!app.channels->len) {
        cairo_set_source_rgb(wnd->renderer, 1, 1, 1);
        ui_text(wnd->renderer, "チャンネルがありません", 12, 65, wnd->width - 24, 15);
        return;
    }
    g_autoptr(GPtrArray) rows = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; i < app.channels->len; i++) {
        Channel *c = g_ptr_array_index(app.channels, i);
        g_ptr_array_add(rows, g_strdup_printf("%dch　%s\n信号 %d dBm%s", c->number, *c->name ? c->name : "（名前なし）",
                                              c->rssi, (int)i == app.current ? "　視聴中" : ""));
    }
    ui_list(wnd, rows, app.selected, 48, bottom);
}

static void render_scan(bWindow *wnd)
{
    cairo_t *cr = wnd->renderer;
    double bottom = ui_background(wnd, "チャンネルを探す", "");
    cairo_set_source_rgb(cr, 1, 1, 1);
    g_autofree char *progress = g_strdup_printf("%dch / 62ch", app.scan_at);
    g_autofree char *count = g_strdup_printf("見つかった局：%u", app.found ? app.found->len : 0);
    ui_line(cr, progress, 12, 52, wnd->width - 24, 14);
    ui_line(cr, count, 12, 72, wnd->width - 24, 14);
    double bw = wnd->width - 24;
    cairo_set_source_rgb(cr, .25, .35, .42);
    cairo_rectangle(cr, 12, 96, bw, 8); cairo_fill(cr);
    cairo_set_source_rgb(cr, .35, .8, .95);
    cairo_rectangle(cr, 12, 96, bw * (app.scan_at - 13) / 49.0, 8); cairo_fill(cr);
    cairo_set_source_rgb(cr, .85, .92, .97);
    /* The latest finds, as many as fit. */
    guint fit = bottom > 136 ? (guint)(bottom - 116) / 22 : 0;
    guint first = app.found && app.found->len > fit ? app.found->len - fit : 0;
    for (guint i = first; app.found && i < app.found->len; i++) {
        Channel *c = g_ptr_array_index(app.found, i);
        g_autofree char *row = g_strdup_printf("%dch　%s", c->number, c->name);
        ui_line(cr, row, 12, 114 + (i - first) * 22, wnd->width - 24, 13);
    }
}

static int render(void *param, void *data)
{
    bWindow *wnd = app.wnd;
    static int previous_page = -1;
    static gboolean system_bar;
    if (previous_page != (int)app.page) {
        system_bar = bSetSystemSoftkeys(wnd, "", app.page == PAGE_LIST ? "再検索" : app.page == PAGE_TV ? "一覧" : "", "", "");
        previous_page = app.page;
    }
    /* Fullscreen ignores the reserved layer-shell zone. Keep drawing above it. */
    bWindow canvas = *wnd;
    if (system_bar) canvas.height = MAX(1, canvas.height - 40);
    wnd = &canvas;
    cairo_save(wnd->renderer);
    cairo_rectangle(wnd->renderer, 0, 0, wnd->width, wnd->height);
    cairo_clip(wnd->renderer);
    if (app.page == PAGE_LIST) render_list(wnd, system_bar);
    else if (app.page == PAGE_SCAN) render_scan(wnd);
    else render_tv(wnd, wnd->renderer, system_bar);
    cairo_restore(wnd->renderer);
    return 1;
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    g_autofree char *data_dir = g_build_filename(g_get_user_data_dir(), "bananui-tv", NULL);
    if (!g_file_test(data_dir, G_FILE_TEST_EXISTS)) {
        g_autofree char *old_dir = g_build_filename(g_get_user_data_dir(), "kyf31-tv", NULL);
        if (g_file_test(old_dir, G_FILE_TEST_IS_DIR)) {
            g_free(g_steal_pointer(&data_dir));
            data_dir = g_strdup(old_dir);
        }
    }
    app.channels_path = g_build_filename(data_dir, "channels", NULL);
    app.last_path = g_build_filename(data_dir, "last", NULL);
    app.audio_ini = g_strdup(env_path("BANANUI_AUDIO_CONFIG", "/etc/bananui/audio.ini"));
    app.keep_awake = g_build_filename(g_get_user_runtime_dir(), "keep-awake", "bananui-tv", NULL);
    app.channels = channels_load(app.channels_path);
    app.current = app.channels->len ? 0 : -1;
    g_autofree char *last = NULL;
    if (g_file_get_contents(app.last_path, &last, NULL, NULL)) {
        int i = channels_find(app.channels, atoi(last));
        if (i >= 0) app.current = i;
    }
    app.player = player_new(player_changed, NULL);
    app.loop = g_main_loop_new(NULL, FALSE);

    app.wnd = bCreateFullscreenWindow("テレビ", "org.bananui.TV");
    if (!app.wnd) return 1;
    bRegisterEventHandler(&app.wnd->keydown, keydown, NULL);
    bRegisterEventHandler(&app.wnd->redraw, render, NULL);
    g_unix_signal_add(SIGTERM, stop, NULL);
    g_unix_signal_add(SIGINT, stop, NULL);
    g_unix_signal_add(SIGHUP, stop, NULL);
    keep_awake(TRUE);
    atexit(release_keep_awake);

    if (app.channels->len) play_current();
    else scan_start();
    guint timer = g_timeout_add(30, tick, NULL);
    g_main_loop_run(app.loop);

    g_source_remove(timer);
    if (app.tune_timer) g_source_remove(app.tune_timer);
    if (app.scan_pid) scan_finish(FALSE);
    player_free(app.player);
    keep_awake(FALSE);
    bDestroyWindow(app.wnd);
    clear_frame();
    g_ptr_array_unref(app.channels);
    g_main_loop_unref(app.loop);
    g_free(app.channels_path); g_free(app.last_path); g_free(app.audio_ini); g_free(app.keep_awake); g_free(app.message);
    return 0;
}
