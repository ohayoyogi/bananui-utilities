#include "plugins.h"
#include <string.h>
static void item_free(gpointer p) {
    PluginItem *i=p;
    g_free(i->id); g_free(i->label); g_free(i->type); g_free(i->key); g_free(i->choices); g_free(i->def); g_free(i->glob); g_free(i->exec); g_free(i->target); g_free(i->file); g_free(i->section); g_free(i->note); g_free(i->message); g_free(i->unit); g_free(i);
}
static void page_free(gpointer p) {
    PluginPage *v=p; g_free(v->id); g_free(v->title); g_free(v->after); g_free(v->file); g_free(v->section); g_free(v->note); g_ptr_array_unref(v->items); g_free(v);
}
PluginPage *plugins_find(GPtrArray *pages, const char *id) {
    for (guint n=0; n<pages->len; n++) { PluginPage *p=g_ptr_array_index(pages,n); if (g_strcmp0(p->id,id)==0) return p; } return NULL;
}
static char *get(GKeyFile *k, const char *g, const char *key) { return g_key_file_get_string(k,g,key,NULL); }
static gboolean valid_name(const char *s) { return s && *s && !strchr(s,'/') && !strstr(s,".."); }
static gboolean parse_file(GPtrArray *pages, const char *path) {
    g_autoptr(GKeyFile) k=g_key_file_new(); g_autoptr(GError) error=NULL;
    if (!g_key_file_load_from_file(k,path,G_KEY_FILE_NONE,&error)) { g_printerr("settings.d: %s: %s\n",path,error->message); return FALSE; }
    g_autoptr(GPtrArray) parsed=g_ptr_array_new_with_free_func(page_free);
    gsize count=0; g_auto(GStrv) groups=g_key_file_get_groups(k,&count);
    for (gsize n=0;n<count;n++) {
        const char *g=groups[n]; if (!g_str_equal(g,"page") && !g_str_has_prefix(g,"page:")) continue;
        PluginPage *p=g_new0(PluginPage,1); p->items=g_ptr_array_new_with_free_func(item_free);
        p->id=get(k,g,"id"); if (!p->id && g_str_has_prefix(g,"page:")) p->id=g_strdup(g+5);
        p->title=get(k,g,"title"); p->after=get(k,g,"after"); p->file=get(k,g,"file"); p->section=get(k,g,"section"); p->note=get(k,g,"note"); p->nested=g_key_file_get_boolean(k,g,"nested",NULL);
        const char *const builtin[] = {"display","standby","volume","manner","keys","input","battery","wifi","cellular","info",NULL};
        gboolean reserved=FALSE; for (int j=0;builtin[j];j++) if (g_strcmp0(p->id,builtin[j])==0) reserved=TRUE;
        if (reserved || !valid_name(p->id) || !p->title || !*p->title || (p->file && !valid_name(p->file)) || plugins_find(parsed,p->id)) { page_free(p); goto invalid; }
        g_ptr_array_add(parsed,p);
    }
    if (!parsed->len) goto invalid;
    for (gsize n=0;n<count;n++) {
        const char *g=groups[n]; if (!g_str_has_prefix(g,"item:")) continue;
        g_autofree char *owner=get(k,g,"owner"); PluginPage *p=owner ? plugins_find(parsed,owner) : g_ptr_array_index(parsed,0);
        if (!p || !valid_name(g+5)) goto invalid;
        PluginItem *i=g_new0(PluginItem,1); i->id=g_strdup(g+5); i->label=get(k,g,"label"); i->type=get(k,g,"type"); i->key=get(k,g,"key"); i->choices=get(k,g,"choices"); i->def=get(k,g,"default"); i->glob=get(k,g,"glob"); i->exec=get(k,g,"exec"); i->target=get(k,g,"page"); i->file=get(k,g,"file"); i->section=get(k,g,"section"); i->note=get(k,g,"note"); i->message=get(k,g,"message"); i->unit=get(k,g,"unit");
        gboolean ok=i->label && *i->label && i->type && (!i->file || valid_name(i->file));
        if (ok && g_str_equal(i->type,"page")) ok=i->target && plugins_find(parsed,i->target);
        else if (ok && g_str_equal(i->type,"launch")) { g_auto(GStrv) argv=NULL; ok=i->exec && g_shell_parse_argv(i->exec,NULL,&argv,NULL) && argv[0]; }
        else if (ok && (g_str_equal(i->type,"choice") || g_str_equal(i->type,"toggle") || g_str_equal(i->type,"number") || g_str_equal(i->type,"file"))) {
            ok=i->key && *i->key && (i->file || p->file) && (i->section || p->section);
            if (ok && g_str_equal(i->type,"choice")) { g_auto(GStrv) parts=g_strsplit(i->choices ? i->choices : "",";",-1); int num=0; for (int j=0;parts[j];j++) { if (!*parts[j] && !parts[j+1]) break; char *colon=strchr(parts[j],':'); if (!colon || colon==parts[j] || !colon[1]) { ok=FALSE; break; } num++; } ok=ok && num>0; }
            if (ok && g_str_equal(i->type,"file")) ok=i->glob && *i->glob;
            if (ok && g_str_equal(i->type,"number")) { g_autoptr(GError) e=NULL; i->min=g_key_file_get_integer(k,g,"min",&e); if (!e) i->max=g_key_file_get_integer(k,g,"max",&e); if (!e) i->step=g_key_file_get_integer(k,g,"step",&e); ok=!e && i->step>0 && i->max>=i->min && (gint64)i->max-i->min<=10000*(gint64)i->step; }
        } else ok=FALSE;
        for (guint j=0;j<p->items->len;j++) if (g_str_equal(((PluginItem*)g_ptr_array_index(p->items,j))->id,i->id)) ok=FALSE;
        if (!ok) { item_free(i); goto invalid; } g_ptr_array_add(p->items,i);
    }
    for (guint n=0;n<parsed->len;n++) { PluginPage *p=g_ptr_array_index(parsed,n); if (plugins_find(pages,p->id)) { g_printerr("settings.d: %s: duplicate page %s\n",path,p->id); return FALSE; } }
    while (parsed->len) g_ptr_array_add(pages,g_ptr_array_steal_index(parsed,0));
    return TRUE;
invalid:
    g_printerr("settings.d: %s: invalid page description\n",path); return FALSE;
}
static gint cmp(gconstpointer a,gconstpointer b) { return g_strcmp0(*(char*const*)a,*(char*const*)b); }
GPtrArray *plugins_load(const char *const *dirs) {
    GPtrArray *pages=g_ptr_array_new_with_free_func(page_free);
    for (int d=0;dirs[d];d++) {
        g_autofree char *path=g_build_filename(dirs[d],"bananui","settings.d",NULL); GDir *dir=g_dir_open(path,0,NULL); if (!dir) continue;
        g_autoptr(GPtrArray) names=g_ptr_array_new_with_free_func(g_free); const char *name;
        while ((name=g_dir_read_name(dir))) if (g_str_has_suffix(name,".ini")) g_ptr_array_add(names,g_strdup(name));
        g_dir_close(dir); g_ptr_array_sort(names,cmp);
        for (guint n=0;n<names->len;n++) { g_autofree char *file=g_build_filename(path,g_ptr_array_index(names,n),NULL); parse_file(pages,file); }
    } return pages;
}

GPtrArray *plugins_order(GPtrArray *pages, const char *const *builtins) {
    GPtrArray *order=g_ptr_array_new();
    g_autoptr(GHashTable) inserted=g_hash_table_new(g_str_hash,g_str_equal);
    for (int n=0;builtins[n];n++) g_ptr_array_add(order,(gpointer)builtins[n]);
    for (guint n=0;n<pages->len;n++) {
        PluginPage *p=g_ptr_array_index(pages,n); if (p->nested) continue;
        gboolean known=FALSE;
        for (int j=0;builtins[j];j++) if (g_strcmp0(p->after,builtins[j])==0) known=TRUE;
        PluginPage *target=plugins_find(pages,p->after);
        if (target && !target->nested) known=TRUE;
        if (!known) { g_ptr_array_add(order,p->id); g_hash_table_add(inserted,p->id); }
    }
    for (guint pass=0;pass<pages->len;pass++) {
        gboolean progress=FALSE;
        for (guint n=0;n<pages->len;n++) {
            PluginPage *p=g_ptr_array_index(pages,n); if (p->nested || g_hash_table_contains(inserted,p->id) || !p->after) continue;
            int at=-1; for (guint j=0;j<order->len;j++) if (g_str_equal(g_ptr_array_index(order,j),p->after)) { at=j+1; break; }
            if (at<0) continue;
            while (at<(int)order->len) { PluginPage *other=plugins_find(pages,g_ptr_array_index(order,at)); if (!other || g_strcmp0(other->after,p->after)) break; at++; }
            g_ptr_array_insert(order,at,p->id); g_hash_table_add(inserted,p->id); progress=TRUE;
        }
        if (!progress) break;
    }
    for (guint n=0;n<pages->len;n++) { PluginPage *p=g_ptr_array_index(pages,n); if (!p->nested && !g_hash_table_contains(inserted,p->id)) g_ptr_array_add(order,p->id); }
    return order;
}
