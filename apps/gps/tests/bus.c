/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/location.h"
#include <gio/gio.h>
#include <glib-unix.h>
#include <glib/gstdio.h>
#include <sys/socket.h>
#include <poll.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <locale.h>
static int server;
static guint32 port=35;
static guint16 txn;
static GSubprocess *daemon_process;
static GDBusConnection *bus;
static gboolean demo_active;
static GMainLoop *demo_loop;
static guint16 u16(const guint8 *p) {return p[0]|((guint16)p[1]<<8);}
static guint32 u32(const guint8 *p) {return u16(p)|((guint32)u16(p+2)<<16);}
static gboolean readable(int ms)
{struct pollfd p={.fd=server,.events=POLLIN};return poll(&p,1,ms)>0;}
static gsize receive(guint8 *packet)
{g_assert_true(readable(10000));ssize_t n=recv(server,packet,8192,0);g_assert_cmpint(n,>=,8);return n;}
static void send_packet(guint32 node,guint32 dest,const guint8 *p,gsize len)
{
    guint32 h[]={GUINT32_TO_LE(node),GUINT32_TO_LE(dest)};struct iovec iov[]={{h,8},{(void *)p,len}};
    struct msghdr msg={.msg_iov=iov,.msg_iovlen=2};g_assert_cmpint(sendmsg(server,&msg,MSG_NOSIGNAL),==,(ssize_t)len+8);
}
static void announce(guint32 type,guint32 target)
{guint32 p[]={GUINT32_TO_LE(type),GUINT32_TO_LE(0x10),GUINT32_TO_LE(2),0,GUINT32_TO_LE(target)};send_packet(0,0xfffffffeu,(guint8 *)p,sizeof(p));}
static void lookup(void)
{
    guint8 p[8192];gsize len=receive(p);static const guint8 want[]={10,0,0,0,16,0,0,0,2,0,0,0,0,0,0,0,0,0,0,0};
    g_assert_cmpuint(len,==,28);g_assert_cmpuint(u32(p+4),==,0xfffffffeu);g_assert_cmpmem(p+8,len-8,want,sizeof(want));
}
static void ack(guint16 message,guint16 transaction)
{guint8 p[]={2,transaction&255,transaction>>8,message&255,message>>8,7,0,2,4,0,0,0,0,0};send_packet(0,port,p,sizeof(p));}
static guint16 expect_request(guint16 msg,gboolean respond)
{
    static const guint8 reg[]={1,8,0,7,0,0,0,0,0,0,0};
    static const guint8 start[]={1,1,0,0,16,4,0,1,0,0,0,17,4,0,1,0,0,0,19,4,0,232,3,0,0};
    static const guint8 stop[]={1,1,0,0};
    const guint8 *want=msg==33?reg:msg==34?start:stop;gsize size=msg==33?sizeof(reg):msg==34?sizeof(start):sizeof(stop);
    guint8 p[8192];gsize len=receive(p);
    g_assert_cmpuint(u32(p),==,0);g_assert_cmpuint(u32(p+4),==,port);g_assert_cmpuint(len,==,size+15);
    g_assert_cmpuint(p[8],==,0);g_assert_cmpuint(u16(p+11),==,msg);g_assert_cmpuint(u16(p+13),==,size);
    g_assert_cmpmem(p+15,len-15,want,size);guint16 transaction=u16(p+9);g_assert_cmpuint(transaction,>,txn);txn=transaction;
    if(respond)ack(msg,transaction);
    return transaction;
}
static GVariant *call(GDBusConnection *c,const char *iface,const char *method,GVariant *args)
{
    GError *e=NULL;GVariant *reply=g_dbus_connection_call_sync(c,LOCATION,LOCATION_PATH,iface,method,args,NULL,G_DBUS_CALL_FLAGS_NONE,10000,NULL,&e);
    g_assert_no_error(e);g_assert_nonnull(reply);return reply;
}
static void method(GDBusConnection *c,const char *name)
{g_autoptr(GVariant) reply=call(c,LOCATION,name,NULL);}
static GVariant *props(GDBusConnection *c)
{g_autoptr(GVariant) reply=call(c,"org.freedesktop.DBus.Properties","GetAll",g_variant_new("(s)",LOCATION));return g_variant_get_child_value(reply,0);}
static void check_refs(GDBusConnection *c,guint expected)
{g_autoptr(GVariant) p=props(c);guint refs=999;g_assert_true(g_variant_lookup(p,"References","u",&refs));g_assert_cmpuint(refs,==,expected);}
static GDBusConnection *connection(void)
{
    GError *e=NULL;GDBusConnection *c=g_dbus_connection_new_for_address_sync(g_getenv("DBUS_SESSION_BUS_ADDRESS"),G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT|G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,NULL,NULL,&e);
    g_assert_no_error(e);g_assert_nonnull(c);g_dbus_connection_set_exit_on_close(c,FALSE);return c;
}
static void wait_name(void)
{
    for(guint i=0;i<200;i++) {
        g_autoptr(GVariant) r=g_dbus_connection_call_sync(bus,"org.freedesktop.DBus","/org/freedesktop/DBus","org.freedesktop.DBus","NameHasOwner",g_variant_new("(s)",LOCATION),G_VARIANT_TYPE("(b)"),0,1000,NULL,NULL);
        gboolean owned=FALSE;if(r)g_variant_get(r,"(b)",&owned);if(owned)return;g_usleep(50000);
    }
    g_error("位置情報サービスを待機できませんでした");
}
static void nmea(const char *body)
{
    guint sum=0;for(const char *p=body;*p;p++)sum^=(guint8)*p;
    /* As the modem sends it: CR LF, no NUL. */
    g_autofree char *sentence=g_strdup_printf("$%s*%02X\r\n",body,sum);guint size=strlen(sentence);
    guint8 packet[2048]={4,0,0,0x26,0,(size+3)&255,(size+3)>>8,1,size&255,size>>8};memcpy(packet+10,sentence,size);send_packet(0,port,packet,size+10);
}
static void fixture(void)
{
    nmea("GPGGA,120000.00,3500.0000,N,13500.0000,E,1,04,1.2,12.5,M,0.0,M,,");
    nmea("GPRMC,120000.00,A,3500.0000,N,13500.0000,E,0.0,90.0,151126,,,A");
    nmea("GPGSA,A,3,01,02,03,04,,,,,,,,,1.5,1.2,1.8");
    nmea("GLGSA,A,3,,,,,,,,,,,,,1.5,1.2,1.8");
    nmea("GPGSV,1,1,04,01,60,100,38,02,45,150,32,03,30,200,25,04,20,250,19");
    nmea("GLGSV,1,1,02,65,30,050,24,66,10,320,");
}
static gint64 last_signal;
static guint signals;
static void property_signal(GDBusConnection *c,const char *s,const char *p,const char *i,const char *name,GVariant *args,gpointer data)
{
    gint64 now=g_get_monotonic_time();if(last_signal)g_assert_cmpint(now-last_signal,>=,950000);last_signal=now;signals++;
}
static gboolean demo_packet(gint fd,GIOCondition cond,gpointer data)
{
    guint8 p[8192];gsize len=receive(p);g_assert_cmpuint(len,>=,15);
    if(u32(p+4)==0xfffffffeu){announce(4,port);return G_SOURCE_CONTINUE;}
    guint16 msg=u16(p+11);ack(msg,u16(p+9));
    if(msg==0x22)demo_active=TRUE;
    if(msg==0x23)demo_active=FALSE;
    return G_SOURCE_CONTINUE;
}
static gboolean demo_fixture(gpointer data) {if(demo_active)fixture();return G_SOURCE_CONTINUE;}
static gboolean demo_stop(gpointer data) {g_main_loop_quit(demo_loop);return G_SOURCE_REMOVE;}
static void app_exit(GObject *object,GAsyncResult *result,gpointer data)
{g_subprocess_wait_finish(G_SUBPROCESS(object),result,NULL);g_main_loop_quit(demo_loop);}
int main(int argc,char **argv)
{
    setlocale(LC_ALL,"");
    gboolean demo=argc==4 && g_str_equal(argv[1],"--demo");g_assert_true(demo || argc==2);
    signal(SIGPIPE,SIG_IGN);int pair[2];g_assert_cmpint(socketpair(AF_UNIX,SOCK_DGRAM|SOCK_CLOEXEC,0,pair),==,0);server=pair[0];
    g_autofree char *dir=g_dir_make_tmp("gps-test-XXXXXX",NULL),*fifo=g_build_filename(dir,"nmea",NULL),*fifo_arg=g_strconcat("--nmea-fifo=",fifo,NULL);
    g_autoptr(GSubprocessLauncher) launcher=g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_NONE);g_subprocess_launcher_take_fd(launcher,pair[1],3);
    GError *error=NULL;daemon_process=g_subprocess_launcher_spawn(launcher,&error,argv[demo?2:1],"--session-bus","--transport-fd=3",fifo_arg,NULL);g_assert_no_error(error);
    bus=connection();lookup();wait_name();announce(4,port);
    if(demo) {
        demo_loop=g_main_loop_new(NULL,FALSE);g_unix_fd_add(server,G_IO_IN,demo_packet,NULL);g_timeout_add(1000,demo_fixture,NULL);
        g_unix_signal_add(SIGTERM,demo_stop,NULL);g_unix_signal_add(SIGINT,demo_stop,NULL);
        g_autoptr(GSubprocess) app=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&error,argv[3],"--session-bus",NULL);g_assert_no_error(error);
        g_subprocess_wait_async(app,NULL,app_exit,NULL);g_main_loop_run(demo_loop);g_subprocess_send_signal(app,SIGTERM);
        g_subprocess_send_signal(daemon_process,SIGTERM);
        /* Service Stop is drained while the fixture wrapper exits. */
        for(guint i=0;i<20;i++){while(g_main_context_iteration(NULL,FALSE));g_usleep(50000);}
        g_subprocess_force_exit(daemon_process);
    }else {
        GDBusConnection *a=connection(),*b=connection();check_refs(bus,0);g_assert_false(readable(150));
        method(a,"Start");method(a,"Start");expect_request(0x21,TRUE);expect_request(0x22,TRUE);
        method(b,"Start");check_refs(bus,3);g_assert_false(readable(150));
        method(a,"Stop");method(a,"Stop");method(a,"Stop");check_refs(bus,1);g_assert_false(readable(150));
        method(b,"Stop");expect_request(0x23,TRUE);check_refs(bus,0);
        method(a,"Start");expect_request(0x21,TRUE);expect_request(0x22,TRUE);
        method(a,"Start");check_refs(bus,2);
        g_dbus_connection_close_sync(a,NULL,NULL);g_object_unref(a);expect_request(0x23,TRUE);
        method(b,"Start");expect_request(0x21,TRUE);guint16 starting=expect_request(0x22,FALSE);
        method(b,"Stop");g_assert_false(readable(150));ack(0x22,starting);expect_request(0x23,TRUE);
        /* Losing a Start response must still send Stop after the final release. */
        method(b,"Start");expect_request(0x21,TRUE);expect_request(0x22,FALSE);
        method(b,"Stop");expect_request(0x23,TRUE);check_refs(bus,0);g_assert_false(readable(150));
        method(b,"Start");expect_request(0x21,TRUE);expect_request(0x22,TRUE);
        announce(5,port);lookup();port=36;announce(2,port);g_assert_false(readable(150));announce(4,port);expect_request(0x21,TRUE);expect_request(0x22,TRUE);
        announce(5,35);g_assert_false(readable(150));check_refs(bus,1);
        guint sub=g_dbus_connection_signal_subscribe(bus,LOCATION,"org.freedesktop.DBus.Properties","PropertiesChanged",LOCATION_PATH,NULL,0,property_signal,NULL,NULL);
        int reader=open(fifo,O_RDONLY|O_NONBLOCK);g_assert_cmpint(reader,>=,0);
        fixture();g_usleep(100000);
        g_autoptr(GVariant) p=props(bus);const char *fix;double lat,lon;
        g_assert_true(g_variant_lookup(p,"Fix","&s",&fix));g_assert_cmpstr(fix,==,"3D");
        g_assert_true(g_variant_lookup(p,"Latitude","d",&lat));g_assert_cmpfloat(lat,==,35);
        g_assert_true(g_variant_lookup(p,"Longitude","d",&lon));g_assert_cmpfloat(lon,==,135);
        guint view=0;g_assert_true(g_variant_lookup(p,"SatellitesInView","u",&view));g_assert_cmpuint(view,==,6);
        char raw[2048]={0};g_assert_cmpint(read(reader,raw,sizeof(raw)-1),>,0);g_assert_nonnull(strstr(raw,"$GPGGA,"));close(reader);
        gint64 until=g_get_monotonic_time()+2500000;
        while(g_get_monotonic_time()<until){fixture();while(g_main_context_iteration(NULL,FALSE));g_usleep(100000);}
        g_assert_cmpuint(signals,>=,2);g_dbus_connection_signal_unsubscribe(bus,sub);
        g_dbus_connection_close_sync(b,NULL,NULL);g_object_unref(b);expect_request(0x23,TRUE);check_refs(bus,0);
        GDBusConnection *c=connection();method(c,"Start");expect_request(0x21,TRUE);expect_request(0x22,TRUE);
        g_subprocess_send_signal(daemon_process,SIGTERM);expect_request(0x23,TRUE);
        g_assert_true(g_subprocess_wait_check(daemon_process,NULL,&error));g_assert_no_error(error);g_object_unref(c);
        g_print("要求バイト列・参照管理・再検索・測位文・通知間隔・終了処理：成功\n");
    }
    g_subprocess_wait(daemon_process,NULL,NULL);g_object_unref(daemon_process);g_object_unref(bus);close(server);g_unlink(fifo);g_rmdir(dir);return 0;
}
