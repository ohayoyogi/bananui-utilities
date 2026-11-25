#pragma once
#include <glib.h>
typedef struct {
    char *id, *label, *type, *key, *choices, *def, *glob, *exec, *target, *file, *section, *note, *message, *unit;
    int min, max, step;
} PluginItem;
typedef struct {
    char *id, *title, *after, *file, *section, *note;
    gboolean nested;
    GPtrArray *items;
} PluginPage;
GPtrArray *plugins_load(const char *const *dirs);
PluginPage *plugins_find(GPtrArray *pages, const char *id);
GPtrArray *plugins_order(GPtrArray *pages, const char *const *builtins);
