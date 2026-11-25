/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/store.h"
#include <glib-unix.h>
#include <signal.h>
#include <locale.h>
#include <unistd.h>
#include <glib/gstdio.h>
#define SERVICE "de.abscue.obp.Wroomd"
#define ROOT "/de/abscue/obp/Wroomd"
#define PATH ROOT "/test/0"
#define SLOT SERVICE ".Slot"
static GDBusConnection *bus;static GMainLoop *loop;static guint calls;static gboolean reply_done;
static const char xml[]="<node>"
"<interface name='org.freedesktop.DBus.ObjectManager'><method name='GetManagedObjects'><arg type='a{oa{sa{sv}}}' direction='out'/></method></interface>"
"<interface name='de.abscue.obp.Wroomd.Slot'><method name='SendMessage'><arg type='s' direction='in'/><arg type='s' direction='in'/><arg type='s' direction='out'/></method>"
"<signal name='MessageSending'><arg type='s'/><arg type='s'/><arg type='s'/></signal>"
"<signal name='MessageSent'><arg type='s'/><arg type='s'/><arg type='s'/><arg type='b'/><arg type='s'/></signal>"
"<signal name='MessageReceived'><arg type='s'/><arg type='s'/><arg type='s'/><arg type='(qyy)'/></signal></interface></node>";
static void emit(const char *name,GVariant *params){GError *error=NULL;g_assert_true(g_dbus_connection_emit_signal(bus,NULL,PATH,SLOT,name,params,&error));g_assert_no_error(error);}
static void method(GDBusConnection *c,const char *s,const char *p,const char *i,const char *name,GVariant *params,GDBusMethodInvocation *inv,gpointer data)
{
    if(g_str_equal(name,"GetManagedObjects")){
        GVariantBuilder objects,interfaces,props;g_variant_builder_init(&objects,G_VARIANT_TYPE("a{oa{sa{sv}}}"));g_variant_builder_init(&interfaces,G_VARIANT_TYPE("a{sa{sv}}"));g_variant_builder_init(&props,G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&props,"{sv}","CardPresent",g_variant_new_boolean(TRUE));g_variant_builder_add(&props,"{sv}","Lock",g_variant_new_string("none"));
        g_variant_builder_add(&interfaces,"{sa{sv}}",SLOT,&props);g_variant_builder_add(&objects,"{oa{sa{sv}}}",PATH,&interfaces);g_dbus_method_invocation_return_value(inv,g_variant_new("(a{oa{sa{sv}}})",&objects));return;
    }
    const char *number,*text;g_variant_get(params,"(&s&s)",&number,&text);calls++;
    g_autofree char *id=g_strdup_printf("fake-%u",calls);
    emit("MessageSending",g_variant_new("(sss)",id,number,text));
    g_dbus_method_invocation_return_value(inv,g_variant_new("(s)",id));
    emit("MessageSent",g_variant_new("(sssbs)",id,number,text,FALSE,"0/1通受付済み; QMI 55 (WmsMessageNotSent); RP=None; TP=None"));
}
static const GDBusInterfaceVTable vtable={.method_call=method};
static void own(gboolean acquire)
{
    g_autoptr(GVariant) result=g_dbus_connection_call_sync(bus,"org.freedesktop.DBus","/org/freedesktop/DBus","org.freedesktop.DBus",acquire?"RequestName":"ReleaseName",acquire?g_variant_new("(su)",SERVICE,4):g_variant_new("(s)",SERVICE),G_VARIANT_TYPE("(u)"),G_DBUS_CALL_FLAGS_NONE,10000,NULL,NULL);g_assert_nonnull(result);
}
static gboolean has_daemon(void)
{
    g_autoptr(GVariant) result=g_dbus_connection_call_sync(bus,"org.freedesktop.DBus","/org/freedesktop/DBus","org.freedesktop.DBus","NameHasOwner",g_variant_new("(s)","de.abscue.obp.Messages"),G_VARIANT_TYPE("(b)"),G_DBUS_CALL_FLAGS_NONE,10000,NULL,NULL);gboolean b=FALSE;if(result)g_variant_get(result,"(b)",&b);return b;
}
static void spin(void){while(g_main_context_iteration(NULL,FALSE));g_usleep(10000);}
static void wait_daemon(gboolean wanted){gint64 until=g_get_monotonic_time()+60*G_TIME_SPAN_SECOND;while(has_daemon()!=wanted && g_get_monotonic_time()<until)spin();g_assert_cmpint(has_daemon(),==,wanted);}
static GPtrArray *messages(void){g_autoptr(GKeyFile) f=sms_load(NULL);return f?sms_list(f):NULL;}
static void wait_count(guint count){gint64 until=g_get_monotonic_time()+60*G_TIME_SPAN_SECOND;for(;;){g_autoptr(GPtrArray) list=messages();if(list && list->len==count)return;g_assert_cmpint(g_get_monotonic_time(),<,until);spin();}}
static void reply(GObject *source,GAsyncResult *result,gpointer data){GError *e=NULL;g_autoptr(GVariant) r=g_dbus_connection_call_finish(G_DBUS_CONNECTION(source),result,&e);g_assert_no_error(e);g_assert_nonnull(r);reply_done=TRUE;}
static GSubprocess *start_daemon(const char *program){GError *e=NULL;GSubprocess *p=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&e,program,"--session-bus",NULL);g_assert_no_error(e);g_assert_nonnull(p);wait_daemon(TRUE);return p;}
static void stop_daemon(GSubprocess *p){g_subprocess_send_signal(p,SIGTERM);g_assert_true(g_subprocess_wait_check(p,NULL,NULL));g_object_unref(p);wait_daemon(FALSE);}
static gboolean stop(gpointer data){g_main_loop_quit(loop);return G_SOURCE_REMOVE;}
static void demo(void)
{
    g_assert_true(sms_receive(PATH,"090-0000-0001","明日の待ち合わせは、駅前でお願いします。","2026-11-15 09:30:00+09:00",0,0,0,NULL));
    g_assert_true(sms_outgoing(PATH,"demo-failed","090-0000-0002","こんにちは。メッセージの送信テストです。","failed","QMI 55 (WmsMessageNotSent)",NULL));
    g_assert_true(sms_receive(PATH,"090-0000-0003","届いたら返信してください。","2026-11-15 10:15:00+09:00",0,0,0,NULL));
    const char *contacts=g_getenv("BANANUI_CONTACTS_DIR");if(contacts){g_mkdir_with_parents(contacts,0700);g_autofree char *p=g_build_filename(contacts,"contacts.ini",NULL);g_assert_true(g_file_set_contents(p,"[形式]\n版=1\n[11111111-1111-4111-8111-111111111111]\nname=テスト連絡先\nnumber0=090-0000-0001\n",-1,NULL));}
}
int main(int argc,char **argv)
{
    setlocale(LC_ALL, "");
    gboolean is_demo=argc==2 && g_str_equal(argv[1],"--demo");g_assert_cmpint(argc,==,2);
    GError *error=NULL;bus=g_bus_get_sync(G_BUS_TYPE_SESSION,NULL,&error);g_assert_no_error(error);
    g_autoptr(GDBusNodeInfo) info=g_dbus_node_info_new_for_xml(xml,&error);g_assert_no_error(error);
    g_assert_cmpuint(g_dbus_connection_register_object(bus,ROOT,info->interfaces[0],&vtable,NULL,NULL,&error),>,0);g_assert_no_error(error);
    g_assert_cmpuint(g_dbus_connection_register_object(bus,PATH,info->interfaces[1],&vtable,NULL,NULL,&error),>,0);g_assert_no_error(error);own(TRUE);
    if(is_demo){demo();loop=g_main_loop_new(NULL,FALSE);g_unix_signal_add(SIGTERM,stop,NULL);g_main_loop_run(loop);return 0;}
    g_autofree char *dir=g_dir_make_tmp("sms-bus-XXXXXX",NULL);g_setenv("BANANUI_SMS_DIR",dir,TRUE);
    GSubprocess *daemon=start_daemon(argv[1]);
    emit("MessageReceived",g_variant_new("(sss(qyy))","090-0000-0001","後","2026-11-15 09:30:01+09:00",42,2,2));
    emit("MessageReceived",g_variant_new("(sss(qyy))","090-0000-0001","前","2026-11-15 09:30:00+09:00",42,2,1));
    emit("MessageReceived",g_variant_new("(sss(qyy))","090-0000-0001","前","2026-11-15 09:30:00+09:00",42,2,1));
    g_dbus_connection_call(bus,SERVICE,PATH,SLOT,"SendMessage",g_variant_new("(ss)","090-0000-0002","日本語の試験"),G_VARIANT_TYPE("(s)"),G_DBUS_CALL_FLAGS_NONE,10000,NULL,reply,NULL);
    wait_count(2);gint64 until=g_get_monotonic_time()+60*G_TIME_SPAN_SECOND;
    for(;;){g_autoptr(GKeyFile) f=sms_load(NULL);g_autofree char *status=g_key_file_get_string(f,"fake-1","status",NULL);if(reply_done && g_strcmp0(status,"failed")==0)break;g_assert_cmpint(g_get_monotonic_time(),<,until);spin();}
    g_assert_cmpuint(calls,==,1);
    emit("MessageSending",g_variant_new("(sss)","pending","090-0000-0003","未確定"));wait_count(3);
    own(FALSE);
    for(;;){g_autoptr(GKeyFile) f=sms_load(NULL);g_autofree char *status=g_key_file_get_string(f,"pending","status",NULL);if(g_strcmp0(status,"unknown")==0)break;g_assert_cmpint(g_get_monotonic_time(),<,until);spin();}
    own(TRUE);emit("MessageReceived",g_variant_new("(sss(qyy))","090-0000-0001","復帰後","2026-11-15 10:30:00+09:00",0,0,0));wait_count(4);
    stop_daemon(daemon);daemon=start_daemon(argv[1]);g_autoptr(GPtrArray) list=messages();g_assert_cmpuint(list->len,==,4);stop_daemon(daemon);
    g_autoptr(GDir) d=g_dir_open(dir,0,NULL);const char *name;while((name=g_dir_read_name(d))){g_autofree char *p=g_build_filename(dir,name,NULL);g_unlink(p);}g_rmdir(dir);
    g_print("私有D-Bus：受信連結・重複抑止・送信失敗・切断復帰・保存継続を確認しました\n");return 0;
}
