#include "ui.h"
#include <bananui/systemsoftkeys.h>
#include "ini.h"
#include "audio.h"
#include "preview.h"
#include "manner.h"
#include "plugins.h"
#include <glob.h>
#include <gio/gdesktopappinfo.h>
#include <glib-unix.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/sysinfo.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdarg.h>
#include <errno.h>
#include <string.h>

enum Page { HOME, DISPLAY, BRIGHTNESS, DIM, BLANK, VOLUME, KEYS, ACTIONS, BATTERY, WIFI, INFO, SLEEP_LID, SLEEP_IDLE, SCALE, CELLULAR, APN, MANNER, PLUGIN, PLUGIN_CHOICE, STANDBY, INPUT };
static struct {
    AudioPreview preview;
    bWindow *wnd;
    GMainLoop *loop;
    GPtrArray *rows, *apps, *plugins, *home_pages, *plugin_stack;
    PluginPage *plugin; PluginItem *plugin_item; GPtrArray *values, *labels;
    enum Page page;
    int selected, parent_selected, key;
    char *shell, *system_shell, *wroomd, *audio, *status, *home;
    GDBusProxy *feedback;
    gboolean feedback_loading, feedback_setting;
    bCard *editor;          /* the APN page: one single-line input */
    bInputWidget *input;
} app;
static const int times[] = {15, 30, 60, 120, 0};
/* System sleep (suspend-to-idle): seconds after closing, and after the display goes off */
static const int lid_times[] = {10, 30, 60, 0};
static const int idle_times[] = {60, 300, 600, 1800, 0};
/* Persist the existing launcher scale setting. The shell has no live reload for
 * it. Keep the established choices; 2 gives a 240-wide layout on the phone. */
static const char *const scales[] = {"1.75", "2", "2.25", "2.5"};
static const char *const scale_labels[] = {"小さめ（1.75 倍）", "標準（2 倍）", "大きめ（2.25 倍）", "特大（2.5 倍）"};
/* Standby switches in home.ini [home], which the shell watches. The default is what the
 * shell assumes when the key is missing. */
static const struct { const char *key, *label; gboolean fallback; } standby_switches[] = {
    {"calendar", "カレンダー", FALSE},
    {"date", "日付", TRUE},
    {"status-line", "回線名（画面上部）", TRUE},
};
#define STANDBY_SECONDS G_N_ELEMENTS(standby_switches)
static const char *const key_names[] = {"f1", "f2", "f3", "side"};
static const char *const key_labels[] = {"F1", "F2", "F3", "側面キー"};

static const char *env_path(const char *name, const char *fallback)
{
    const char *value = g_getenv(name);
    return value && *value ? value : fallback;
}
static char *read_value(const char *dir, const char *name)
{
    g_autofree char *path = g_build_filename(dir, name, NULL);
    char *value = NULL;
    if (!g_file_get_contents(path, &value, NULL, NULL)) return g_strdup("取得できません");
    return g_strstrip(value);
}
static void row(const char *format, ...)
{
    va_list args; va_start(args, format);
    g_ptr_array_add(app.rows, g_strdup_vprintf(format, args)); va_end(args);
}
static GKeyFile *load(const char *path)
{
    GKeyFile *file = g_key_file_new();
    g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, NULL);
    return file;
}
static int integer(const char *path, const char *group, const char *key, int fallback)
{
    GKeyFile *file = load(path);
    GError *error = NULL;
    int n = g_key_file_get_integer(file, group, key, &error);
    if (error) { n = fallback; g_error_free(error); }
    if (n < 0) n = fallback;
    g_key_file_unref(file);
    return n;
}
static void message(const char *text)
{
    g_free(app.status); app.status = g_strdup(text);
}
static void reload_shell(void)
{
    /* The shell also reloads on the next shortcut and idle timer tick. */
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    if (!bus) return;
    GActionGroup *actions = G_ACTION_GROUP(g_dbus_action_group_get(bus,
        "de.abscue.obp.Bananui.Shell", "/de/abscue/obp/Bananui/Shell"));
    g_action_group_activate_action(actions, "reload-config", NULL);
    g_object_unref(actions); g_object_unref(bus);
}
static gboolean save(const char *path, const char *group, const char *key, const char *value)
{
    GError *error = NULL;
    gboolean ok = ini_set(path, group, key, value, &error);
    message(ok ? "保存しました" : "保存できません。設定ファイルを確認してください");
    g_clear_error(&error);
    if (ok && g_str_equal(path, app.shell)) reload_shell();
    return ok;
}
static char *current_scale(void)
{
    GKeyFile *file = load(app.system_shell);
    char *value = g_key_file_get_string(file, "display", "scale", NULL);
    g_key_file_unref(file);
    return value ? g_strstrip(value) : g_strdup("2");
}
static const char *scale_label(const char *value)
{
    for (guint i = 0; i < G_N_ELEMENTS(scales); i++)
        if (g_ascii_strtod(value, NULL) == g_ascii_strtod(scales[i], NULL)) return scale_labels[i];
    return NULL;
}
/* The scale only applies when the compositor starts: end the shell (the UI
 * launcher starts it again) after this app has quit, so it is not killed with it. */
static void refresh(void);
static gboolean feedback_available(void);
static gboolean restart_ui(gpointer data)
{
    GDir *dir = g_dir_open("/proc", 0, NULL);
    const char *name; gboolean sent = FALSE;
    while (dir && (name = g_dir_read_name(dir))) {
        if (!g_ascii_isdigit(*name)) continue;
        g_autofree char *path = g_build_filename("/proc", name, "comm", NULL);
        g_autofree char *comm = NULL;
        if (g_file_get_contents(path, &comm, NULL, NULL) && g_str_equal(g_strstrip(comm), "bananui-shell"))
            sent = kill(atoi(name), SIGTERM) == 0 || sent;
    }
    if (dir) g_dir_close(dir);
    if (!sent) { message("再起動できません。電源を入れ直すと反映されます"); refresh(); return G_SOURCE_REMOVE; }
    g_main_loop_quit(app.loop);
    return G_SOURCE_REMOVE;
}
static char *shortcut(int key)
{
    GKeyFile *file = load(app.shell);
    char *value = g_key_file_get_string(file, "shortcuts", key_names[key], NULL);
    if (!value) value = g_key_file_get_string(file, "keys", key_names[key], NULL);
    g_key_file_unref(file);
    return value ? value : g_strdup(key == 0 ? "home" : "none");
}
static char *action_name(const char *value)
{
    if (g_str_equal(value, "home")) return g_strdup("ホーム");
    if (g_str_equal(value, "switcher")) return g_strdup("アプリ切替");
    if (g_str_has_prefix(value, "launch:")) {
        GDesktopAppInfo *info = g_desktop_app_info_new(value + 7);
        char *label = g_strdup(info ? g_app_info_get_display_name(G_APP_INFO(info)) : "未登録のアプリ");
        g_clear_object(&info); return label;
    }
    return g_strdup("何もしない");
}
static void brightness_rows(void)
{
    const char *root = env_path("BANANUI_BACKLIGHT_DIR", "/sys/class/backlight");
    GDir *dir = g_dir_open(root, 0, NULL);
    const char *name;
    gboolean found = FALSE;
    while (dir && (name = g_dir_read_name(dir))) {
        g_autofree char *base = g_build_filename(root, name, NULL);
        g_autofree char *v = read_value(base, "brightness");
        g_autofree char *m = read_value(base, "max_brightness");
        int max = atoi(m);
        if (max > 0 && !found) { row("現在の明るさ　%d %%", atoi(v) * 100 / max); found = TRUE; }
    }
    if (dir) g_dir_close(dir);
    if (!found) row("バックライトを取得できません");
    for (int n = 10; n <= 100; n += 10) row("%d %% に設定", n);
}
static void battery_rows(gboolean detail)
{
    const char *root = env_path("BANANUI_POWER_SUPPLY_DIR", "/sys/class/power_supply");
    GDir *dir = g_dir_open(root, 0, NULL);
    const char *name; gboolean found = FALSE;
    while (dir && (name = g_dir_read_name(dir))) {
        g_autofree char *base = g_build_filename(root, name, NULL);
        g_autofree char *type = read_value(base, "type");
        g_autofree char *status = read_value(base, "status");
        const char *jp = g_str_equal(status, "Charging") ? "充電中" : g_str_equal(status, "Discharging") ? "放電中" : g_str_equal(status, "Full") ? "満充電" : g_str_equal(status, "Not charging") ? "充電していません" : "不明";
        if (g_ascii_strcasecmp(type, "Battery") == 0) {
            found = TRUE;
            g_autofree char *cap = read_value(base, "capacity");
            g_autofree char *volt = read_value(base, "voltage_now");
            g_autofree char *temp = read_value(base, "temp");
            row("残量　%s%s", cap, g_ascii_isdigit(*cap) ? " %" : "");
            if (g_ascii_isdigit(*volt)) row("電圧　%.3f V", g_ascii_strtod(volt, NULL) / 1000000.0);
            else row("電圧　取得できません");
            if (detail) {
                row("状態　%s", jp);
                if (*temp == '-' || g_ascii_isdigit(*temp)) row("温度　%.1f ℃", g_ascii_strtod(temp, NULL) / 10.0);
                else row("温度　取得できません");
            }
        } else if (detail && g_str_equal(name, "smb1357")) {
            g_autofree char *online = read_value(base, "online");
            row("充電器　%s", g_str_equal(online, "1") ? "接続中" : g_str_equal(online, "0") ? "未接続" : "不明");
            row("充電器の状態　%s", jp);
        }
    }
    if (dir) g_dir_close(dir);
    if (!found) row("電池情報を取得できません");
}
/* The first IPv4 address of an interface, or NULL. */
static char *ipv4_address(const char *ifname)
{
    struct ifaddrs *addresses = NULL;
    char *found = NULL;
    if (getifaddrs(&addresses) != 0) return NULL;
    for (struct ifaddrs *a = addresses; a && !found; a = a->ifa_next) {
        char addr[INET_ADDRSTRLEN];
        if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && g_str_equal(a->ifa_name, ifname) &&
            inet_ntop(AF_INET, &((struct sockaddr_in *)a->ifa_addr)->sin_addr, addr, sizeof addr))
            found = g_strdup(addr);
    }
    freeifaddrs(addresses);
    return found;
}
static gboolean boolean(const char *path, const char *group, const char *key)
{
    GKeyFile *file = load(path);
    gboolean value = g_key_file_get_boolean(file, group, key, NULL);
    g_key_file_unref(file);
    return value;
}
static gboolean standby_switch(guint i)
{
    GKeyFile *file = load(app.home);
    g_autoptr(GError) error = NULL;
    gboolean value = g_key_file_get_boolean(file, "home", standby_switches[i].key, &error);
    g_key_file_unref(file);
    return error ? standby_switches[i].fallback : value;
}
static char *string(const char *path, const char *group, const char *key);
static gboolean standby_seconds(void)
{
    g_autofree char *v = string(app.home, "home", "clock-format");
    return strstr(v, "%S") != NULL;
}
static char *string(const char *path, const char *group, const char *key)
{
    GKeyFile *file = load(path);
    char *value = g_key_file_get_string(file, group, key, NULL);
    g_key_file_unref(file);
    return value ? g_strstrip(value) : g_strdup("");
}
/* The daemon inherits its default APN at startup. Data/radio switches remain in
 * shell.ini and are reconciled live by the shell. */
static void cellular_rows(void)
{
    gboolean airplane = boolean(app.shell, "radio", "airplane");
    g_autofree char *apn = defaults_get_apn(app.wroomd, NULL);
    g_autofree char *addr = ipv4_address("wwan0");
    row("モバイルデータ　%s%s", boolean(app.shell, "cellular", "data") ? "オン" : "オフ", airplane ? "（機内モード中）" : "");
    row("APN\n%s", !apn ? "設定を読み取れません" : *apn ? apn : "未設定");
    row("接続状態　%s", addr ? "接続中" : "未接続");
    row("IPv4　%s", addr ? addr : "未取得");
    row("機内モード　%s", airplane ? "オン" : "オフ");
    row("APN の反映\n通信サービスの再起動後");
    g_autofree char *override = string(app.shell, "cellular", "apn");
    if (*override) row("個別指定あり\nシェル側の APN が優先されます");
}
static void apn_edit(void)
{
    if (!app.input) {
        app.input = bCreateInputWidget("input", B_INPUT_MODE_URL, B_INPUT_FLAG_NONE);
        if (!app.input) { message("入力欄を作れません"); return; }
        app.editor = bCreateCard("bananui settings apn");
        bAddBox(app.editor->box, app.input->box);
        bTranslateCard(app.editor, 0, 60, 0); /* below the title bar */
    }
    g_autofree char *apn = defaults_get_apn(app.wroomd, NULL);
    if (!apn) { message("APN の設定形式を読み取れません"); return; }
    bSetInputText(app.input, apn);
    app.page = APN; message("");
    bFocusCard(app.wnd, app.editor);
    bFocusBox(app.wnd, app.editor, app.input->box);
}
static void apn_leave(gboolean keep)
{
    if (keep) {
        g_autofree char *text = bGetInputText(app.input);
        g_strstrip(text);
        GError *error = NULL;
        if (!defaults_set_apn(app.wroomd, text, &error)) {
            message(g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_INVAL) ?
                "APN は半角英数字・点・ハイフンの100文字以内です" :
                "保存できません。設定ファイルを確認してください");
            g_clear_error(&error);
            return;
        }
        message("保存しました。通信サービスの再起動後に反映されます");
    }
    bUnfocusCard(app.wnd, app.editor);
    app.page = CELLULAR; app.selected = 1;
    if (!keep) message("");
}
static char *time_label(int seconds)
{
    if (!seconds) return g_strdup("しない");
    if (seconds % 60 == 0) return g_strdup_printf("%d 分", seconds / 60);
    return g_strdup_printf("%d 秒", seconds);
}
static const char *time_key(enum Page page)
{
    return page == DIM ? "dim-after" : page == BLANK ? "blank-after" :
        page == SLEEP_LID ? "suspend-on-close" : "suspend-after-blank";
}
static int current_time(enum Page page)
{
    return integer(app.shell, "power", time_key(page),
        page == DIM ? 15 : page == BLANK ? 30 : page == SLEEP_LID ? 10 : 60);
}
static void time_row(const char *label, enum Page page)
{
    g_autofree char *value = time_label(current_time(page));
    row("%s\n%s", label, value);
}
/* shell.ini [input] default: the mode ordinary text fields start in (the shell's default
 * is hiragana). */
static const char *const input_modes[] = {"hiragana", "alphabet"};
static const char *const input_mode_labels[] = {"ひらがな", "英字"};
static int input_mode(void)
{
    g_autofree char *v = string(app.shell, "input", "default");
    return g_str_equal(g_strstrip(v), "alphabet");
}
static void wifi_rows(void)
{
    const char *iface = env_path("BANANUI_WIFI_IFACE", "wlan0");
    g_autofree char *base = g_build_filename("/sys/class/net", iface, NULL);
    g_autofree char *state = read_value(base, "operstate");
    row("接続状態　%s", g_str_equal(state, "up") ? "接続中" : g_str_equal(state, "down") ? "未接続" : "不明");
    struct ifaddrs *addresses = NULL;
    gboolean found = FALSE;
    if (getifaddrs(&addresses) == 0) {
        for (struct ifaddrs *a = addresses; a; a = a->ifa_next) {
            if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && g_str_equal(a->ifa_name, iface)) {
                char addr[INET_ADDRSTRLEN];
                if (inet_ntop(AF_INET, &((struct sockaddr_in *)a->ifa_addr)->sin_addr, addr, sizeof addr)) {
                    row("IPv4　%s", addr); found = TRUE;
                }
            }
        }
        freeifaddrs(addresses);
    }
    if (!found) row("IPv4　未取得");
    row("ネットワーク名　取得できません");
}
typedef struct { const char *id, *title; enum Page page; PluginPage *plugin; } HomePage;
typedef struct { PluginPage *page; int selected; } PluginFrame;
static const HomePage builtins[] = {
    {"display","画面とスリープ",DISPLAY,NULL}, {"standby","待受画面",STANDBY,NULL},
    {"volume","音量",VOLUME,NULL}, {"manner","マナーモード",MANNER,NULL},
    {"keys","キー割り当て",KEYS,NULL}, {"input","文字入力",INPUT,NULL},
    {"battery","電池",BATTERY,NULL}, {"wifi","無線ＬＡＮ",WIFI,NULL},
    {"cellular","モバイルデータ",CELLULAR,NULL}, {"info","端末情報",INFO,NULL}
};
static void setup_home(void) {
    app.home_pages=g_ptr_array_new_with_free_func(g_free);
    const char *ids[G_N_ELEMENTS(builtins)+1];
    for (guint n=0;n<G_N_ELEMENTS(builtins);n++) ids[n]=builtins[n].id;
    ids[G_N_ELEMENTS(builtins)]=NULL;
    g_autoptr(GPtrArray) order=plugins_order(app.plugins,ids);
    for (guint n=0;n<order->len;n++) {
        const char *id=g_ptr_array_index(order,n); PluginPage *p=plugins_find(app.plugins,id);
        if (p) { HomePage *h=g_new0(HomePage,1); h->id=p->id; h->title=p->title; h->plugin=p; g_ptr_array_add(app.home_pages,h); }
        else for (guint j=0;j<G_N_ELEMENTS(builtins);j++) if (g_str_equal(id,builtins[j].id)) { g_ptr_array_add(app.home_pages,g_memdup2(&builtins[j],sizeof(HomePage))); break; }
    }
}
static char *plugin_path(PluginPage *p, PluginItem *i) {
    const char *name=i->file ? i->file : p->file;
    if (g_str_equal(name,"shell.ini")) return g_strdup(app.shell);
    if (g_str_equal(name,"home.ini")) return g_strdup(app.home);
    char *user=g_build_filename(g_get_user_config_dir(),"bananui",name,NULL);
    if (g_file_test(user,G_FILE_TEST_EXISTS)) return user;
    g_free(user); return g_build_filename("/etc/bananui",name,NULL);
}
static char *plugin_value(PluginPage *p, PluginItem *i) {
    g_autofree char *path=plugin_path(p,i); char *v=string(path,i->section ? i->section : p->section,i->key);
    if (!*v && i->def) { g_free(v); v=g_strdup(i->def); } return v;
}
static void plugin_options(PluginItem *i) {
    g_ptr_array_set_size(app.values,0); g_ptr_array_set_size(app.labels,0);
    if (g_str_equal(i->type,"choice")) {
        g_auto(GStrv) choices=g_strsplit(i->choices,";",-1);
        for (int n=0;choices[n] && *choices[n];n++) { char *colon=strchr(choices[n],':'); *colon=0; g_ptr_array_add(app.values,g_strdup(choices[n])); g_ptr_array_add(app.labels,g_strdup(colon+1)); }
    } else if (g_str_equal(i->type,"file")) {
        glob_t matches={0}; if (glob(i->glob,0,NULL,&matches)==0) for (size_t n=0;n<matches.gl_pathc;n++) { g_ptr_array_add(app.values,g_strdup(matches.gl_pathv[n])); g_ptr_array_add(app.labels,g_path_get_basename(matches.gl_pathv[n])); } globfree(&matches);
    } else if (g_str_equal(i->type,"number")) {
        for (gint64 n=i->min;n<=i->max;n+=i->step) { g_ptr_array_add(app.values,g_strdup_printf("%" G_GINT64_FORMAT,n)); g_ptr_array_add(app.labels,g_strdup_printf("%" G_GINT64_FORMAT "%s",n,i->unit ? i->unit : "")); }
    }
}
static void plugin_row(PluginItem *i) {
    if (g_str_equal(i->type,"page")) {
        PluginPage *child=plugins_find(app.plugins,i->target);
        if (child && child->items->len==1) { PluginItem *v=g_ptr_array_index(child->items,0); if (v->key) { g_autofree char *value=plugin_value(child,v); plugin_options(v); const char *label=value; for (guint n=0;n<app.values->len;n++) if (g_str_equal(value,g_ptr_array_index(app.values,n))) label=g_ptr_array_index(app.labels,n); row("%s\n%s",i->label,label); return; } }
        row("%s",i->label); return;
    }
    if (!i->key) { row("%s",i->label); return; }
    g_autofree char *value=plugin_value(app.plugin,i); const char *label=value;
    if (g_str_equal(i->type,"toggle")) label=g_str_equal(value,"true") ? "オン" : "オフ";
    else { plugin_options(i); for (guint n=0;n<app.values->len;n++) if (g_str_equal(value,g_ptr_array_index(app.values,n))) label=g_ptr_array_index(app.labels,n); }
    row("%s\n%s",i->label,label);
}
static void plugin_activate(int n) {
    PluginItem *i=g_ptr_array_index(app.plugin->items,n);
    if (g_str_equal(i->type,"page")) { PluginPage *p=plugins_find(app.plugins,i->target); if (!p) return; PluginFrame *f=g_new(PluginFrame,1); f->page=app.plugin; f->selected=n; g_ptr_array_add(app.plugin_stack,f); app.plugin=p; app.selected=0; message(""); if (p->items->len==1) { PluginItem *single=g_ptr_array_index(p->items,0); if (g_str_equal(single->type,"choice") || g_str_equal(single->type,"file") || g_str_equal(single->type,"number")) { app.plugin_item=single; app.key=0; plugin_options(single); app.page=PLUGIN_CHOICE; } } }
    else if (g_str_equal(i->type,"launch")) { g_auto(GStrv) argv=NULL; g_autoptr(GError) error=NULL; if (!g_shell_parse_argv(i->exec,NULL,&argv,&error) || !g_spawn_async(NULL,argv,NULL,G_SPAWN_SEARCH_PATH,NULL,NULL,NULL,&error)) message("起動できません"); }
    else if (g_str_equal(i->type,"toggle")) { g_autofree char *path=plugin_path(app.plugin,i); g_autofree char *v=plugin_value(app.plugin,i); if (save(path,i->section ? i->section : app.plugin->section,i->key,g_str_equal(v,"true") ? "false" : "true") && i->message) message(i->message); }
    else { app.plugin_item=i; app.key=n; plugin_options(i); app.page=PLUGIN_CHOICE; app.selected=0; message(""); }
}
static void refresh(void)
{
    g_ptr_array_set_size(app.rows, 0);
    switch (app.page) {
    case HOME:
        for (guint i=0; i<app.home_pages->len; i++) { HomePage *h=g_ptr_array_index(app.home_pages,i); row("%s",h->title); } break;
    case DISPLAY:
        row("明るさ");
        { g_autofree char *v = current_scale(); const char *label = scale_label(v);
          if (label) row("表示サイズ\n%s", label); else row("表示サイズ\n%s 倍", v); }
        time_row("暗くするまで", DIM);
        time_row("消灯するまで", BLANK);
        time_row("消灯後にスリープ", SLEEP_IDLE);
        time_row("閉じたらスリープ", SLEEP_LID);
        break;
    case SLEEP_LID: case SLEEP_IDLE: case DIM: case BLANK: {
        const int *choices = app.page == SLEEP_LID ? lid_times : app.page == SLEEP_IDLE ? idle_times : times;
        guint count = app.page == SLEEP_LID ? G_N_ELEMENTS(lid_times) : app.page == SLEEP_IDLE ? G_N_ELEMENTS(idle_times) : G_N_ELEMENTS(times);
        for (guint i = 0; i < count; i++) {
            g_autofree char *label = time_label(choices[i]);
            row("%s%s", label, choices[i] == current_time(app.page) ? "　✓" : "");
        } break;
    }
    case SCALE: {
        g_autofree char *v = current_scale();
        for (guint i = 0; i < G_N_ELEMENTS(scales); i++)
            row("%s%s", scale_labels[i], g_ascii_strtod(v, NULL) == g_ascii_strtod(scales[i], NULL) ? "　✓" : "");
        break;
    }
    case MANNER: {
        g_autoptr(GVariant) value = feedback_available() ? g_dbus_proxy_get_cached_property(app.feedback, "Profile") : NULL;
        int current = value && g_variant_is_of_type(value, G_VARIANT_TYPE_STRING) ? manner_index(g_variant_get_string(value, NULL)) : -1;
        for (int i = 0; i < MANNER_COUNT; i++)
            row("%s%s\n%s", manner_label(i), i == current ? "　✓" : "", manner_description(i));
        break;
    }
    case PLUGIN:
        for (guint i=0; i<app.plugin->items->len; i++) plugin_row(g_ptr_array_index(app.plugin->items,i));
        break;
    case PLUGIN_CHOICE: {
        g_autofree char *v = plugin_value(app.plugin, app.plugin_item);
        for (guint i=0; i<app.values->len; i++) row("%s%s", (char*)g_ptr_array_index(app.labels,i), g_str_equal(v,g_ptr_array_index(app.values,i)) ? "　✓" : "");
        break;
    }
    case INPUT:
        for (guint i = 0; i < G_N_ELEMENTS(input_modes); i++)
            row("%s%s", input_mode_labels[i], (int)i == input_mode() ? "　✓" : "");
        break;
    case STANDBY:
        for (guint i = 0; i < G_N_ELEMENTS(standby_switches); i++)
            row("%s\n%s", standby_switches[i].label, standby_switch(i) ? "表示する" : "表示しない");
        row("時計の秒\n%s", standby_seconds() ? "表示する" : "表示しない");
        break;
    case BRIGHTNESS: brightness_rows(); break;
    case VOLUME: {
        static const char *const labels[] = {"全体の音量", "メディア", "着信音・通知"};
        for (int i = 0; i < 3; i++) {
            int n = audio_level(app.audio, i);
            if (n == 0) row("%s\n消音", labels[i]);
            else row("%s\n%d / 10", labels[i], n);
        }
        GKeyFile *file = load(app.audio);
        gboolean muted = g_key_file_get_boolean(file, "volume", "muted", NULL);
        g_key_file_unref(file);
        row("ミュート\n%s", muted ? "入" : "切"); break;
    }
    case KEYS:
        for (int i = 0; i < 4; i++) {
            g_autofree char *value = shortcut(i); g_autofree char *label = action_name(value);
            row("%s\n%s", key_labels[i], label);
        } break;
    case ACTIONS:
        row("ホーム"); row("アプリ切替"); row("何もしない");
        for (guint i = 0; i < app.apps->len; i++) row("%s", g_app_info_get_display_name(g_ptr_array_index(app.apps, i)));
        break;
    case BATTERY: battery_rows(TRUE); break;
    case WIFI: wifi_rows(); break;
    case CELLULAR: cellular_rows(); break;
    case APN: break;
    case INFO: {
        struct utsname u; struct statvfs fs; struct sysinfo info;
        if (uname(&u) == 0) row("カーネル\n%s", u.release);
        else row("カーネル　取得できません");
        if (sysinfo(&info) == 0) {
            long s = MAX(0L, info.uptime);
            row("起動からの時間\n%ld 日 %ld 時間 %ld 分", s / 86400, s / 3600 % 24, s / 60 % 60);
        } else row("起動からの時間　取得できません");
        battery_rows(FALSE);
        if (statvfs("/", &fs) == 0) row("空き容量（/）\n%.1f GiB", (double)fs.f_bavail * fs.f_frsize / (1024.0 * 1024 * 1024));
        else row("空き容量　取得できません");
        break;
    }
    }
    app.selected = CLAMP(app.selected, 0, MAX(0, (int)app.rows->len - 1));
    bRequestFrame(app.wnd);
}
static void set_brightness(int percent)
{
    g_autofree char *control = g_build_filename(g_get_user_runtime_dir(), "brightness.control.lock", NULL);
    int lock = open(control, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock < 0 || flock(lock, LOCK_EX) < 0) {
        if (lock >= 0) close(lock);
        message("明るさを変更できません"); return;
    }
    const char *root = env_path("BANANUI_BACKLIGHT_DIR", "/sys/class/backlight");
    GDir *dir = g_dir_open(root, 0, NULL);
    const char *name; gboolean changed = FALSE, failed = FALSE;
    g_autofree char *journal = g_build_filename(g_get_user_runtime_dir(), "brightness.orig", NULL);
    while (dir && (name = g_dir_read_name(dir))) {
        g_autofree char *base = g_build_filename(root, name, NULL);
        g_autofree char *max = read_value(base, "max_brightness");
        g_autofree char *path = g_build_filename(base, "brightness", NULL);
        int n = atoi(max);
        if (n <= 0) continue;
        g_autofree char *value = g_strdup_printf("%d", MAX(1, (int)((gint64)n * percent / 100)));
        GKeyFile *file = load(journal);
        gboolean pending = g_key_file_has_key(file, "brightness", path, NULL);
        g_key_file_unref(file);
        /* Update recovery data before sysfs; the shell reloads it before restoring. */
        if (pending && !ini_set(journal, "brightness", path, value, NULL)) { failed = TRUE; continue; }
        FILE *out = fopen(path, "w");
        gboolean ok = out && fputs(value, out) >= 0;
        if (out && fclose(out) != 0) ok = FALSE;
        if (ok) changed = TRUE; else failed = TRUE;
    }
    if (dir) g_dir_close(dir);
    close(lock);
    message(changed && !failed ? "明るさを変更しました" : "明るさを変更できません");
}
static gboolean feedback_available(void)
{
    g_autofree char *owner = app.feedback ? g_dbus_proxy_get_name_owner(app.feedback) : NULL;
    return owner != NULL;
}
static void feedback_update(void)
{
    if (app.page != MANNER) return;
    if (app.feedback_loading) message("接続中です");
    else if (!feedback_available()) message("通知サービスに接続できません");
    else {
        g_autoptr(GVariant) value = g_dbus_proxy_get_cached_property(app.feedback, "Profile");
        if (!value || !g_variant_is_of_type(value, G_VARIANT_TYPE_STRING) || manner_index(g_variant_get_string(value, NULL)) < 0)
            message("現在の設定を取得できません");
        else message("");
    }
    refresh();
}
static void feedback_changed(GDBusProxy *proxy, GVariant *changed, const char *const *invalidated, gpointer data)
{
    feedback_update();
}
static void feedback_owner_changed(GObject *proxy, GParamSpec *pspec, gpointer data)
{
    feedback_update();
}
static void feedback_ready(GObject *source, GAsyncResult *result, gpointer data)
{
    GError *error = NULL;
    app.feedback = g_dbus_proxy_new_for_bus_finish(result, &error);
    app.feedback_loading = FALSE;
    if (app.feedback) {
        g_dbus_proxy_set_default_timeout(app.feedback, 2000);
        g_signal_connect(app.feedback, "g-properties-changed", G_CALLBACK(feedback_changed), NULL);
        g_signal_connect(app.feedback, "notify::g-name-owner", G_CALLBACK(feedback_owner_changed), NULL);
    }
    g_clear_error(&error);
    feedback_update();
}
static void feedback_set_done(GObject *source, GAsyncResult *result, gpointer data)
{
    GError *error = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    app.feedback_setting = FALSE;
    if (app.page == MANNER) {
        if (!reply) { message("設定を変更できません。通知サービスを確認してください"); refresh(); }
        else feedback_update();
    }
    g_clear_error(&error);
}
static void feedback_set(int index)
{
    if (!feedback_available() || app.feedback_setting) return;
    app.feedback_setting = TRUE;
    message("変更中です");
    g_dbus_connection_call(g_dbus_proxy_get_connection(app.feedback), "org.sigxcpu.Feedback",
        "/org/sigxcpu/Feedback", "org.freedesktop.DBus.Properties", "Set",
        g_variant_new("(ssv)", "org.sigxcpu.Feedback", "Profile", g_variant_new_string(manner_value(index))),
        NULL, G_DBUS_CALL_FLAGS_NONE, 2000, NULL, feedback_set_done, NULL);
}
static void open_page(enum Page page)
{
    app.page = page; app.selected = 0; message(""); refresh();
    if (page == MANNER) feedback_update();
}
static int keydown(void *param, void *data)
{
    bKeyEvent *event = param;
    xkb_keysym_t sym = event->sym;
    if (sym == BANANUI_KEY_EndCall) { g_main_loop_quit(app.loop); return 0; }
    if (app.page == APN) {
        if (event->is_repeat && sym == XKB_KEY_Return) return 0;
        if (!app.input->active && sym == XKB_KEY_Return) {
            bFocusBox(app.wnd, app.editor, app.input->box);
            bRequestFrame(app.wnd); return 0;
        }
        if (!app.input->active && (sym == BANANUI_KEY_SoftLeft || sym == XKB_KEY_F1)) apn_leave(TRUE);
        else if (sym == XKB_KEY_Escape || sym == BANANUI_KEY_SoftRight || sym == XKB_KEY_F2 ||
                 (!app.input->active && sym == BANANUI_KEY_Back)) apn_leave(FALSE);
        else return 1;
        refresh(); bRequestFrame(app.wnd);
        return 0;
    }
    if (sym == BANANUI_KEY_Back || sym == XKB_KEY_Escape) {
        if (app.page == HOME) g_main_loop_quit(app.loop);
        else if (app.page == ACTIONS) { open_page(KEYS); app.selected = app.key; }
        else if (app.page == BRIGHTNESS || app.page == SCALE || app.page == DIM || app.page == BLANK) { int n = app.page == SCALE ? 1 : app.page == DIM ? 2 : app.page == BLANK ? 3 : 0; open_page(DISPLAY); app.selected = n; }
        else if (app.page == SLEEP_LID || app.page == SLEEP_IDLE) { int n = app.page == SLEEP_IDLE ? 4 : 5; open_page(DISPLAY); app.selected = n; }
        else if (app.page == PLUGIN_CHOICE) { app.page=PLUGIN; app.selected=app.key; if (app.plugin_stack->len && app.plugin->items->len == 1) { PluginFrame *f=g_ptr_array_steal_index(app.plugin_stack,app.plugin_stack->len-1); app.plugin=f->page; app.selected=f->selected; g_free(f); } message(""); }
        else if (app.page == PLUGIN && app.plugin_stack->len) { PluginFrame *f=g_ptr_array_steal_index(app.plugin_stack,app.plugin_stack->len-1); app.plugin=f->page; app.selected=f->selected; g_free(f); message(""); }
        else { int n = app.parent_selected; open_page(HOME); app.selected = n; }
    } else if (sym == XKB_KEY_Up) app.selected = MAX(0, app.selected - 1);
    else if (sym == XKB_KEY_Down) app.selected = MIN(MAX(0, (int)app.rows->len - 1), app.selected + 1);
    else if (sym == XKB_KEY_Return || sym == XKB_KEY_Left || sym == XKB_KEY_Right) {
        int n = app.selected;
        if (app.page == HOME && sym == XKB_KEY_Return) {
            HomePage *h=g_ptr_array_index(app.home_pages,n); app.parent_selected = n; app.plugin=h->plugin; open_page(h->plugin ? PLUGIN : h->page);
        } else if (app.page == DISPLAY && sym == XKB_KEY_Return) {
            static const enum Page pages[] = {BRIGHTNESS, SCALE, DIM, BLANK, SLEEP_IDLE, SLEEP_LID};
            open_page(pages[n]);
        }
        else if (app.page == MANNER && sym == XKB_KEY_Return) feedback_set(n);
        else if (app.page == INPUT && sym == XKB_KEY_Return) {
            if (save(app.shell, "input", "default", input_modes[n])) message("次に入力欄を開いたときから反映します");
        }
        else if (app.page == STANDBY && sym == XKB_KEY_Return) {
            gboolean ok;
            if (n < (int)STANDBY_SECONDS)
                ok = save(app.home, "home", standby_switches[n].key, standby_switch(n) ? "false" : "true");
            else
                ok = save(app.home, "home", "clock-format", standby_seconds() ? "%H:%M" : "%H:%M:%S");
            if (ok) message("待受に反映しました");
        }
        else if (app.page == PLUGIN && sym == XKB_KEY_Return && n < (int)app.plugin->items->len) plugin_activate(n);
        else if (app.page == PLUGIN_CHOICE && sym == XKB_KEY_Return && n < (int)app.values->len) {
            g_autofree char *path=plugin_path(app.plugin,app.plugin_item);
            const char *section=app.plugin_item->section ? app.plugin_item->section : app.plugin->section;
            if (save(path,section,app.plugin_item->key,g_ptr_array_index(app.values,n))) {
                app.page=PLUGIN; app.selected=app.key;
                if (app.plugin_stack->len && app.plugin->items->len == 1) { PluginFrame *f=g_ptr_array_steal_index(app.plugin_stack,app.plugin_stack->len-1); app.plugin=f->page; app.selected=f->selected; g_free(f); }
                if (app.plugin_item->message) message(app.plugin_item->message);
            }
        }
        else if (app.page == SCALE && sym == XKB_KEY_Return) {
            g_autofree char *v = current_scale();
            if (g_ascii_strtod(v, NULL) == g_ascii_strtod(scales[n], NULL)) message("いまの大きさです");
            else if (save(app.system_shell, "display", "scale", scales[n])) {
                message("画面を再起動して反映します");
                g_timeout_add(500, restart_ui, NULL);
            }
        }
        else if (app.page == CELLULAR && sym == XKB_KEY_Return) {
            if (n == 0) {
                gboolean on = !boolean(app.shell, "cellular", "data");
                if (save(app.shell, "cellular", "data", on ? "true" : "false"))
                    message(on ? (boolean(app.shell, "radio", "airplane") ? "機内モードを切ると接続します" : "接続を始めます") : "切断しました");
            } else if (n == 1) apn_edit();
            else if (n == 4) {
                gboolean on = !boolean(app.shell, "radio", "airplane");
                if (save(app.shell, "radio", "airplane", on ? "true" : "false"))
                    message(on ? "機内モードにしました" : "機内モードを切りました");
            }
        }
        else if ((app.page == SLEEP_LID || app.page == SLEEP_IDLE) && sym == XKB_KEY_Return) {
            gboolean lid = app.page == SLEEP_LID;
            g_autofree char *v = g_strdup_printf("%d", lid ? lid_times[n] : idle_times[n]);
            if (save(app.shell, "power", time_key(app.page), v)) { app.page = DISPLAY; app.selected = lid ? 5 : 4; }
        }
        else if (app.page == BRIGHTNESS && sym == XKB_KEY_Return && n > 0) set_brightness(n * 10);
        else if ((app.page == DIM || app.page == BLANK) && sym == XKB_KEY_Return) {
            g_autofree char *v = g_strdup_printf("%d", times[n]);
            if (save(app.shell, "power", app.page == DIM ? "dim-after" : "blank-after", v)) { app.selected = app.page == DIM ? 2 : 3; app.page = DISPLAY; }
        } else if (app.page == VOLUME && (n == 3 || sym != XKB_KEY_Return)) {
            int value;
            if (n == 3) {
                GKeyFile *file = load(app.audio);
                value = !g_key_file_get_boolean(file, "volume", "muted", NULL);
                g_key_file_unref(file);
            } else {
                int current = audio_level(app.audio, n);
                value = CLAMP(current + (sym == XKB_KEY_Left ? -1 : 1), 0, 10);
                if (value == current) {
                    if (app.preview.timer && app.preview.row == n) {
                        GKeyFile *file = load(app.audio);
                        gboolean muted = g_key_file_get_boolean(file, "volume", "muted", NULL);
                        g_key_file_unref(file);
                        preview_schedule(&app.preview, n, value, muted);
                    }
                    bRequestFrame(app.wnd); return 0;
                }
            }
            GError *error = NULL;
            if (audio_save(app.audio, n, value, &error)) {
                message(audio_send(env_path("BANANUI_AUDIO_REQUEST", "/run/bananui/audio-request"), n, value)
                    ? "音量を変更しました" : "次回起動時に反映");
                GKeyFile *file = load(app.audio);
                gboolean muted = g_key_file_get_boolean(file, "volume", "muted", NULL);
                g_key_file_unref(file);
                preview_schedule(&app.preview, n, value, muted);
            } else { message("保存できません。設定ファイルを確認してください"); g_clear_error(&error); }
        } else if (app.page == KEYS && sym == XKB_KEY_Return) { app.key = n; open_page(ACTIONS); }
        else if (app.page == ACTIONS && sym == XKB_KEY_Return) {
            static const char *const fixed[] = { "home", "switcher", "none" };
            g_autofree char *value = n < 3 ? g_strdup(fixed[n]) :
                g_strconcat("launch:", g_app_info_get_id(g_ptr_array_index(app.apps, n - 3)), NULL);
            if (save(app.shell, "shortcuts", key_names[app.key], value)) { app.page = KEYS; app.selected = app.key; }
        }
        refresh();
    }
    bRequestFrame(app.wnd);
    return 0;
}
static int render(void *param, void *data)
{
    static const char *const titles[] = {"設定", "画面とスリープ", "明るさ", "暗くするまで", "消灯するまで", "音量", "キー割り当て", "割り当てる動作", "電池", "無線ＬＡＮ", "端末情報", "閉じたらスリープ", "消灯後にスリープ", "表示サイズ", "モバイルデータ", "APN", "マナーモード", "", "", "待受画面", "文字入力"};
    gboolean system_bar = bSetSystemSoftkeys(app.wnd, app.page == APN && !app.input->active ? "保存" : "", app.page == APN ? "取消" : "", "", "");
    if (app.page == APN) {
        ui_background(app.wnd, titles[app.page], system_bar ? "" : app.input->active ? "決定：確定／入力終了　右：取消" : "左：保存  決定：再編集\n右：取消");
        cairo_set_source_rgb(app.wnd->renderer, .8, .9, .96);
        ui_text(app.wnd->renderer, "半角英数字・点・ハイフン\n100文字以内（空欄で未設定）", 10, 145, app.wnd->width - 20, 13);
        ui_text(app.wnd->renderer, "数字キー：文字入力\n＃：入力モード切替", 10, 190, app.wnd->width - 20, 13);
        ui_text(app.wnd->renderer, "クリア：削除／長押し：文節削除\n←→：文字カーソル移動", 10, 235, app.wnd->width - 20, 13);
        ui_text(app.wnd->renderer, "通信サービスの再起動後に反映", 10, 280, app.wnd->width - 20, 13);
        if (app.status && *app.status) ui_text(app.wnd->renderer, app.status, 10, 320, app.wnd->width - 20, 13);
        bRenderCard(app.wnd, app.editor);
        return 1;
    }
    /* Up/Down, Enter and Back need no help; only what a page does differently. */
    g_autofree char *note = NULL;
    if (app.page == DIM || app.page == BLANK || app.page == SLEEP_IDLE || app.page == SLEEP_LID) {
        g_autofree char *value = time_label(current_time(app.page));
        note = g_strdup_printf("現在：%s\n%s", value,
            app.page == SLEEP_IDLE ? "消灯してからの時間" :
            app.page == SLEEP_LID ? "閉じてからの時間" : "無操作になってからの時間");
    } else if (app.page == INPUT) {
        note = g_strdup("入力欄を開いたときの文字種\nURL・メール・数字などの欄は除く");
    } else if (app.page == STANDBY) {
        note = g_strdup("時計の秒：毎秒描き直すので\n電池の減りが少し早くなります");
    } else if (app.page == PLUGIN || app.page == PLUGIN_CHOICE) {
        note = g_strdup(app.page == PLUGIN_CHOICE ? app.plugin_item->note : app.plugin->note);
    } else if (app.page == SCALE) {
        g_autofree char *value = current_scale();
        note = g_strdup_printf("設定値：%s 倍\n決定すると画面を再起動します", value);
    }
    double bottom = ui_background(app.wnd, app.page == PLUGIN ? app.plugin->title : app.page == PLUGIN_CHOICE ? app.plugin_item->label : titles[app.page], note ? note : app.page == VOLUME && !system_bar ? "←→：変更" : "");
    if (app.status && *app.status) {
        cairo_t *cr = app.wnd->renderer;
        int h = ui_text_height(cr, app.status, app.wnd->width - 20, 12, FALSE);
        bottom -= h + 6;
        cairo_set_source_rgb(cr, .65, .86, .9);
        ui_text(cr, app.status, 10, bottom + 2, app.wnd->width - 20, 12);
    }
    ui_list(app.wnd, app.rows, app.selected, 48, bottom);
    return 1;
}
/* The shell asks the window to close (EndCall ends the app): quit at once. */
static int close_requested(void *param, void *data)
{
    g_main_loop_quit(app.loop);
    return 1;
}
static gboolean tick(gpointer data)
{
    if (app.page == BATTERY || app.page == WIFI || app.page == INFO || app.page == CELLULAR) refresh();
    return G_SOURCE_CONTINUE;
}
static gboolean stop(gpointer data) { g_main_loop_quit(app.loop); return G_SOURCE_REMOVE; }
static gint compare_apps(gconstpointer a, gconstpointer b)
{
    return g_utf8_collate(g_app_info_get_display_name(*(GAppInfo *const *)a), g_app_info_get_display_name(*(GAppInfo *const *)b));
}
int main(int argc, char **argv)
{
    if (argc == 3 && g_str_equal(argv[1], "--volume-preview")) return preview_child(argv[2]);
    preview_init(&app.preview);
    signal(SIGPIPE, SIG_IGN);
    app.loop = g_main_loop_new(NULL, FALSE);
    app.rows = g_ptr_array_new_with_free_func(g_free);
    app.apps = g_ptr_array_new_with_free_func(g_object_unref);
    GList *apps = g_app_info_get_all();
    for (GList *it = apps; it; it = it->next)
        if (g_app_info_should_show(it->data) && g_app_info_get_id(it->data)) g_ptr_array_add(app.apps, g_object_ref(it->data));
    g_list_free_full(apps, g_object_unref);
    g_ptr_array_sort(app.apps, compare_apps);
    char *user = g_build_filename(g_get_user_config_dir(), "bananui", "shell.ini", NULL);
    app.system_shell = g_strdup(env_path("BANANUI_SYSTEM_SHELL_CONFIG", "/etc/bananui/shell.ini"));
    app.shell = g_file_test(user, G_FILE_TEST_EXISTS) ? user : g_strdup(app.system_shell);
    if (app.shell != user) g_free(user);
    app.wroomd = g_strdup(env_path("BANANUI_WROOMD_CONFIG", "/etc/default/wroomd"));
    app.audio = g_strdup(env_path("BANANUI_AUDIO_CONFIG", "/etc/bananui/audio.ini"));
    /* The standby uses the user's home.ini when there is one, as the shell does. */
    char *home = g_build_filename(g_get_user_config_dir(), "bananui", "home.ini", NULL);
    if (g_file_test(home, G_FILE_TEST_EXISTS)) app.home = home;
    else { g_free(home); app.home = g_strdup(env_path("BANANUI_HOME_CONFIG", "/etc/bananui/home.ini")); }
    app.plugins = plugins_load(g_get_system_data_dirs());
    setup_home();
    app.plugin_stack = g_ptr_array_new_with_free_func(g_free);
    app.values = g_ptr_array_new_with_free_func(g_free); app.labels = g_ptr_array_new_with_free_func(g_free);
    app.wnd = bCreateWindow("設定", "bananui-settings");
    if (!app.wnd) return 1;
    bRegisterEventHandler(&app.wnd->keydown, keydown, NULL);
    bRegisterEventHandler(&app.wnd->redraw, render, NULL);
    bRegisterEventHandler(&app.wnd->closereq, close_requested, NULL);
    guint timer = g_timeout_add_seconds(3, tick, NULL);
    g_unix_signal_add(SIGTERM, stop, NULL); g_unix_signal_add(SIGINT, stop, NULL);
    app.feedback_loading = TRUE;
    g_dbus_proxy_new_for_bus(G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_NONE, NULL,
        "org.sigxcpu.Feedback", "/org/sigxcpu/Feedback", "org.sigxcpu.Feedback",
        NULL, feedback_ready, NULL);
    open_page(HOME); g_main_loop_run(app.loop);
    preview_cancel(&app.preview); g_free(app.preview.executable);
    g_source_remove(timer); g_clear_object(&app.feedback); bDestroyWindow(app.wnd);
    g_main_loop_unref(app.loop); g_ptr_array_unref(app.rows); g_ptr_array_unref(app.apps);
    g_ptr_array_unref(app.home_pages); g_ptr_array_unref(app.plugin_stack); g_ptr_array_unref(app.values); g_ptr_array_unref(app.labels); g_ptr_array_unref(app.plugins);
    g_free(app.shell); g_free(app.system_shell); g_free(app.wroomd); g_free(app.audio); g_free(app.status); g_free(app.home);
    return 0;
}
