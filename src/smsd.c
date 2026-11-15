/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "store.h"
#include <glib-unix.h>
#include <signal.h>
#include <locale.h>
#include <unistd.h>
#define WROOMD "de.abscue.obp.Wroomd"
#define SLOT WROOMD ".Slot"
static GMainLoop *loop;
static gboolean failed;
static void save_result(gboolean ok, GError *error)
{
    if (!ok) { g_printerr("メッセージを保存できません：%s\n",error?error->message:"不明なエラー"); failed=TRUE; g_main_loop_quit(loop); }
    g_clear_error(&error);
}
static void message(GDBusConnection *conn, const char *sender, const char *path, const char *iface, const char *signal, GVariant *parameters, gpointer data)
{
    GError *error=NULL; gboolean ok=TRUE;
    if(g_str_equal(signal,"MessageReceived") && g_variant_is_of_type(parameters,G_VARIANT_TYPE("(sss(qyy))"))) {
        const char *number,*text,*time; guint16 ref; guint8 total,part;
        g_variant_get(parameters,"(&s&s&s(qyy))",&number,&text,&time,&ref,&total,&part);
        ok=sms_receive(path,number,text,time,ref,total,part,&error);
    } else if(g_str_equal(signal,"MessageSending") && g_variant_is_of_type(parameters,G_VARIANT_TYPE("(sss)"))) {
        const char *id,*number,*text; g_variant_get(parameters,"(&s&s&s)",&id,&number,&text);
        ok=sms_outgoing(path,id,number,text,"pending","送信処理中です。自動再送はしません",&error);
    } else if(g_str_equal(signal,"MessageSent") && g_variant_is_of_type(parameters,G_VARIANT_TYPE("(sssbs)"))) {
        const char *id,*number,*text,*detail; gboolean success;
        g_variant_get(parameters,"(&s&s&sb&s)",&id,&number,&text,&success,&detail);
        ok=sms_outgoing(path,id,number,text,success?"sent":"failed",detail,&error);
        g_print("送信結果 %s：%s\n",id,detail);
    }
    save_result(ok,error);
}
static void owner_changed(GDBusConnection *conn,const char *sender,const char *path,const char *iface,const char *signal,GVariant *params,gpointer data)
{
    const char *name,*old,*next; g_variant_get(params,"(&s&s&s)",&name,&old,&next);
    if(*old) { GError *error=NULL; gboolean ok=sms_pending_unknown(&error); save_result(ok,error); }
}
static void name_lost(GDBusConnection *conn,const char *name,gpointer data)
{ g_printerr("メッセージ保存サービスを開始できません\n"); failed=TRUE; g_main_loop_quit(loop); }
static gboolean stop(gpointer data) { g_main_loop_quit(loop); return G_SOURCE_REMOVE; }
static void closed(GDBusConnection *c,gboolean remote,GError *e,gpointer data) { failed=TRUE; g_printerr("D-Busとの接続が終了しました\n"); g_main_loop_quit(loop); }
int main(int argc,char **argv)
{
    setlocale(LC_ALL, "");
    gboolean session=argc==2 && g_str_equal(argv[1],"--session-bus");
    if(argc>1 && !session) { g_printerr("使い方：kyf31-smsd [--session-bus]\n"); return 1; }
    GError *error=NULL; int lock=sms_lock("smsd.lock",TRUE,&error);
    if(lock<0) { g_printerr("保存サービスを起動できません：%s\n",error->message);g_clear_error(&error);return 1; }
    if(!sms_pending_unknown(&error)) { g_printerr("保存データを読み取れません：%s\n",error->message);g_clear_error(&error);close(lock);return 1; }
    GDBusConnection *conn=g_bus_get_sync(session?G_BUS_TYPE_SESSION:G_BUS_TYPE_SYSTEM,NULL,&error);
    if(!conn) { g_printerr("D-Busに接続できません：%s\n",error->message);g_clear_error(&error);close(lock);return 1; }
    loop=g_main_loop_new(NULL,FALSE); g_dbus_connection_set_exit_on_close(conn,FALSE); g_signal_connect(conn,"closed",G_CALLBACK(closed),NULL);
    guint sub=g_dbus_connection_signal_subscribe(conn,WROOMD,SLOT,NULL,NULL,NULL,G_DBUS_SIGNAL_FLAGS_NONE,message,NULL,NULL);
    guint owner_sub=g_dbus_connection_signal_subscribe(conn,"org.freedesktop.DBus","org.freedesktop.DBus","NameOwnerChanged","/org/freedesktop/DBus",WROOMD,G_DBUS_SIGNAL_FLAGS_NONE,owner_changed,NULL,NULL);
    guint owner=g_bus_own_name_on_connection(conn,"de.abscue.obp.Messages",G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,NULL,name_lost,NULL,NULL);
    g_unix_signal_add(SIGTERM,stop,NULL);g_unix_signal_add(SIGINT,stop,NULL);
    g_main_loop_run(loop);
    g_bus_unown_name(owner);g_dbus_connection_signal_unsubscribe(conn,sub);g_dbus_connection_signal_unsubscribe(conn,owner_sub);
    g_object_unref(conn);g_main_loop_unref(loop);close(lock);return failed?1:0;
}
