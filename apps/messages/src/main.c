/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "store.h"
#include "ui.h"
#include <bananui/systemsoftkeys.h>
#include <glib-unix.h>
#include <signal.h>
#include <locale.h>
#include <unistd.h>
#include <stdarg.h>
#define WROOMD "de.abscue.obp.Wroomd"
#define ROOT "/de/abscue/obp/Wroomd"
#define SLOT WROOMD ".Slot"
enum Page { LIST, THREAD, DETAIL, NUMBER, TEXT, REVIEW, SIM, SEND_CONFIRM, DELETE_MESSAGE, DELETE_THREAD };
static struct {
    GMainLoop *loop; bWindow *wnd; GDBusConnection *bus; GFileMonitor *monitor;
    GPtrArray *all, *visible, *rows, *slots; bCard *editor; bInputWidget *input; bStyleSpec input_style;
    enum Page page, origin; int selected, scroll; char *peer, *message_id, *number, *text, *slot, *notice;
    gboolean daemon, modem, busy, retry;
} app;
static void refresh(void);
static void notice(const char *value) { g_free(app.notice);app.notice=g_strdup(value); if(app.wnd) bRequestFrame(app.wnd); }
static void replace(char **dest,const char *value) { g_free(*dest);*dest=g_strdup(value); }
static gboolean peer_is(const Sms *m,const char *peer) { g_autofree char *a=sms_normalize(m->number);g_autofree char *b=sms_normalize(peer);return g_str_equal(a,b); }
static Sms *current(void) { for(guint i=0;i<app.all->len;i++) {Sms *m=g_ptr_array_index(app.all,i);if(g_strcmp0(m->id,app.message_id)==0)return m;}return NULL; }
static const char *state(const Sms *m)
{
    if(g_str_equal(m->status,"pending"))return "送信中";
    if(g_str_equal(m->status,"sent"))return "送信済み";
    if(g_str_equal(m->status,"failed"))return "！送信失敗";
    if(g_str_equal(m->status,"unknown"))return "？結果不明";
    if(g_str_equal(m->status,"partial"))return "受信途中";
    return "受信";
}
static gboolean retryable(const Sms *m) {return m && (g_str_equal(m->status,"failed") || g_str_equal(m->status,"unknown"));}
static void row(const char *format,...)
{va_list args;va_start(args,format);g_ptr_array_add(app.rows,g_strdup_vprintf(format,args));va_end(args);}
static void build_rows(void)
{
    g_ptr_array_set_size(app.rows,0);g_ptr_array_set_size(app.visible,0);
    if(app.page==LIST) {
        g_autoptr(GHashTable) seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
        for(guint i=0;i<app.all->len;i++) {
            Sms *m=g_ptr_array_index(app.all,i);g_autofree char *key=sms_normalize(m->number);
            if(g_hash_table_contains(seen,key))continue;
            g_hash_table_add(seen,g_strdup(key));gboolean unread=FALSE;
            for(guint j=0;j<app.all->len;j++){Sms *n=g_ptr_array_index(app.all,j);if(n->unread && peer_is(n,m->number))unread=TRUE;}
            g_autofree char *name=sms_contact_name(m->number);row("%s%s\n%s　%s",unread?"● ":"",*name?name:"番号不明",state(m),m->text);g_ptr_array_add(app.visible,m);
        }
    } else if(app.page==THREAD) {
        for(guint i=0;i<app.all->len;i++) {Sms *m=g_ptr_array_index(app.all,i);if(peer_is(m,app.peer)){row("%s　%.16s\n%s",state(m),m->time,m->text);g_ptr_array_add(app.visible,m);}}
    } else if(app.page==REVIEW) {
        g_autofree char *name=sms_contact_name(app.number);SmsCount c=sms_count(app.text);
        row("宛先\n%s",name);row("番号\n%s",app.number);row("本文\n%s",app.text);
        row("%u文字分・%u通（%s）",c.units,c.parts,c.gsm?"半角":"日本語");row("送信の確認へ");
    } else if(app.page==SIM) {for(guint i=0;i<app.slots->len;i++)row("回線 %u",i+1);}
    else if(app.page==SEND_CONFIRM){row("取り消す");row("送信する（料金がかかります）");}
    else if(app.page==DELETE_MESSAGE || app.page==DELETE_THREAD){row("取り消す");row(app.page==DELETE_THREAD?"この会話をすべて削除":"このメッセージを削除");}
    app.selected=CLAMP(app.selected,0,MAX(0,(int)app.rows->len-1));
}
static void refresh(void)
{
    GError *error=NULL;g_autoptr(GKeyFile) f=sms_load(&error);
    if(!f){notice(error->message);g_clear_error(&error);return;}
    g_ptr_array_unref(app.all);app.all=sms_list(f);build_rows();bRequestFrame(app.wnd);
}
static void page(enum Page next) {app.page=next;app.selected=0;app.scroll=0;notice("");build_rows();bRequestFrame(app.wnd);}
static void read_thread(void)
{
    GError *error=NULL;if(!sms_change(NULL,app.peer,FALSE,&error)){notice(error->message);g_clear_error(&error);}refresh();
}
static int changed(void *param,void *data){bRequestFrame(app.wnd);return 1;}
static void edit(enum Page next)
{
    if(app.editor){bUnfocusCard(app.wnd,app.editor);bDestroyCard(app.editor);app.editor=NULL;app.input=NULL;}
    app.input=bCreateInputWidget(next==TEXT?"wrap-input":"input",next==TEXT?B_INPUT_MODE_NORMAL:B_INPUT_MODE_PHONE,next==TEXT?B_INPUT_FLAG_MULTILINE_WRAP:B_INPUT_FLAG_NONE);
    if(!app.input){notice("入力欄を作れません");return;}
    app.editor=bCreateCard("messages input");bAddBox(app.editor->box,app.input->box);bTranslateCard(app.editor,0,62,0);
    bRegisterEventHandler(&app.input->change,changed,NULL);
    bSetInputText(app.input,next==TEXT?app.text:app.number);page(next);bFocusCard(app.wnd,app.editor);bFocusBox(app.wnd,app.editor,app.input->box);
}
static void leave_edit(void){if(app.editor)bUnfocusCard(app.wnd,app.editor);}
static void compose(gboolean retry)
{
    app.retry=retry;app.origin=app.page;Sms *m=current();
    replace(&app.number,app.peer?app.peer:"");replace(&app.text,retry&&m?m->text:"");
    if(app.peer && *app.peer)edit(TEXT);else edit(NUMBER);
}
static void sent_reply(GObject *object,GAsyncResult *result,gpointer data)
{
    GError *error=NULL;g_autoptr(GVariant) reply=g_dbus_connection_call_finish(G_DBUS_CONNECTION(object),result,&error);app.busy=FALSE;
    if(!reply){
        // No automatic retry, even if the reply was lost after modem acceptance.
        notice("送信要求の結果を確認できません。保存履歴と通信ログを確認してください。自動再送はしません");
        g_printerr("送信要求：%s\n",error->message);g_clear_error(&error);
    }else{const char *ref;g_variant_get(reply,"(&s)",&ref);g_print("送信受付番号：%s\n",ref);notice("送信処理を受け付けました。結果は履歴で確認できます");}
    refresh();
}
static void send_now(void)
{
    if(app.busy || !app.daemon || !app.modem || !app.slot){notice("保存・通信サービスと回線を確認してください");return;}
    app.busy=TRUE;replace(&app.peer,app.number);page(THREAD);
    g_dbus_connection_call(app.bus,WROOMD,app.slot,SLOT,"SendMessage",g_variant_new("(ss)",app.number,app.text),G_VARIANT_TYPE("(s)"),G_DBUS_CALL_FLAGS_NO_AUTO_START,15000,NULL,sent_reply,NULL);
    notice("送信を要求しています。繰り返し送信しないでください");
}
static void prepare_send(void)
{
    SmsCount c=sms_count(app.text);
    if(!c.valid || !c.parts){notice("本文を確認してください。補助文字は使えません（最大255通）");return;}
    if(app.busy || !app.daemon || !app.modem){notice("保存・通信サービスを起動してください");return;}
    if(!app.slots->len){notice("送信できる回線がありません");return;}
    if(app.slots->len>1){page(SIM);return;}
    replace(&app.slot,g_ptr_array_index(app.slots,0));page(SEND_CONFIRM);
}
static void back(void)
{
    switch(app.page){
    case LIST:g_main_loop_quit(app.loop);break;
    case THREAD:g_clear_pointer(&app.peer,g_free);page(LIST);break;
    case DETAIL:page(THREAD);break;
    case REVIEW:edit(TEXT);break;
    case SIM:case SEND_CONFIRM:page(REVIEW);break;
    case DELETE_MESSAGE:page(DETAIL);break;
    case DELETE_THREAD:page(app.origin);break;
    default:page(app.origin);break;
    }
}
static int keydown(void *param,void *data)
{
    bKeyEvent *event=param;
    xkb_keysym_t sym=event->sym;
    gboolean left=sym==BANANUI_KEY_SoftLeft || sym==XKB_KEY_F1;
    gboolean right=sym==BANANUI_KEY_SoftRight || sym==XKB_KEY_F2;
    if(sym==BANANUI_KEY_EndCall){g_main_loop_quit(app.loop);return 0;}
    if(app.page==NUMBER || app.page==TEXT){
        if(right || sym==XKB_KEY_Escape){leave_edit();page(app.origin);return 0;}
        if(event->is_repeat && sym==XKB_KEY_Return)return 0;
        if(!app.input->active && sym==XKB_KEY_Return){
            bFocusBox(app.wnd,app.editor,app.input->box);bRequestFrame(app.wnd);return 0;
        }
        if(!app.input->active && sym==BANANUI_KEY_Back){leave_edit();page(app.origin);return 0;}
        if(app.input->active || !left)return 1;
        g_autofree char *value=bGetInputText(app.input);
        if(app.page==NUMBER){
            g_autofree char *number=sms_normalize(value);const char *digits=*number=='+'?number+1:number;
            if(!*digits || strlen(digits)>20 || strspn(digits,"0123456789")!=strlen(digits)){notice("宛先は20桁以内の半角数字で入力してください");return 0;}
            replace(&app.number,value);leave_edit();edit(TEXT);
        }else{replace(&app.text,value);leave_edit();page(REVIEW);}
        return 0;
    }
    if(sym==BANANUI_KEY_Back || sym==XKB_KEY_Escape){back();return 0;}
    if(app.page==DETAIL){
        if(sym==XKB_KEY_Up)app.scroll=MAX(0,app.scroll-60);
        else if(sym==XKB_KEY_Down)app.scroll+=60;
        else if(left){Sms *m=current();if(m && !g_str_equal(m->status,"pending"))compose(retryable(m));}
        else if(right)page(DELETE_MESSAGE);
        bRequestFrame(app.wnd);return 0;
    }
    if(sym==XKB_KEY_Up)app.selected=MAX(0,app.selected-1);
    else if(sym==XKB_KEY_Down)app.selected=MIN(MAX(0,(int)app.rows->len-1),app.selected+1);
    else if(left && (app.page==LIST || app.page==THREAD)){if(app.page==LIST)g_clear_pointer(&app.peer,g_free);compose(FALSE);}
    else if(right && (app.page==LIST || app.page==THREAD)){
        if(app.page==LIST && app.visible->len){Sms *m=g_ptr_array_index(app.visible,app.selected);replace(&app.peer,m->number);}
        if(app.peer){app.origin=app.page;page(DELETE_THREAD);}
    }else if(right && app.page==REVIEW)prepare_send();
    else if(sym==XKB_KEY_Return){
        if(app.page==LIST && app.visible->len){Sms *m=g_ptr_array_index(app.visible,app.selected);replace(&app.peer,m->number);page(THREAD);read_thread();}
        else if(app.page==THREAD && app.visible->len){Sms *m=g_ptr_array_index(app.visible,app.selected);replace(&app.message_id,m->id);page(DETAIL);}
        else if(app.page==REVIEW){if(app.selected<2)edit(NUMBER);else if(app.selected==2)edit(TEXT);else prepare_send();}
        else if(app.page==SIM){replace(&app.slot,g_ptr_array_index(app.slots,app.selected));page(SEND_CONFIRM);}
        else if(app.page==SEND_CONFIRM){if(app.selected==1)send_now();else page(REVIEW);}
        else if(app.page==DELETE_MESSAGE || app.page==DELETE_THREAD){
            enum Page before=app.page;
            if(app.selected==1){GError *error=NULL;gboolean ok=sms_change(before==DELETE_MESSAGE?app.message_id:NULL,before==DELETE_THREAD?app.peer:NULL,TRUE,&error);
                if(!ok){notice(error->message);g_clear_error(&error);return 0;}
                if(before==DELETE_THREAD){g_clear_pointer(&app.peer,g_free);page(LIST);}else page(THREAD);refresh();
            }else back();
        }
    }
    bRequestFrame(app.wnd);return 0;
}
static void full_text(cairo_t *cr,const char *text,int width,int top,int bottom)
{
    PangoLayout *layout=ui_layout(cr,text,width,15,FALSE);pango_layout_set_height(layout,-1);pango_layout_set_ellipsize(layout,PANGO_ELLIPSIZE_NONE);
    int w,h;pango_layout_get_pixel_size(layout,&w,&h);app.scroll=CLAMP(app.scroll,0,MAX(0,h-(bottom-top)));
    cairo_save(cr);cairo_rectangle(cr,8,top,width,bottom-top);cairo_clip(cr);cairo_move_to(cr,10,top-app.scroll);pango_cairo_show_layout(cr,layout);cairo_restore(cr);g_object_unref(layout);
}
static int render(void *param,void *data)
{
    const char *title="メッセージ",*footer="左：新規　右：会話削除";
    g_autofree char *name=app.peer?sms_contact_name(app.peer):NULL;
    if(app.page==THREAD){title=name;footer="左：返信　決定：本文　右：削除";}
    if(app.page==DETAIL){title=name;footer=retryable(current())?"左：再送　右：削除　上下：本文":"左：返信　右：削除　上下：本文";}
    if(app.page==NUMBER){title="宛先を入力";footer=app.input->active?"決定：確定／入力終了　右：取消":"左：本文へ  決定：再編集\n右：取消";}
    if(app.page==TEXT){title="本文を入力";footer=app.input->active?"左下：改行  決定：確定／終了\n右：取消":"左：確認へ  決定：再編集\n右：取消";}
    if(app.page==REVIEW){title="送信内容";footer="決定：編集／確認　右：送信へ";}
    if(app.page==SIM){title="送信する回線";footer="決定：選択　クリア：戻る";}
    if(app.page==SEND_CONFIRM){title="送信しますか";footer="決定：選択　クリア：取消";}
    if(app.page==DELETE_THREAD || app.page==DELETE_MESSAGE){title="削除しますか";footer="決定：選択　クリア：取消";}
    const char *tl="", *tr="", *bl="";
    if(app.page==LIST){tl="新規";tr="削除";}
    else if(app.page==THREAD){tl="返信";tr="削除";}
    else if(app.page==DETAIL){Sms *m=current();if(m && !g_str_equal(m->status,"pending"))tl=retryable(m)?"再送":"返信";tr="削除";}
    else if(app.page==NUMBER || app.page==TEXT){
        tr="取消";
        if(app.input->active && app.page==TEXT)bl="改行";
        if(!app.input->active)tl=app.page==NUMBER?"本文へ":"確認へ";
    }else if(app.page==REVIEW)tr="送信へ";
    if(bSetSystemSoftkeys(app.wnd,tl,tr,bl,"")) footer="";
    build_rows();double bottom=ui_background(app.wnd,title,footer);cairo_t *cr=app.wnd->renderer;
    if(app.notice && *app.notice){bottom-=55;cairo_set_source_rgb(cr,1,.8,.45);ui_text(cr,app.notice,10,bottom,app.wnd->width-20,12);}
    if(app.page==NUMBER || app.page==TEXT){
        cairo_set_source_rgb(cr,.8,.9,.96);
        if(app.page==TEXT){g_autofree char *text=bGetInputText(app.input);SmsCount c=sms_count(text);
            g_autofree char *count=g_strdup_printf("%ld文字・%u文字分／%u通\n%s：1通%u・連結時%u文字分",g_utf8_strlen(text,-1),c.units,c.parts,c.gsm?"半角":"日本語",c.gsm?160:70,c.gsm?153:67);
            ui_text(cr,count,10,bottom-83,app.wnd->width-20,12);
            if(!c.valid)ui_text(cr,"送信できない文字・長さです",10,bottom-108,app.wnd->width-20,12);
            // The input content scrolls to the cursor inside this fixed viewport.
            app.input_style.override_max_height=1;
            app.input_style.items.max_height=MAX(50,bottom-165);
            app.input_style.override_clip=1;app.input_style.items.clip=1;
            app.input->box->custom_style=&app.input_style;
        }
        ui_text(cr,"＃：切替　クリア：削除\n長押し：文節削除",10,bottom-35,app.wnd->width-20,11);
        bRenderCard(app.wnd,app.editor);return 1;
    }
    if(app.page==DETAIL){Sms *m=current();if(m){
        g_autofree char *body=g_strdup_printf("%s\n%s\n%s\n\n%s\n\n%s",m->number,state(m),m->time,m->text,m->detail);
        cairo_set_source_rgb(cr,.94,.97,1);full_text(cr,body,app.wnd->width-20,53,bottom-8);
    }else{cairo_set_source_rgb(cr,.8,.9,.96);ui_text(cr,"削除されたメッセージです",10,60,app.wnd->width-20,14);}return 1;}
    double top=51;
    if(app.page==SEND_CONFIRM){SmsCount c=sms_count(app.text);g_autofree char *warning=g_strdup_printf("%s\n%u通分の料金がかかります。%s",app.number,c.parts,app.retry?"再送は重複する場合があります。":"送信済みは取消できません。");
        cairo_set_source_rgb(cr,1,.82,.55);ui_text(cr,warning,10,top,app.wnd->width-20,13);top+=83;
    }
    if(app.page==LIST){cairo_set_source_rgb(cr,.6,.78,.84);ui_line(cr,app.daemon&&app.modem?"● 保存・通信サービス接続中":"保存・通信サービス未接続",10,top,app.wnd->width-20,11);top+=27;}
    ui_list(app.wnd,app.rows,app.selected,top,bottom-4);
    if(!app.rows->len){cairo_set_source_rgb(cr,.7,.8,.86);ui_text(cr,"メッセージはありません\n左ソフトで新しく作成できます",10,top+15,app.wnd->width-20,14);}
    return 1;
}
static void slots_reply(GObject *object,GAsyncResult *result,gpointer data)
{
    GError *error=NULL;g_autoptr(GVariant) reply=g_dbus_connection_call_finish(G_DBUS_CONNECTION(object),result,&error);
    g_ptr_array_set_size(app.slots,0);
    if(reply){GVariantIter *objects;g_variant_get(reply,"(a{oa{sa{sv}}})",&objects);const char *path;GVariant *interfaces;
        while(g_variant_iter_next(objects,"{&o@a{sa{sv}}}",&path,&interfaces)){
            GVariant *props=g_variant_lookup_value(interfaces,SLOT,G_VARIANT_TYPE("a{sv}"));
            if(props){gboolean present=FALSE;const char *lock="none";g_variant_lookup(props,"CardPresent","b",&present);g_variant_lookup(props,"Lock","&s",&lock);
                if(present && g_str_equal(lock,"none"))g_ptr_array_add(app.slots,g_strdup(path));
                g_variant_unref(props);}
            g_variant_unref(interfaces);
        }g_variant_iter_free(objects);
    }else{notice("回線情報を読み取れません");g_clear_error(&error);}bRequestFrame(app.wnd);
}
static void query_slots(void){if(app.modem)g_dbus_connection_call(app.bus,WROOMD,ROOT,"org.freedesktop.DBus.ObjectManager","GetManagedObjects",NULL,G_VARIANT_TYPE("(a{oa{sa{sv}}})"),G_DBUS_CALL_FLAGS_NO_AUTO_START,10000,NULL,slots_reply,NULL);}
static void available(GDBusConnection *conn,const char *name,const char *owner,gpointer data)
{if(g_str_equal(name,WROOMD)){app.modem=TRUE;query_slots();}else app.daemon=TRUE;bRequestFrame(app.wnd);}
static void unavailable(GDBusConnection *conn,const char *name,gpointer data)
{if(g_str_equal(name,WROOMD)){app.modem=FALSE;g_ptr_array_set_size(app.slots,0);}else app.daemon=FALSE;bRequestFrame(app.wnd);}
static void topology(GDBusConnection *c,const char *s,const char *p,const char *i,const char *signal,GVariant *params,gpointer data){query_slots();}
static void file_changed(GFileMonitor *m,GFile *file,GFile *other,GFileMonitorEvent event,gpointer data)
{
    g_autofree char *name=g_file_get_basename(file);
    if(g_strcmp0(name,"sms.ini")==0 || g_strcmp0(name,"contacts.ini")==0){refresh();if(app.peer && (app.page==THREAD || app.page==DETAIL))read_thread();}
}
static gboolean stop(gpointer data){g_main_loop_quit(app.loop);return G_SOURCE_REMOVE;}
static int close_requested(void *param,void *data){g_main_loop_quit(app.loop);return 0;}
int main(int argc,char **argv)
{
    setlocale(LC_ALL, "");
    gboolean session=argc==2 && g_str_equal(argv[1],"--session-bus");
    if(argc>1 && !session){g_printerr("使い方：kyf31-messages [--session-bus]\n");return 1;}
    signal(SIGPIPE,SIG_IGN);GError *error=NULL;int lock=sms_lock("messages-app.lock",TRUE,&error);
    if(lock<0){g_printerr("起動できません：%s\n",error->message);g_clear_error(&error);return 1;}
    app.loop=g_main_loop_new(NULL,FALSE);app.all=g_ptr_array_new_with_free_func((GDestroyNotify)sms_free);app.visible=g_ptr_array_new();app.rows=g_ptr_array_new_with_free_func(g_free);app.slots=g_ptr_array_new_with_free_func(g_free);
    app.number=g_strdup("");app.text=g_strdup("");app.wnd=bCreateWindow("メッセージ","kyf31-messages");if(!app.wnd){close(lock);return 1;}
    bRegisterEventHandler(&app.wnd->keydown,keydown,NULL);bRegisterEventHandler(&app.wnd->redraw,render,NULL);bRegisterEventHandler(&app.wnd->closereq,close_requested,NULL);
    app.bus=g_bus_get_sync(session?G_BUS_TYPE_SESSION:G_BUS_TYPE_SYSTEM,NULL,&error);
    guint watch=0,daemon_watch=0,objects=0,properties=0;
    if(app.bus){watch=g_bus_watch_name_on_connection(app.bus,WROOMD,G_BUS_NAME_WATCHER_FLAGS_NONE,available,unavailable,NULL,NULL);
        daemon_watch=g_bus_watch_name_on_connection(app.bus,"de.abscue.obp.Messages",G_BUS_NAME_WATCHER_FLAGS_NONE,available,unavailable,NULL,NULL);
        objects=g_dbus_connection_signal_subscribe(app.bus,WROOMD,"org.freedesktop.DBus.ObjectManager",NULL,ROOT,NULL,G_DBUS_SIGNAL_FLAGS_NONE,topology,NULL,NULL);
        properties=g_dbus_connection_signal_subscribe(app.bus,WROOMD,"org.freedesktop.DBus.Properties","PropertiesChanged",NULL,SLOT,G_DBUS_SIGNAL_FLAGS_NONE,topology,NULL,NULL);
    }else{notice("D-Busに接続できません。履歴の表示のみ利用できます");g_clear_error(&error);}
    g_autoptr(GFile) dir=g_file_new_for_path(sms_dir());app.monitor=g_file_monitor_directory(dir,G_FILE_MONITOR_NONE,NULL,&error);
    if(app.monitor)g_signal_connect(app.monitor,"changed",G_CALLBACK(file_changed),NULL);else{notice("履歴の変更を監視できません");g_clear_error(&error);}
    g_unix_signal_add(SIGTERM,stop,NULL);g_unix_signal_add(SIGINT,stop,NULL);refresh();g_main_loop_run(app.loop);
    if(watch)g_bus_unwatch_name(watch);
    if(daemon_watch)g_bus_unwatch_name(daemon_watch);
    if(app.bus){g_dbus_connection_signal_unsubscribe(app.bus,objects);g_dbus_connection_signal_unsubscribe(app.bus,properties);}
    // Async D-Bus callbacks live until process exit; UI objects are no longer used.
    close(lock);return 0;
}
