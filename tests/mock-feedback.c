#include <gio/gio.h>

static const char *profile;
static const char xml[] = "<node><interface name='org.sigxcpu.Feedback'>"
    "<property name='Profile' type='s' access='readwrite'/></interface></node>";
static GVariant *get_property(GDBusConnection *bus, const char *sender, const char *path,
                              const char *iface, const char *property, GError **error, gpointer data)
{
    return g_variant_new_string(profile);
}
static gboolean set_property(GDBusConnection *bus, const char *sender, const char *path,
                             const char *iface, const char *property, GVariant *value,
                             GError **error, gpointer data)
{
    const char *next = g_variant_get_string(value, NULL);
    if (!g_str_equal(next, "full") && !g_str_equal(next, "quiet") && !g_str_equal(next, "silent")) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid profile");
        return FALSE;
    }
    g_free((char *)profile); profile = g_strdup(next);
    GVariantBuilder changed;
    g_variant_builder_init(&changed, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&changed, "{sv}", "Profile", g_variant_new_string(profile));
    g_dbus_connection_emit_signal(bus, NULL, path, "org.freedesktop.DBus.Properties", "PropertiesChanged",
                                  g_variant_new("(sa{sv}as)", iface, &changed, NULL), NULL);
    return TRUE;
}
static void acquired(GDBusConnection *bus, const char *name, gpointer data)
{
    static const GDBusInterfaceVTable vtable = { .get_property = get_property, .set_property = set_property };
    GDBusNodeInfo *info = g_dbus_node_info_new_for_xml(xml, NULL);
    g_dbus_connection_register_object(bus, "/org/sigxcpu/Feedback", info->interfaces[0], &vtable, NULL, NULL, NULL);
    g_dbus_node_info_unref(info);
}
int main(void)
{
    profile = g_strdup(g_getenv("MOCK_FEEDBACK_PROFILE") ? g_getenv("MOCK_FEEDBACK_PROFILE") : "full");
    g_bus_own_name(G_BUS_TYPE_SESSION, "org.sigxcpu.Feedback", G_BUS_NAME_OWNER_FLAGS_NONE, acquired, NULL, NULL, NULL, NULL);
    g_main_loop_run(g_main_loop_new(NULL, FALSE));
    return 0;
}
