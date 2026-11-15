/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "store.h"
#include <glib-unix.h>
#include <time.h>
#include <unistd.h>
#define SERVICE "de.abscue.obp.Wroomd"
#define ROOT "/de/abscue/obp/Wroomd"
#define CALL SERVICE ".Call"
typedef struct { CallRecord record; gint64 active; gboolean answered; } Tracked;
static GHashTable *calls;
static GQueue pending = G_QUEUE_INIT;
static GMainLoop *loop;
static gint64 boot_seconds(void)
{
    struct timespec ts; clock_gettime(CLOCK_BOOTTIME, &ts); return ts.tv_sec;
}
static void tracked_free(Tracked *t)
{
    g_free(t->record.id); g_free(t->record.number); g_free(t->record.direction); g_free(t);
}
static void flush(void)
{
    while (!g_queue_is_empty(&pending)) {
        CallRecord *r = g_queue_peek_head(&pending);
        GError *e = NULL;
        if (!history_append(r, &e)) {
            g_printerr("通話履歴を保存できません。保存領域とファイル形式を確認してください\n");
            g_clear_error(&e); return;
        }
        record_free(g_queue_pop_head(&pending));
    }
}
static char *property(GDBusProxy *proxy, const char *name)
{
    g_autoptr(GVariant) v = g_dbus_proxy_get_cached_property(proxy, name);
    return v && g_variant_is_of_type(v, G_VARIANT_TYPE_STRING) ? g_variant_dup_string(v, NULL) : g_strdup("");
}
static void observe(GDBusProxy *proxy)
{
    const char *path = g_dbus_proxy_get_object_path(proxy);
    Tracked *t = g_hash_table_lookup(calls, path);
    if (!t) {
        t = g_new0(Tracked, 1); t->record.id = g_uuid_string_random();
        t->record.started = g_get_real_time() / G_USEC_PER_SEC;
        g_hash_table_insert(calls, g_strdup(path), t);
    }
    g_free(t->record.number); t->record.number = property(proxy, "Number");
    g_free(t->record.direction); t->record.direction = property(proxy, "Direction");
    g_autofree char *state = property(proxy, "State");
    if (!t->answered && (g_str_equal(state, "active") || g_str_equal(state, "hold"))) {
        t->answered = TRUE; t->active = boot_seconds();
    }
}
static void added(GDBusObjectManager *manager, GDBusObject *object, gpointer data)
{
    g_autoptr(GDBusInterface) iface = g_dbus_object_get_interface(object, CALL);
    if (iface) observe(G_DBUS_PROXY(iface));
}
static void changed(GDBusObjectManagerClient *manager, GDBusObjectProxy *object, GDBusProxy *proxy,
                    GVariant *properties, const char *const *invalidated, gpointer data)
{
    if (g_str_equal(g_dbus_proxy_get_interface_name(proxy), CALL)) { flush(); observe(proxy); }
}
static void removed(GDBusObjectManager *manager, GDBusObject *object, gpointer data)
{
    const char *path = g_dbus_object_get_object_path(object);
    Tracked *t = g_hash_table_lookup(calls, path);
    if (!t) return;
    g_autofree char *owner = g_dbus_object_manager_client_get_name_owner(G_DBUS_OBJECT_MANAGER_CLIENT(manager));
    if (owner && (g_str_equal(t->record.direction, "incoming") || g_str_equal(t->record.direction, "outgoing"))) {
        CallRecord *r = g_new0(CallRecord, 1);
        r->id = g_strdup(t->record.id); r->number = g_strdup(t->record.number);
        r->direction = g_strdup(g_str_equal(t->record.direction, "incoming") && !t->answered ? "missed" : t->record.direction);
        r->started = t->record.started; r->duration = t->answered ? MAX(0, boot_seconds() - t->active) : 0;
        g_queue_push_tail(&pending, r); flush();
    } else g_printerr("通話サービスが切断されたため、終了を確認できない通話があります\n");
    g_hash_table_remove(calls, path);
}
static gboolean stop(gpointer data) { g_main_loop_quit(loop); return G_SOURCE_REMOVE; }
int main(int argc, char **argv)
{
    if (argc > 2 || (argc == 2 && !g_str_equal(argv[1], "--session-bus"))) {
        g_printerr("使い方：kyf31-calllogd [--session-bus（試験専用）]\n"); return 2;
    }
    GError *error = NULL;
    int lock = store_lock("calllogd.lock", TRUE, &error);
    if (lock < 0) { g_printerr("履歴記録を開始できません。二重起動と保存領域を確認してください\n"); g_clear_error(&error); return 1; }
    calls = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)tracked_free);
    loop = g_main_loop_new(NULL, FALSE);
    GDBusObjectManager *manager = g_dbus_object_manager_client_new_for_bus_sync(
        argc == 2 ? G_BUS_TYPE_SESSION : G_BUS_TYPE_SYSTEM,
        G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_DO_NOT_AUTO_START, SERVICE, ROOT, NULL, NULL, NULL, NULL, &error);
    if (!manager) { g_printerr("通話サービスの監視を開始できません\n"); g_clear_error(&error); close(lock); return 1; }
    g_signal_connect(manager, "object-added", G_CALLBACK(added), NULL);
    g_signal_connect(manager, "object-removed", G_CALLBACK(removed), NULL);
    g_signal_connect(manager, "interface-proxy-properties-changed", G_CALLBACK(changed), NULL);
    GList *objects = g_dbus_object_manager_get_objects(manager);
    for (GList *l = objects; l; l = l->next) added(manager, l->data, NULL);
    g_list_free_full(objects, g_object_unref);
    g_unix_signal_add(SIGTERM, stop, NULL); g_unix_signal_add(SIGINT, stop, NULL);
    g_main_loop_run(loop); flush();
    gboolean failed = !g_queue_is_empty(&pending);
    g_queue_clear_full(&pending, (GDestroyNotify)record_free);
    g_object_unref(manager); g_hash_table_unref(calls); g_main_loop_unref(loop); close(lock);
    return failed ? 1 : 0;
}
