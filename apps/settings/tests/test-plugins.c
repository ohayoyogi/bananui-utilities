#include "../src/plugins.h"
#include <glib/gstdio.h>
static void write_file(const char *dir,const char *name,const char *data) {
    g_autofree char *path=g_build_filename(dir,"bananui","settings.d",name,NULL);
    g_assert_true(g_file_set_contents(path,data,-1,NULL));
}
static void parser(void) {
    g_autofree char *tmp=g_dir_make_tmp("settings-plugins-XXXXXX",NULL);
    g_autofree char *a=g_build_filename(tmp,"a",NULL); g_autofree char *b=g_build_filename(tmp,"b",NULL);
    g_autofree char *ad=g_build_filename(a,"bananui","settings.d",NULL); g_autofree char *bd=g_build_filename(b,"bananui","settings.d",NULL);
    g_mkdir_with_parents(ad,0700); g_mkdir_with_parents(bd,0700);
    write_file(a,"a.ini","[page]\nid=first\ntitle=最初\nafter=input\nfile=shell.ini\nsection=test\n[item:first]\nlabel=選択\ntype=choice\nkey=value\nchoices=a:あ;b:い\n[item:second]\nlabel=切替\ntype=toggle\nkey=toggle\n");
    write_file(a,"b.ini","[page]\nid=second\ntitle=次\nafter=first\n");
    write_file(a,"c.ini","[page]\nid=bad\ntitle=不正\n[item:x]\ntype=bad\nlabel=不正\n");
    write_file(a,"d.ini","not an ini\n");
    write_file(b,"duplicate.ini","[page]\nid=first\ntitle=重複\n");
    const char *dirs[]={a,b,NULL}; g_autoptr(GPtrArray) pages=plugins_load(dirs);
    g_assert_cmpuint(pages->len,==,2); PluginPage *p=g_ptr_array_index(pages,0);
    g_assert_cmpstr(p->id,==,"first"); g_assert_cmpstr(p->after,==,"input"); g_assert_cmpuint(p->items->len,==,2);
    g_assert_cmpstr(((PluginItem*)g_ptr_array_index(p->items,0))->id,==,"first");
    g_assert_cmpstr(((PluginPage*)g_ptr_array_index(pages,1))->after,==,"first");
    const char *builtins[]={"display","input","info",NULL}; g_autoptr(GPtrArray) order=plugins_order(pages,builtins);
    const char *expected[]={"display","input","first","second","info"};
    g_assert_cmpuint(order->len,==,G_N_ELEMENTS(expected));
    for (guint n=0;n<order->len;n++) g_assert_cmpstr(g_ptr_array_index(order,n),==,expected[n]);
    const char *files[]={"a.ini","b.ini","c.ini","d.ini",NULL}; for(int i=0;files[i];i++) { g_autofree char *path=g_build_filename(ad,files[i],NULL); g_remove(path); }
    g_autofree char *dup=g_build_filename(bd,"duplicate.ini",NULL); g_remove(dup); g_rmdir(ad); g_rmdir(bd);
    g_autofree char *ap=g_build_filename(a,"bananui",NULL); g_autofree char *bp=g_build_filename(b,"bananui",NULL); g_rmdir(ap); g_rmdir(bp); g_rmdir(a); g_rmdir(b); g_rmdir(tmp);
}
int main(int argc,char **argv) { g_test_init(&argc,&argv,NULL); g_test_add_func("/plugins/parser",parser); return g_test_run(); }
