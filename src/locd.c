/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "location.h"
#include "nmea.h"
#include "transport.h"
#include <gio/gio.h>
#include <glib-unix.h>
#include <glib/gstdio.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <errno.h>
#include <locale.h>

static struct {
    GMainLoop *loop; GDBusConnection *bus; GHashTable *clients; Nmea nmea;
    LocTransport transport;
    guint socket_source, timeout, retry, publish, shutdown_timeout;
    guint32 node, port; guint refs; guint16 txn, pending, pending_txn;
    gboolean available, registered, active, may_run, quitting, failed;
    char *fifo, *status;
    int fake_fd, fifo_fd;
} d;
static void reconcile(void);
static void schedule_publish(void);
static void reconnect(void);
static void forget_server(void);
static void status(const char *value) {g_free(d.status);d.status=g_strdup(value);schedule_publish();}
static const char xml[]=
    "<node><interface name='" LOCATION "'>"
    "<method name='Start'/><method name='Stop'/>"
    "<property name='Fix' type='s' access='read'/>"
    "<property name='Latitude' type='d' access='read'/><property name='Longitude' type='d' access='read'/>"
    "<property name='Altitude' type='d' access='read'/><property name='Speed' type='d' access='read'/>"
    "<property name='Course' type='d' access='read'/><property name='HDOP' type='d' access='read'/>"
    "<property name='UTC' type='s' access='read'/><property name='LastFixAge' type='d' access='read'/>"
    "<property name='SatellitesInView' type='u' access='read'/><property name='SatellitesUsed' type='u' access='read'/>"
    "<property name='Satellites' type='a(sudddb)' access='read'/>"
    "<property name='Active' type='b' access='read'/><property name='Available' type='b' access='read'/>"
    "<property name='References' type='u' access='read'/><property name='Status' type='s' access='read'/>"
    "</interface></node>";
static GVariant *properties(void)
{
    GVariantBuilder b,s;g_variant_builder_init(&b,G_VARIANT_TYPE_VARDICT);g_variant_builder_init(&s,G_VARIANT_TYPE("a(sudddb)"));
    Satellite sats[SAT_MAX];guint count=nmea_satellites(&d.nmea,sats,SAT_MAX);
    for(guint i=0;i<count;i++)g_variant_builder_add(&s,"(sudddb)",sats[i].system,sats[i].prn,sats[i].elevation,sats[i].azimuth,sats[i].snr,sats[i].used);
#define PROP(name, type, value) g_variant_builder_add(&b,"{sv}",name,g_variant_new_##type(value))
    PROP("Fix",string,d.nmea.fix==3?"3D":d.nmea.fix==2?"2D":"none");
    PROP("Latitude",double,d.nmea.latitude);PROP("Longitude",double,d.nmea.longitude);
    PROP("Altitude",double,d.nmea.altitude);PROP("Speed",double,d.nmea.speed);PROP("Course",double,d.nmea.course);PROP("HDOP",double,d.nmea.hdop);
    PROP("UTC",string,d.nmea.utc);PROP("LastFixAge",double,d.nmea.last_fix?(g_get_monotonic_time()-d.nmea.last_fix)/(double)G_USEC_PER_SEC:-1);
    PROP("SatellitesInView",uint32,count);PROP("SatellitesUsed",uint32,d.nmea.used);
    g_variant_builder_add(&b,"{sv}","Satellites",g_variant_builder_end(&s));
    PROP("Active",boolean,d.active);PROP("Available",boolean,d.available);PROP("References",uint32,d.refs);PROP("Status",string,d.status?d.status:"");
#undef PROP
    return g_variant_builder_end(&b);
}
static gboolean publish(gpointer data)
{
    d.publish=0;nmea_expire(&d.nmea,g_get_monotonic_time());
    g_dbus_connection_emit_signal(d.bus,NULL,LOCATION_PATH,"org.freedesktop.DBus.Properties","PropertiesChanged",
        g_variant_new("(s@a{sv}as)",LOCATION,properties(),NULL),NULL);
    if(d.refs || d.active)schedule_publish();
    return G_SOURCE_REMOVE;
}
static void schedule_publish(void) {if(d.bus && !d.publish)d.publish=g_timeout_add(1000,publish,NULL);}
static GVariant *get_property(GDBusConnection *c,const char *s,const char *p,const char *i,const char *name,GError **error,gpointer data)
{
    nmea_expire(&d.nmea,g_get_monotonic_time());g_autoptr(GVariant) props=g_variant_ref_sink(properties());return g_variant_lookup_value(props,name,NULL);
}
static void remove_source(guint *id) {if(*id){g_source_remove(*id);*id=0;}}
static gboolean retry(gpointer data)
{
    d.retry=0;
    if(d.transport.fd<0)reconnect();else reconcile();
    return G_SOURCE_REMOVE;
}
static void retry_later(void) {if(!d.retry && !d.quitting)d.retry=g_timeout_add_seconds(3,retry,NULL);}
static gboolean timed_out(gpointer data)
{
    d.timeout=0;guint16 command=d.pending;d.pending=0;
    status("測位サービスの応答がありません");
    /* A lost Start response may still have started GNSS. Stop the same client
     * before retrying; never discard that uncertainty with the last reference. */
    if(command==0x22) {d.may_run=TRUE;reconcile();}
    else if(command==0x23) {d.may_run=TRUE;retry_later();}
    else {d.registered=FALSE;retry_later();}
    return G_SOURCE_REMOVE;
}
static gboolean request(guint16 command)
{
    static const guint8 reg[]={1,8,0,7,0,0,0,0,0,0,0};
    static const guint8 start[]={1,1,0,0,0x10,4,0,1,0,0,0,0x11,4,0,1,0,0,0,0x13,4,0,0xe8,3,0,0};
    static const guint8 stop[]={1,1,0,0};
    const guint8 *payload=command==0x21?reg:command==0x22?start:stop;
    guint len=command==0x21?sizeof(reg):command==0x22?sizeof(start):sizeof(stop);
    if(!++d.txn)++d.txn;
    guint8 packet[64]={0,d.txn&255,d.txn>>8,command&255,command>>8,len,0};memcpy(packet+7,payload,len);
    if(!loc_transport_send(&d.transport,d.node,d.port,packet,len+7)){
        if(errno==ENETRESET){
            remove_source(&d.socket_source);loc_transport_close(&d.transport);forget_server();
        }
        status("測位サービスへ送信できません");retry_later();return FALSE;
    }
    d.pending=command;d.pending_txn=d.txn;d.timeout=g_timeout_add_seconds(5,timed_out,NULL);
    if(command==0x22)d.may_run=TRUE;
    if(command==0x23)d.active=FALSE;
    return TRUE;
}
static void reconcile(void)
{
    if(d.pending || d.retry)return;
    gboolean want=d.refs>0 && !d.quitting;
    if(d.available) {
        if(d.may_run && (!want || !d.active)) {request(0x23);return;}
        if(want && !d.registered){request(0x21);return;}
        if(want && !d.active){request(0x22);return;}
    }
    if(d.quitting && !d.may_run)g_main_loop_quit(d.loop);
}
static void method(GDBusConnection *c,const char *sender,const char *p,const char *i,const char *name,GVariant *args,GDBusMethodInvocation *inv,gpointer data)
{
    guint count=GPOINTER_TO_UINT(g_hash_table_lookup(d.clients,sender));
    if(d.quitting){g_dbus_method_invocation_return_dbus_error(inv,LOCATION ".Stopping","終了処理中です");return;}
    if(g_str_equal(name,"Start")) {
        if(count>=1024 || d.refs>=65536){g_dbus_method_invocation_return_dbus_error(inv,LOCATION ".Limit","開始要求が多すぎます");return;}
        g_hash_table_replace(d.clients,g_strdup(sender),GUINT_TO_POINTER(count+1));d.refs++;
    }else if(count) {
        if(count==1)g_hash_table_remove(d.clients,sender);else g_hash_table_replace(d.clients,g_strdup(sender),GUINT_TO_POINTER(count-1));d.refs--;
    }
    g_dbus_method_invocation_return_value(inv,NULL);schedule_publish();reconcile();
}
static const GDBusInterfaceVTable vtable={.method_call=method,.get_property=get_property};
static void owner_changed(GDBusConnection *c,const char *s,const char *p,const char *i,const char *sig,GVariant *args,gpointer data)
{
    const char *name,*old,*next;g_variant_get(args,"(&s&s&s)",&name,&old,&next);
    if(*next || name[0]!=':')return;
    guint count=GPOINTER_TO_UINT(g_hash_table_lookup(d.clients,name));
    if(count){d.refs-=count;g_hash_table_remove(d.clients,name);schedule_publish();reconcile();}
}
static void forget_server(void)
{
    remove_source(&d.timeout);remove_source(&d.retry);d.pending=0;d.available=d.registered=d.active=d.may_run=FALSE;
    nmea_init(&d.nmea);status("測位サービスを待っています");
    if(d.fifo_fd>=0){close(d.fifo_fd);d.fifo_fd=-1;}
}
static void control(const guint8 *p,gsize len)
{
    if(len!=20)return;
    guint32 type=loc_u32(p),service=loc_u32(p+4),instance=loc_u32(p+8),node=loc_u32(p+12),port=loc_u32(p+16);
    /* QRTR control types: 4 NEW_SERVER, 5 DEL_SERVER (2 is HELLO, 3 BYE). */
    if(service!=0x10 || instance!=2 || !port)return;
    if(type==5) {
        if(d.available && node==d.node && port==d.port){forget_server();loc_transport_lookup(&d.transport);}
    }else if(type==4) {
        if(d.available && node==d.node && port==d.port)return;
        forget_server();d.node=node;d.port=port;d.available=TRUE;status("測位を開始できます");reconcile();
    }
}
static void nmea_output(const char *sentence)
{
    if(!d.fifo || !*d.fifo)return;
    if(d.fifo_fd<0) {
        d.fifo_fd=open(d.fifo,O_WRONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
        if(d.fifo_fd<0)return;
        struct stat st;
        if(fstat(d.fifo_fd,&st)<0 || !S_ISFIFO(st.st_mode)) {close(d.fifo_fd);d.fifo_fd=-1;return;}
    }
    g_autofree char *line=g_strconcat(sentence,"\r\n",NULL);
    ssize_t written=write(d.fifo_fd,line,strlen(line));
    if(written<0 && errno!=EAGAIN){close(d.fifo_fd);d.fifo_fd=-1;}
}
static void qmi(const guint8 *p,gsize len)
{
    if(len<7 || loc_u16(p+5)!=len-7)return;
    guint16 txn=loc_u16(p+1),msg=loc_u16(p+3);
    gboolean have_result=FALSE,success=FALSE;
    const guint8 *sentence=NULL;guint slen=0;
    for(gsize off=7;off<len;) {
        if(off+3>len)return;
        guint n=loc_u16(p+off+1);guint8 type=p[off];off+=3;if(n>len-off)return;
        if(type==2 && n==4){have_result=TRUE;success=!loc_u16(p+off) && !loc_u16(p+off+2);}
        if(type==1 && n>1){sentence=p+off;slen=n;}
        off+=n;
    }
    if(p[0]==2 && d.pending==msg && d.pending_txn==txn && have_result) {
        remove_source(&d.timeout);d.pending=0;
        if(!success) {status("測位要求が拒否されました");retry_later();return;}
        if(msg==0x21)d.registered=TRUE;
        if(msg==0x22){d.active=TRUE;status("測位中です。窓際や屋外でお待ちください");}
        if(msg==0x23){
            d.active=d.may_run=FALSE;d.registered=FALSE;nmea_init(&d.nmea);status("測位を停止しました");
            if(d.fifo_fd>=0){close(d.fifo_fd);d.fifo_fd=-1;}
        }
        schedule_publish();reconcile();
    }else if(p[0]==4 && msg==0x26 && d.refs && d.active && sentence) {
        /* The modem ends a sentence with CR LF and no NUL; accept a NUL as well. */
        const guint8 *nul=memchr(sentence,0,slen);gsize n=nul?(gsize)(nul-sentence):slen;
        if(!n || n>1024)return;
        g_autofree char *line=g_strndup((const char *)sentence,n);g_strchomp(line);
        if(line[0]!='$' || strchr(line,'\n') || strchr(line,'\r'))return;
        nmea_parse(&d.nmea,line,g_get_monotonic_time());nmea_output(line);schedule_publish();
    }
}
static gboolean socket_ready(gint fd,GIOCondition cond,gpointer data)
{
    guint8 packet[8192];guint32 node,port;
    if(cond&(G_IO_ERR|G_IO_HUP|G_IO_NVAL)) {
        d.socket_source=0;loc_transport_close(&d.transport);forget_server();retry_later();return G_SOURCE_REMOVE;
    }
    /* Drain a bounded batch to keep bus disconnects and Stop responsive. */
    for(guint i=0;i<64;i++) {
        ssize_t len=loc_transport_receive(&d.transport,&node,&port,packet,sizeof(packet));
        if(len<0 && (errno==EAGAIN || errno==EINTR))return G_SOURCE_CONTINUE;
        if(len<0 && errno==EBADMSG)continue;
        if(len<0 || !len) {
            d.socket_source=0;loc_transport_close(&d.transport);forget_server();retry_later();return G_SOURCE_REMOVE;
        }
        if(port==LOC_CTRL)control(packet,len);
        else if(d.available && node==d.node && port==d.port)qmi(packet,len);
    }
    return G_SOURCE_CONTINUE;
}
static void reconnect(void)
{
    if(d.transport.fake && d.fake_fd<0){status("試験用通信が終了しました");return;}
    if(!loc_transport_open(&d.transport,d.fake_fd)){status("測位用の通信を開けません");retry_later();return;}
    d.fake_fd=-1;
    if(!loc_transport_lookup(&d.transport)){loc_transport_close(&d.transport);status("測位サービスを検索できません");retry_later();return;}
    d.socket_source=g_unix_fd_add(d.transport.fd,G_IO_IN|G_IO_ERR|G_IO_HUP,socket_ready,NULL);
}
static gboolean shutdown_expired(gpointer data) {d.failed=d.may_run;g_main_loop_quit(d.loop);return G_SOURCE_REMOVE;}
static gboolean stop(gpointer data)
{
    if(d.quitting)return G_SOURCE_CONTINUE;
    d.quitting=TRUE;d.refs=0;g_hash_table_remove_all(d.clients);remove_source(&d.retry);
    d.shutdown_timeout=g_timeout_add_seconds(8,shutdown_expired,NULL);reconcile();return G_SOURCE_CONTINUE;
}
static void bus_closed(GDBusConnection *c,gboolean remote,GError *error,gpointer data) {d.failed=TRUE;stop(NULL);}
static void name_lost(GDBusConnection *c,const char *name,gpointer data) {g_printerr("位置情報サービスの名前を取得できません\n");d.failed=TRUE;stop(NULL);}
int main(int argc,char **argv)
{
    setlocale(LC_ALL,"");signal(SIGPIPE,SIG_IGN);d.fake_fd=-1;d.transport.fd=-1;d.fifo_fd=-1;
    gboolean session=FALSE;GOptionEntry options[]={
        {"session-bus",0,0,G_OPTION_ARG_NONE,&session,"試験用のバスを使用",NULL},
        {"transport-fd",0,0,G_OPTION_ARG_INT,&d.fake_fd,"試験用データグラム通信", "番号"},
        {"nmea-fifo",0,0,G_OPTION_ARG_FILENAME,&d.fifo,"生の測位文の出力先（空で無効）","パス"},{NULL}};
    g_autoptr(GOptionContext) context=g_option_context_new("— 位置情報サービス");g_option_context_add_main_entries(context,options,NULL);GError *error=NULL;
    if(!g_option_context_parse(context,&argc,&argv,&error)){g_printerr("引数を確認してください：%s\n",error->message);g_error_free(error);return 1;}
    if(d.fake_fd>=0 && !session){g_printerr("試験用通信には試験用バスが必要です\n");return 1;}
    if(!d.fifo)d.fifo=g_strdup(session?"":"/run/bananui/location.nmea");
    d.loop=g_main_loop_new(NULL,FALSE);d.clients=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);nmea_init(&d.nmea);
    d.bus=g_bus_get_sync(session?G_BUS_TYPE_SESSION:G_BUS_TYPE_SYSTEM,NULL,&error);
    if(!d.bus){g_printerr("D-Busに接続できません：%s\n",error->message);g_error_free(error);return 1;}
    g_dbus_connection_set_exit_on_close(d.bus,FALSE);g_signal_connect(d.bus,"closed",G_CALLBACK(bus_closed),NULL);
    g_autoptr(GDBusNodeInfo) info=g_dbus_node_info_new_for_xml(xml,NULL);
    guint object=g_dbus_connection_register_object(d.bus,LOCATION_PATH,info->interfaces[0],&vtable,NULL,NULL,&error);
    if(!object){g_printerr("位置情報サービスを登録できません\n");return 1;}
    guint subscription=g_dbus_connection_signal_subscribe(d.bus,"org.freedesktop.DBus","org.freedesktop.DBus","NameOwnerChanged","/org/freedesktop/DBus",NULL,G_DBUS_SIGNAL_FLAGS_NONE,owner_changed,NULL,NULL);
    guint owner=g_bus_own_name_on_connection(d.bus,LOCATION,G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,NULL,name_lost,NULL,NULL);
    if(*d.fifo) {
        struct stat st;
        if((mkfifo(d.fifo,0600)<0 && errno!=EEXIST) || lstat(d.fifo,&st)<0 || !S_ISFIFO(st.st_mode) || st.st_uid!=geteuid()) {
            g_printerr("測位文の出力先を準備できません\n");g_clear_pointer(&d.fifo,g_free);
        }
    }
    reconnect();g_unix_signal_add(SIGTERM,stop,NULL);g_unix_signal_add(SIGINT,stop,NULL);g_main_loop_run(d.loop);
    if(d.may_run)g_printerr("測位の停止応答を確認できませんでした\n");
    remove_source(&d.socket_source);loc_transport_close(&d.transport);
    if(d.fifo_fd>=0)close(d.fifo_fd);
    g_bus_unown_name(owner);g_dbus_connection_signal_unsubscribe(d.bus,subscription);g_dbus_connection_unregister_object(d.bus,object);
    g_object_unref(d.bus);g_hash_table_unref(d.clients);g_main_loop_unref(d.loop);g_free(d.status);g_free(d.fifo);return d.failed?1:0;
}
