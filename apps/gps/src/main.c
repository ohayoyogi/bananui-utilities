/* SPDX-License-Identifier: MIT */
#include "location.h"
#include "ui.h"
#include <bananui/systemsoftkeys.h>
#include <glib-unix.h>
#include <glib/gstdio.h>
#include <signal.h>
#include <locale.h>
#include <math.h>
#include <unistd.h>
static struct {
    GMainLoop *loop; bWindow *wnd; GDBusProxy *proxy; GPtrArray *rows;
    gboolean satellites, started; int selected; char *owner, *keep_awake, *notice;
} app;
static GVariant *prop(const char *name) {return app.proxy?g_dbus_proxy_get_cached_property(app.proxy,name):NULL;}
static double value(const char *name)
{g_autoptr(GVariant) v=prop(name);return v && g_variant_is_of_type(v,G_VARIANT_TYPE_DOUBLE)?g_variant_get_double(v):NAN;}
static guint count(const char *name)
{g_autoptr(GVariant) v=prop(name);return v && g_variant_is_of_type(v,G_VARIANT_TYPE_UINT32)?g_variant_get_uint32(v):0;}
static char *text(const char *name)
{g_autoptr(GVariant) v=prop(name);return v && g_variant_is_of_type(v,G_VARIANT_TYPE_STRING)?g_variant_dup_string(v,NULL):g_strdup("");}
static char *quantity(const char *name,const char *format)
{double n=value(name);return isfinite(n)?g_strdup_printf(format,n):g_strdup("未取得");}
static void redraw(void) {if(app.wnd)bRequestFrame(app.wnd);}
static void notice(const char *s) {g_free(app.notice);app.notice=g_strdup(s);redraw();}
static void start_reply(GObject *object,GAsyncResult *result,gpointer data)
{
    GError *error=NULL;g_autoptr(GVariant) reply=g_dbus_connection_call_finish(G_DBUS_CONNECTION(object),result,&error);
    if(!reply){notice("測位を開始できません。サービスを確認してください");g_clear_error(&error);}else {app.started=TRUE;notice("");}
}
static void owner_changed(GObject *object,GParamSpec *pspec,gpointer data)
{
    g_autofree char *owner=g_dbus_proxy_get_name_owner(app.proxy);
    if(g_strcmp0(owner,app.owner)==0)return;
    g_free(app.owner);app.owner=g_strdup(owner);app.started=FALSE;
    if(owner)g_dbus_connection_call(g_dbus_proxy_get_connection(app.proxy),owner,LOCATION_PATH,LOCATION,"Start",NULL,NULL,G_DBUS_CALL_FLAGS_NO_AUTO_START,10000,NULL,start_reply,NULL);
    else notice("位置情報サービスを待っています");
    redraw();
}
static void proxy_ready(GObject *object,GAsyncResult *result,gpointer data);
static void changed(GDBusProxy *proxy,GVariant *props,const char *const *invalidated,gpointer data) {redraw();}
static void proxy_ready(GObject *object,GAsyncResult *result,gpointer data)
{
    GError *error=NULL;app.proxy=g_dbus_proxy_new_for_bus_finish(result,&error);
    if(!app.proxy){notice("位置情報サービスに接続できません");g_clear_error(&error);return;}
    g_signal_connect(app.proxy,"notify::g-name-owner",G_CALLBACK(owner_changed),NULL);
    g_signal_connect(app.proxy,"g-properties-changed",G_CALLBACK(changed),NULL);owner_changed(NULL,NULL,NULL);
}
static const char *system_name(const char *s)
{
    if(g_str_equal(s,"GPS"))return "ＧＰＳ";
    if(g_str_equal(s,"GLONASS"))return "グロナス";
    if(g_str_equal(s,"Galileo"))return "ガリレオ";
    if(g_str_equal(s,"BeiDou"))return "北斗";
    if(g_str_equal(s,"QZSS"))return "みちびき";
    return "その他";
}
static int render(void *param,void *data)
{
    const char *footer=app.satellites?"左右：現在地　上下：衛星\n右：終了":"左：衛星　左右：切替\n右：終了　クリア：戻る";
    if(bSetSystemSoftkeys(app.wnd,app.satellites?"現在地":"衛星","終了","",""))footer="";
    double bottom=ui_background(app.wnd,app.satellites?"衛星の受信状況":"現在地",footer);
    cairo_t *cr=app.wnd->renderer;g_ptr_array_set_size(app.rows,0);
    g_autofree char *fix=text("Fix"),*utc=text("UTC");
    gboolean valid=app.owner && (g_str_equal(fix,"2D") || g_str_equal(fix,"3D"));
    const char *state=valid?fix:"測位中";
    if(!app.owner)state="接続待ち";
    if(app.satellites) {
        g_autofree char *summary=g_strdup_printf("使用 %u ／ 見えている衛星 %u",count("SatellitesUsed"),count("SatellitesInView"));
        ui_line(cr,summary,10,50,app.wnd->width-20,13);
        g_autoptr(GVariant) sats=prop("Satellites");
        if(sats && g_variant_is_of_type(sats,G_VARIANT_TYPE("a(sudddb)"))) {
            GVariantIter iter;const char *system;guint prn;double elev,az,snr;gboolean used;
            g_variant_iter_init(&iter,sats);
            while(g_variant_iter_next(&iter,"(&sudddb)",&system,&prn,&elev,&az,&snr,&used)) {
                g_autofree char *signal=isfinite(snr)?g_strdup_printf("%.0f",snr):g_strdup("未受信");
                g_autofree char *e=isfinite(elev)?g_strdup_printf("%.0f°",elev):g_strdup("不明");
                g_autofree char *a=isfinite(az)?g_strdup_printf("%.0f°",az):g_strdup("不明");
                g_ptr_array_add(app.rows,g_strdup_printf("%s %u%s　信号 %s\n仰角 %s　方位 %s",system_name(system),prn,used?" ●":"",signal,e,a));
            }
        }
        if(!app.rows->len)g_ptr_array_add(app.rows,g_strdup("衛星を探しています\n窓際や屋外でお待ちください"));
        app.selected=CLAMP(app.selected,0,(int)app.rows->len-1);ui_list(app.wnd,app.rows,app.selected,77,bottom);
    }else {
        cairo_set_source_rgb(cr,.45,.9,.78);ui_line(cr,state,10,49,app.wnd->width-20,22);
        g_autofree char *lat=valid?quantity("Latitude","%.6f°"):g_strdup("未取得");
        g_autofree char *lon=valid?quantity("Longitude","%.6f°"):g_strdup("未取得");
        g_autofree char *alt=valid?quantity("Altitude","%.1f m"):g_strdup("未取得");
        double speed=value("Speed"),hdop=value("HDOP"),age=value("LastFixAge");
        g_autofree char *velocity=valid&&isfinite(speed)?g_strdup_printf("%.1f km/h",speed*3.6):g_strdup("未取得");
        g_autofree char *accuracy=isfinite(hdop)?g_strdup_printf("精度指標 %.1f（ＨＤＯＰ）",hdop):g_strdup("精度指標 未取得");
        g_autofree char *since=isfinite(age)&&age>=0?g_strdup_printf("最終測位から %.0f 秒",age):g_strdup("まだ測位できていません");
        g_ptr_array_add(app.rows,g_strdup_printf("緯度 %s\n経度 %s",lat,lon));
        g_ptr_array_add(app.rows,g_strdup_printf("高度 %s\n速度 %s",alt,velocity));
        g_ptr_array_add(app.rows,g_strdup_printf("%s\n%s",accuracy,since));
        g_ptr_array_add(app.rows,g_strdup_printf("衛星 使用 %u ／ 視野内 %u\n%s",count("SatellitesUsed"),count("SatellitesInView"),*utc?utc:"協定世界時 未取得"));
        ui_list(app.wnd,app.rows,-1,82,MIN(bottom,302));
        cairo_set_source_rgb(cr,.7,.8,.86);
        ui_text(cr,app.notice&&*app.notice?app.notice:valid?"● は測位に使用中の衛星です":"窓際や屋外でお待ちください。\n初回は数分かかります。",10,305,app.wnd->width-20,12);
    }
    return 1;
}
static int keydown(void *param,void *data)
{
    bKeyEvent *event=param;xkb_keysym_t sym=event->sym;
    if(sym==BANANUI_KEY_EndCall || sym==XKB_KEY_F2 || sym==BANANUI_KEY_SoftRight){g_main_loop_quit(app.loop);return 0;}
    if(sym==BANANUI_KEY_Back || sym==XKB_KEY_BackSpace || sym==XKB_KEY_Escape){if(app.satellites)app.satellites=FALSE;else g_main_loop_quit(app.loop);}
    else if(sym==XKB_KEY_Left || sym==XKB_KEY_Right || sym==XKB_KEY_F1 || sym==BANANUI_KEY_SoftLeft || sym==XKB_KEY_Return){if(!event->is_repeat)app.satellites=!app.satellites;}
    else if(sym==XKB_KEY_Up)app.selected=MAX(0,app.selected-1);
    else if(sym==XKB_KEY_Down)app.selected++;
    redraw();return 0;
}
static gboolean stop(gpointer data) {g_main_loop_quit(app.loop);return G_SOURCE_REMOVE;}
static int close_requested(void *p,void *data) {stop(NULL);return 0;}
static void release_awake(void) {if(app.keep_awake)g_unlink(app.keep_awake);}
int main(int argc,char **argv)
{
    setlocale(LC_ALL,"");gboolean session=argc==2 && g_str_equal(argv[1],"--session-bus");
    if(argc>1 && !session){g_printerr("使い方：bananui-gps [--session-bus]\n");return 1;}
    app.loop=g_main_loop_new(NULL,FALSE);app.rows=g_ptr_array_new_with_free_func(g_free);
    app.wnd=bCreateWindow("現在地","org.bananui.Location");if(!app.wnd)return 1;
    bRegisterEventHandler(&app.wnd->keydown,keydown,NULL);bRegisterEventHandler(&app.wnd->redraw,render,NULL);bRegisterEventHandler(&app.wnd->closereq,close_requested,NULL);
    g_autofree char *dir=g_build_filename(g_get_user_runtime_dir(),"keep-awake",NULL);
    g_autofree char *name=g_strdup_printf("bananui-gps-%d",(int)getpid()),*pid=g_strdup_printf("%d\n",(int)getpid());
    app.keep_awake=g_build_filename(dir,name,NULL);
    if(g_mkdir_with_parents(dir,0755)<0 || !g_file_set_contents(app.keep_awake,pid,-1,NULL))notice("画面の点灯維持を設定できません");
    atexit(release_awake);
    g_dbus_proxy_new_for_bus(session?G_BUS_TYPE_SESSION:G_BUS_TYPE_SYSTEM,G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,NULL,LOCATION,LOCATION_PATH,LOCATION,NULL,proxy_ready,NULL);
    g_unix_signal_add(SIGTERM,stop,NULL);g_unix_signal_add(SIGINT,stop,NULL);redraw();g_main_loop_run(app.loop);
    if(app.proxy && app.owner) {
        g_autoptr(GVariant) reply=g_dbus_connection_call_sync(g_dbus_proxy_get_connection(app.proxy),app.owner,LOCATION_PATH,LOCATION,"Stop",NULL,NULL,G_DBUS_CALL_FLAGS_NO_AUTO_START,3000,NULL,NULL);
        /* Closing the connection also releases a Start whose reply was lost. */
        g_dbus_connection_close_sync(g_dbus_proxy_get_connection(app.proxy),NULL,NULL);
    }
    release_awake();return 0;
}
