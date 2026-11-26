/* SPDX-License-Identifier: MIT */
#include "ui.h"
#include <bananui/systemsoftkeys.h>
#include "store.h"
#include <glib-unix.h>
#include <locale.h>
#include <stdarg.h>
#include <unistd.h>
#define SERVICE "de.abscue.obp.Wroomd"
#define ROOT "/de/abscue/obp/Wroomd"
#define SLOT SERVICE ".Slot"
enum Page { CONTACTS, HISTORY, DETAIL, HDETAIL, EDIT, FIELD, SEARCH, MENU, CONFIRM, NUMBERS, SLOTS, VALUE };
static const char *labels[] = {"携帯", "自宅", "勤務", "その他"};
static struct {
    bWindow *wnd; GMainLoop *loop; bCard *editor; bInputWidget *input;
    GPtrArray *contacts, *history, *rows, *visible, *slots;
    GDBusObjectManager *manager; GFileMonitor *monitor;
    Contact *edit;
    enum Page page, parent, input_parent, confirm_parent;
    int selected, field, action, number_index[3], number_count, value_scroll, value_height;
    char *current, *history_id, *query, *status, *dial_number;
    gboolean contacts_ok, history_ok, dialing;
} app;
static void refresh(void);
static void message(const char *s) { g_free(app.status); app.status = g_strdup(s); }
static void row(const char *format, ...)
{
    va_list args; va_start(args, format); g_ptr_array_add(app.rows, g_strdup_vprintf(format, args)); va_end(args);
}
static Contact *current_contact(void)
{
    for (guint i = 0; i < app.contacts->len; i++) {
        Contact *c = g_ptr_array_index(app.contacts, i);
        if (g_strcmp0(c->id, app.current) == 0) return c;
    }
    return NULL;
}
static CallRecord *current_record(void)
{
    for (guint i = 0; i < app.history->len; i++) {
        CallRecord *r = g_ptr_array_index(app.history, i);
        if (g_strcmp0(r->id, app.history_id) == 0) return r;
    }
    return NULL;
}
static const char *direction(CallRecord *r)
{
    return g_str_equal(r->direction, "missed") ? "不在着信" : g_str_equal(r->direction, "incoming") ? "着信" : "発信";
}
static char *date(CallRecord *r)
{
    g_autoptr(GDateTime) t = g_date_time_new_from_unix_local(r->started);
    return t ? g_date_time_format(t, "%Y/%m/%d %H:%M") : g_strdup("日時不明");
}
static gboolean matches(Contact *c)
{
    g_autofree char *q = reading_key(app.query);
    g_autofree char *name = reading_key(c->name), *reading = reading_key(c->reading);
    if (!*q || strstr(name, q) || strstr(reading, q)) return TRUE;
    g_autofree char *num = number_normalize(app.query);
    if (!*num) return FALSE;
    for (int i = 0; i < 3; i++) {
        g_autofree char *n = number_normalize(c->number[i]);
        if (strstr(n, num)) return TRUE;
    }
    return FALSE;
}
static void navigate(enum Page p) { app.page = p; app.selected = 0; refresh(); }
static void load_contacts(void)
{
    GError *e = NULL; GPtrArray *a = contacts_load(&e); app.contacts_ok = a != NULL;
    if (a) { g_ptr_array_unref(app.contacts); app.contacts = a; }
    else { message("電話帳を読み込めません。ファイルを確認してください"); g_clear_error(&e); }
}
static void load_history(void)
{
    GError *e = NULL; GPtrArray *a = history_load(&e); app.history_ok = a != NULL;
    if (a) { g_ptr_array_unref(app.history); app.history = a; }
    else { message("履歴を読み込めません。ファイルを確認してください"); g_clear_error(&e); }
}
static void select_contact(void)
{
    if (app.selected < 0 || (guint)app.selected >= app.visible->len) { g_clear_pointer(&app.current, g_free); return; }
    Contact *c = g_ptr_array_index(app.visible, app.selected);
    g_free(app.current); app.current = g_strdup(c->id);
}
static void select_record(void)
{
    if (app.selected < 0 || (guint)app.selected >= app.history->len) { g_clear_pointer(&app.history_id, g_free); return; }
    CallRecord *r = g_ptr_array_index(app.history, app.selected);
    g_free(app.history_id); app.history_id = g_strdup(r->id);
}
static char **edit_value(int field)
{
    if (field == 0) return &app.edit->name;
    if (field == 1) return &app.edit->reading;
    if (field == 8) return &app.edit->memo;
    return &app.edit->number[(field - 3) / 2];
}
static const char *field_title(int field)
{
    return field == 0 ? "名前" : field == 1 ? "読み（かな）" : field == 8 ? "メモ" : "電話番号";
}
static int input_changed(void *param, void *data)
{
    if (app.page == SEARCH) {
        g_free(app.query); app.query = g_strdup(param); app.selected = 0; refresh();
    }
    return 1;
}
static void input_open(gboolean search)
{
    if (app.editor) { bUnfocusCard(app.wnd, app.editor); bDestroyCard(app.editor); app.editor = NULL; }
    app.input_parent = app.page;
    app.input = bCreateInputWidget("input", (search ? !*app.query : app.field < 2 || app.field == 8) ? B_INPUT_MODE_NORMAL : B_INPUT_MODE_PHONE, B_INPUT_FLAG_NONE);
    if (!app.input) { message("入力欄を作れません"); return; }
    app.editor = bCreateCard("contacts input"); bAddBox(app.editor->box, app.input->box);
    bTranslateCard(app.editor, 0, 55, 0);
    bSetInputText(app.input, search ? app.query : *edit_value(app.field));
    bRegisterEventHandler(&app.input->change, input_changed, NULL);
    app.page = search ? SEARCH : FIELD;
    bFocusCard(app.wnd, app.editor); bFocusBox(app.wnd, app.editor, app.input->box);
    refresh();
}
static void input_leave(gboolean save)
{
    if (save) {
        g_autofree char *s = bGetInputText(app.input);
        g_strstrip(s);
        if (app.page == SEARCH) { g_free(app.query); app.query = g_strdup(s); }
        else {
            int limit = app.field == 8 ? 2048 : app.field == 0 || app.field == 1 ? 128 : 64;
            if (g_utf8_strlen(s, -1) > limit) { message("文字数が多すぎます"); refresh(); return; }
            char **target = edit_value(app.field); g_free(*target); *target = g_strdup(s);
        }
    } else if (app.page == SEARCH) { g_free(app.query); app.query = g_strdup(""); }
    bUnfocusCard(app.wnd, app.editor); app.page = app.input_parent; refresh();
}
static void edit_open(gboolean existing, const char *number)
{
    if (!app.contacts_ok) { message("電話帳ファイルを修復してから登録してください"); refresh(); return; }
    if (app.edit) contact_free(app.edit);
    Contact *c = existing ? current_contact() : NULL;
    app.edit = c ? contact_copy(c) : contact_new();
    if (number) { g_free(app.edit->number[0]); app.edit->number[0] = g_strdup(number); }
    navigate(EDIT);
}
static gboolean save_edit(void)
{
    if (!*app.edit->name) { message("名前を入力してください"); return FALSE; }
    GPtrArray *copy = g_ptr_array_new_with_free_func((GDestroyNotify)contact_free);
    for (guint i = 0; i < app.contacts->len; i++) {
        Contact *c = g_ptr_array_index(app.contacts, i);
        if (!g_str_equal(c->id, app.edit->id)) g_ptr_array_add(copy, contact_copy(c));
    }
    g_ptr_array_add(copy, contact_copy(app.edit));
    GError *e = NULL; gboolean ok = contacts_save(copy, &e); g_ptr_array_unref(copy);
    if (!ok) { message("保存できません。保存領域を確認してください"); g_clear_error(&e); return FALSE; }
    load_contacts(); message("保存しました"); navigate(CONTACTS); return TRUE;
}
static void dial_done(GObject *source, GAsyncResult *res, gpointer data)
{
    GError *e = NULL; GVariant *reply = g_dbus_proxy_call_finish(G_DBUS_PROXY(source), res, &e);
    app.dialing = FALSE;
    if (reply) { g_variant_unref(reply); message("発信しました"); }
    else { message("発信できません。回線の状態を確認してください"); g_clear_error(&e); }
    refresh();
}
static void dial_slot(GDBusProxy *slot)
{
    if (app.dialing) return;
    app.dialing = TRUE; message("発信しています");
    g_dbus_proxy_call(slot, "Dial", g_variant_new("(s)", app.dial_number), G_DBUS_CALL_FLAGS_NONE, 30000, NULL, dial_done, NULL);
}
static void dial(const char *number)
{
    if (!number || !*number || app.dialing) { message("発信する番号がありません"); refresh(); return; }
    g_free(app.dial_number); app.dial_number = number_normalize(number);
    for (const char *p = app.dial_number; *p; p++) {
        if (!g_ascii_isdigit(*p) && *p != '+' && *p != '*' && *p != '#') {
            message("番号は数字・＋・＊・＃で入力してください"); refresh(); return;
        }
    }
    g_ptr_array_set_size(app.slots, 0);
    if (app.manager) {
        GList *objects = g_dbus_object_manager_get_objects(app.manager);
        for (GList *l = objects; l; l = l->next) {
            GDBusInterface *iface = g_dbus_object_get_interface(l->data, SLOT);
            if (!iface) continue;
            GDBusProxy *slot = G_DBUS_PROXY(iface);
            g_autoptr(GVariant) present = g_dbus_proxy_get_cached_property(slot, "CardPresent");
            g_autoptr(GVariant) lock = g_dbus_proxy_get_cached_property(slot, "Lock");
            g_autoptr(GVariant) priority = g_dbus_proxy_get_cached_property(slot, "Priority");
            if (priority && g_variant_get_uint32(priority) > 0 && present && g_variant_get_boolean(present) && lock && g_str_equal(g_variant_get_string(lock, NULL), "none")) g_ptr_array_add(app.slots, slot);
            else g_object_unref(slot);
        }
        g_list_free_full(objects, g_object_unref);
    }
    if (!app.slots->len) { message("発信可能な回線がありません"); refresh(); return; }
    if (app.slots->len == 1) { dial_slot(g_ptr_array_index(app.slots, 0)); refresh(); }
    else { app.parent = app.page; navigate(SLOTS); }
}
static void call_selected(void)
{
    if (app.page == CONTACTS) select_contact();
    if (app.page == HISTORY) select_record();
    if (app.page == HISTORY || app.page == HDETAIL) { CallRecord *r = current_record(); if (r) dial(r->number); }
    else if (app.page == CONTACTS || app.page == DETAIL || app.page == NUMBERS) {
        Contact *c = current_contact(); if (!c) return;
        int n = 0, index = 0;
        for (int i = 0; i < 3; i++) if (*c->number[i]) { index = i; n++; }
        if (!n) { message("電話番号が登録されていません"); refresh(); }
        else if (app.page == NUMBERS || (app.page == DETAIL && app.selected < app.number_count)) dial(c->number[app.number_index[app.selected]]);
        else if (n == 1) dial(c->number[index]);
        else navigate(NUMBERS);
    }
}
static void menu_open(void)
{
    if (app.page == CONTACTS) select_contact();
    if (app.page == HISTORY) select_record();
    app.parent = app.page; navigate(MENU);
}
static void confirm(int action)
{
    app.action = action; app.confirm_parent = app.parent; navigate(CONFIRM); /* Cancel is selected initially. */
}
static void delete_confirmed(void)
{
    GError *e = NULL; gboolean ok = FALSE;
    if (app.action == 0 && app.contacts_ok) {
        GPtrArray *copy = g_ptr_array_new_with_free_func((GDestroyNotify)contact_free);
        for (guint i = 0; i < app.contacts->len; i++) {
            Contact *c = g_ptr_array_index(app.contacts, i);
            if (g_strcmp0(c->id, app.current)) g_ptr_array_add(copy, contact_copy(c));
        }
        ok = contacts_save(copy, &e); g_ptr_array_unref(copy);
        if (ok) load_contacts();
    } else if (app.action != 0 && app.history_ok) {
        ok = history_delete(app.action == 2 ? NULL : app.history_id, &e); if (ok) load_history();
    }
    if (ok) { message("削除しました"); navigate(app.action == 0 ? CONTACTS : HISTORY); }
    else { message("削除できません。保存ファイルを確認してください"); g_clear_error(&e); refresh(); }
}
static void menu_activate(void)
{
    int n = app.selected; enum Page p = app.parent;
    if (p == CONTACTS) {
        if (n == 0) edit_open(FALSE, NULL);
        else if (n == 1) { app.page = CONTACTS; input_open(TRUE); }
        else if (n == 2) { g_free(app.query); app.query = g_strdup(""); navigate(CONTACTS); }
        else navigate(HISTORY);
    } else if (p == DETAIL) {
        if (n == 0) edit_open(TRUE, NULL); else confirm(0);
    } else {
        CallRecord *r = current_record();
        if (n == 0) { if (r) edit_open(FALSE, r->number); else { message("履歴を選択してください"); navigate(HISTORY); } }
        else if (n == 1) { if (r) confirm(1); }
        else if (n == 2) confirm(2);
        else navigate(CONTACTS);
    }
}
static void refresh(void)
{
    g_ptr_array_set_size(app.rows, 0);
    Contact *c = current_contact(); CallRecord *r = current_record();
    switch (app.page) {
    case CONTACTS: case SEARCH:
        g_ptr_array_set_size(app.visible, 0);
        for (guint i = 0; i < app.contacts->len; i++) {
            Contact *v = g_ptr_array_index(app.contacts, i); if (!matches(v)) continue;
            g_ptr_array_add(app.visible, v); row("%s\n%s", v->name, *v->reading ? v->reading : "読み未登録");
        }
        break;
    case HISTORY:
        for (guint i = 0; i < app.history->len; i++) {
            CallRecord *v = g_ptr_array_index(app.history, i); Contact *known = contacts_match(app.contacts, v->number);
            g_autofree char *when = date(v);
            row("%s　%s\n%s\n%s　%" G_GINT64_FORMAT "分%" G_GINT64_FORMAT "秒", direction(v), known ? known->name : "未登録", *v->number ? v->number : "番号非通知", when, v->duration / 60, v->duration % 60);
        }
        break;
    case DETAIL: case NUMBERS:
        app.number_count = 0;
        if (c) {
            for (int i = 0; i < 3; i++) if (*c->number[i]) {
                app.number_index[app.number_count++] = i; row("%s\n%s", labels[c->label[i]], c->number[i]);
            }
            if (app.page == DETAIL) { row("読み\n%s", *c->reading ? c->reading : "未登録"); row("メモ\n%s", *c->memo ? c->memo : "なし"); }
        }
        break;
    case HDETAIL:
        if (r) {
            Contact *known = contacts_match(app.contacts, r->number); g_autofree char *when = date(r);
            if (known) row("%s", known->name);
            row("%s\n%s", direction(r), *r->number ? r->number : "番号非通知"); row("日時\n%s", when);
            row("通話時間\n%" G_GINT64_FORMAT "分 %" G_GINT64_FORMAT "秒", r->duration / 60, r->duration % 60);
        }
        break;
    case EDIT:
        row("名前\n%s", *app.edit->name ? app.edit->name : "未入力"); row("読み（かな）\n%s", *app.edit->reading ? app.edit->reading : "未入力");
        for (int i = 0; i < 3; i++) { row("番号%dの種類　%s", i + 1, labels[app.edit->label[i]]); row("電話番号%d\n%s", i + 1, *app.edit->number[i] ? app.edit->number[i] : "未登録"); }
        row("メモ\n%s", *app.edit->memo ? app.edit->memo : "なし"); break;
    case MENU:
        if (app.parent == CONTACTS) { row("新規登録"); row("検索"); row("検索を解除"); row("通話履歴"); }
        else if (app.parent == DETAIL) { row("編集"); row("電話帳から削除"); }
        else { row("電話帳に登録"); row("この履歴を削除"); row("履歴をすべて削除"); row("電話帳"); }
        break;
    case CONFIRM: row("取り消す"); row("削除する"); break;
    case SLOTS:
        for (guint i = 0; i < app.slots->len; i++) {
            GDBusProxy *slot = g_ptr_array_index(app.slots, i);
            g_autoptr(GVariant) op = g_dbus_proxy_get_cached_property(slot, "NetworkOperator");
            row("回線%u\n%s", i + 1, op ? g_variant_get_string(op, NULL) : "通信事業者不明");
        }
        break;
    case FIELD: case VALUE: break;
    }
    app.selected = CLAMP(app.selected, 0, MAX(0, (int)app.rows->len - 1)); bRequestFrame(app.wnd);
}
static int render(void *param, void *data)
{
    Contact *c = current_contact();
    const char *title = app.page == HISTORY || app.page == HDETAIL ? "通話履歴" : app.page == EDIT ? "電話帳の編集" : app.page == FIELD ? field_title(app.field) : app.page == CONFIRM ? "削除の確認" : app.page == MENU ? "メニュー" : app.page == SLOTS ? "発信する回線" : app.page == VALUE ? field_title(app.field) : app.page == SEARCH ? "電話帳を検索" : c && (app.page == DETAIL || app.page == NUMBERS) ? c->name : "電話帳";
    const char *footer = app.page == CONTACTS || app.page == HISTORY ? "左ソフト：メニュー　右ソフト：発信" : app.page == EDIT ? "決定：編集　右ソフト：保存" : app.page == FIELD || app.page == SEARCH ? (app.input->active ? "決定：確定／入力終了　右：取消" : "左：反映  決定：再編集\n右：取消") : app.page == DETAIL || app.page == HDETAIL ? "左ソフト：メニュー　右ソフト：発信" : "決定：選択　クリア：戻る";
    const char *left = "", *right = "";
    if (app.page == CONTACTS || app.page == HISTORY || app.page == DETAIL || app.page == HDETAIL) { left = "メニュー"; right = "発信"; }
    else if (app.page == NUMBERS) right = "発信";
    else if (app.page == EDIT) right = "保存";
    else if (app.page == FIELD || app.page == SEARCH) { if (!app.input->active) left = "反映"; right = "取消"; }
    if ((app.page == CONTACTS && !app.visible->len) || (app.page == HISTORY && !app.history->len)) right = "";
    if (bSetSystemSoftkeys(app.wnd, left, right, "", "")) footer = "";
    double bottom = ui_background(app.wnd, title, footer);
    cairo_t *cr = app.wnd->renderer;
    if (app.status && *app.status) {
        int h = ui_text_height(cr, app.status, app.wnd->width - 20, 12, FALSE); bottom -= h + 8;
        cairo_set_source_rgb(cr, 1, .83, .55); ui_text(cr, app.status, 10, bottom, app.wnd->width - 20, 12);
    }
    double top = 48;
    if (app.page == VALUE && c) {
        PangoLayout *layout = ui_layout(cr, app.field == 1 ? c->reading : c->memo, app.wnd->width - 20, 14, FALSE);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
        int width; pango_layout_get_pixel_size(layout, &width, &app.value_height);
        app.value_scroll = CLAMP(app.value_scroll, 0, MAX(0, app.value_height - (int)(bottom - top)));
        cairo_set_source_rgb(cr, .94, .97, 1); cairo_save(cr);
        cairo_rectangle(cr, 10, top, app.wnd->width - 20, bottom - top); cairo_clip(cr);
        cairo_move_to(cr, 10, top - app.value_scroll); pango_cairo_show_layout(cr, layout);
        cairo_restore(cr); g_object_unref(layout); return 1;
    }
    if (app.page == FIELD) {
        cairo_set_source_rgb(cr, .8, .9, .96);
        ui_text(cr, "数字キー：文字入力\n＃：入力モード切替", 10, 145, app.wnd->width - 20, 13);
        ui_text(cr, "＊：濁点・小文字など\nクリア：１文字削除", 10, 190, app.wnd->width - 20, 13);
        ui_text(cr, "長押し：文節削除\n←→：カーソル移動", 10, 235, app.wnd->width - 20, 13);
        g_autofree char *limit = g_strdup_printf("%d文字以内", app.field == 8 ? 2048 : app.field < 2 ? 128 : 64);
        ui_text(cr, limit, 10, 310, app.wnd->width - 20, 13);
        bRenderCard(app.wnd, app.editor); return 1;
    }
    if (app.page == SEARCH) { bRenderCard(app.wnd, app.editor); top = 115; }
    if (app.page == CONTACTS && !*app.query) {
        cairo_set_source_rgb(cr, .7, .8, .86);
        ui_line(cr, "←→：履歴　数字：検索", 10, top, app.wnd->width - 20, 12); top += 23;
    }
    if (app.page == CONTACTS && *app.query) {
        g_autofree char *hint = g_strdup_printf("検索：%s", app.query); cairo_set_source_rgb(cr, .7, .8, .86);
        ui_line(cr, hint, 10, top, app.wnd->width - 20, 12); top += 23;
    }
    if (app.page == CONFIRM) {
        cairo_set_source_rgb(cr, .96, .84, .65);
        ui_text(cr, app.action == 2 ? "通話履歴をすべて削除しますか？\n元には戻せません。" : "選択した項目を削除しますか？\n元には戻せません。", 10, top + 5, app.wnd->width - 20, 14); top += 90;
    }
    if (!app.rows->len) { cairo_set_source_rgb(cr, .7, .8, .86); ui_text(cr, "該当する項目がありません", 10, top + 15, app.wnd->width - 20, 14); }
    else ui_list(app.wnd, app.rows, app.selected, top, bottom);
    return 1;
}
static int keydown(void *param, void *data)
{
    bKeyEvent *e = param; xkb_keysym_t s = e->sym;
    gboolean left = s == BANANUI_KEY_SoftLeft || s == XKB_KEY_F1;
    gboolean right = s == BANANUI_KEY_SoftRight || s == XKB_KEY_F2;
    gboolean back = s == BANANUI_KEY_Back || s == XKB_KEY_Escape;
    if (s == BANANUI_KEY_EndCall) { g_main_loop_quit(app.loop); return 0; }
    if (app.page == FIELD || app.page == SEARCH) {
        if (e->is_repeat && s == XKB_KEY_Return) return 0;
        if (!app.input->active && s == XKB_KEY_Return) {
            bFocusBox(app.wnd, app.editor, app.input->box);
            bRequestFrame(app.wnd); return 0;
        }
        if (!app.input->active && left) input_leave(TRUE);
        else if (right || s == XKB_KEY_Escape || (!app.input->active && back)) input_leave(FALSE);
        else return 1;
        return 0;
    }
    if (back) {
        message("");
        switch (app.page) {
        case CONTACTS: if (*app.query) { g_free(app.query); app.query = g_strdup(""); refresh(); } else g_main_loop_quit(app.loop); break;
        case HISTORY: case DETAIL: case EDIT: navigate(CONTACTS); break;
        case HDETAIL: navigate(HISTORY); break;
        case MENU: navigate(app.parent); break;
        case CONFIRM: navigate(app.confirm_parent); break;
        case NUMBERS: case VALUE: navigate(DETAIL); break;
        case SLOTS: navigate(app.parent); break;
        default: break;
        }
    } else if (s == XKB_KEY_Up) {
        if (app.page == VALUE) app.value_scroll = MAX(0, app.value_scroll - 30);
        else app.selected = MAX(0, app.selected - 1);
    } else if (s == XKB_KEY_Down) {
        if (app.page == VALUE) app.value_scroll += 30;
        else app.selected = MIN(MAX(0, (int)app.rows->len - 1), app.selected + 1);
    }
    else if (s == BANANUI_KEY_Call || (right && (app.page == CONTACTS || app.page == HISTORY || app.page == DETAIL || app.page == HDETAIL || app.page == NUMBERS))) call_selected();
    else if (left && (app.page == CONTACTS || app.page == HISTORY || app.page == DETAIL || app.page == HDETAIL)) menu_open();
    else if (right && app.page == EDIT) { save_edit(); refresh(); }
    else if (s == XKB_KEY_Left || s == XKB_KEY_Right) {
        if (app.page == CONTACTS) navigate(HISTORY);
        else if (app.page == HISTORY) navigate(CONTACTS);
        else if (app.page == EDIT && (app.selected == 2 || app.selected == 4 || app.selected == 6)) {
            int n = (app.selected - 2) / 2; app.edit->label[n] = (app.edit->label[n] + (s == XKB_KEY_Left ? 3 : 1)) % 4; refresh();
        }
    } else if (s == XKB_KEY_Return) {
        if (app.page == CONTACTS) { select_contact(); if (current_contact()) navigate(DETAIL); }
        else if (app.page == HISTORY) { select_record(); if (current_record()) navigate(HDETAIL); }
        else if (app.page == NUMBERS) call_selected();
        else if (app.page == DETAIL) {
            if (app.selected < app.number_count) call_selected();
            else { app.field = app.selected == app.number_count ? 1 : 8; app.value_scroll = 0; navigate(VALUE); }
        }
        else if (app.page == MENU) menu_activate();
        else if (app.page == CONFIRM) { if (app.selected == 1) delete_confirmed(); else navigate(app.confirm_parent); }
        else if (app.page == SLOTS && (guint)app.selected < app.slots->len) { dial_slot(g_ptr_array_index(app.slots, app.selected)); navigate(CONTACTS); }
        else if (app.page == EDIT) {
            if (app.selected == 2 || app.selected == 4 || app.selected == 6) { int n = (app.selected - 2) / 2; app.edit->label[n] = (app.edit->label[n] + 1) % 4; refresh(); }
            else { app.field = app.selected; input_open(FALSE); }
        }
    } else if (app.page == CONTACTS && ((s >= XKB_KEY_0 && s <= XKB_KEY_9) || (s >= XKB_KEY_XF86Numeric0 && s <= XKB_KEY_XF86Numeric9) || s == BANANUI_KEY_Star || s == BANANUI_KEY_Pound)) {
        /* A first digit starts number search. The menu opens kana search. */
        int digit = s >= XKB_KEY_0 && s <= XKB_KEY_9 ? (int)(s - XKB_KEY_0) :
                    s >= XKB_KEY_XF86Numeric0 && s <= XKB_KEY_XF86Numeric9 ? (int)(s - XKB_KEY_XF86Numeric0) : -1;
        g_free(app.query); app.query = digit >= 0 ? g_strdup_printf("%d", digit) : g_strdup("");
        input_open(TRUE);
    }
    bRequestFrame(app.wnd); return 0;
}
static int close_requested(void *param, void *data) { g_main_loop_quit(app.loop); return 1; }
static gboolean stop(gpointer data) { g_main_loop_quit(app.loop); return G_SOURCE_REMOVE; }
static void manager_ready(GObject *source, GAsyncResult *res, gpointer data)
{
    GError *e = NULL; app.manager = g_dbus_object_manager_client_new_for_bus_finish(res, &e);
    if (!app.manager) { message("通話サービスに接続できません"); g_clear_error(&e); refresh(); }
}
static void file_changed(GFileMonitor *m, GFile *file, GFile *other, GFileMonitorEvent event, gpointer data)
{
    g_autofree char *name = g_file_get_basename(file);
    g_autofree char *dest = other ? g_file_get_basename(other) : NULL;
    if (g_strcmp0(name, "call-history.ini") == 0 || g_strcmp0(dest, "call-history.ini") == 0) { load_history(); refresh(); }
}
int main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
    gboolean session = FALSE, history = FALSE;
    for (int i = 1; i < argc; i++) {
        if (g_str_equal(argv[i], "--session-bus")) session = TRUE;
        else if (g_str_equal(argv[i], "--history")) history = TRUE; /* start on the call history */
        else { g_printerr("使い方：bananui-contacts [--session-bus] [--history]\n"); return 1; }
    }
    GError *e = NULL; int lock = store_lock("contacts-app.lock", TRUE, &e);
    if (lock < 0) { g_printerr("電話帳を開始できません。二重起動と保存領域を確認してください\n"); g_clear_error(&e); return 1; }
    app.contacts = g_ptr_array_new_with_free_func((GDestroyNotify)contact_free);
    app.history = g_ptr_array_new_with_free_func((GDestroyNotify)record_free);
    app.rows = g_ptr_array_new_with_free_func(g_free); app.visible = g_ptr_array_new(); app.slots = g_ptr_array_new_with_free_func(g_object_unref);
    app.query = g_strdup(""); app.loop = g_main_loop_new(NULL, FALSE);
    app.wnd = bCreateWindow("電話帳", "org.bananui.Contacts"); if (!app.wnd) return 1;
    bRegisterEventHandler(&app.wnd->keydown, keydown, NULL); bRegisterEventHandler(&app.wnd->redraw, render, NULL);
    bRegisterEventHandler(&app.wnd->closereq, close_requested, NULL);
    load_contacts(); load_history(); navigate(history ? HISTORY : CONTACTS);
    g_autoptr(GFile) dir = g_file_new_for_path(store_dir());
    app.monitor = g_file_monitor_directory(dir, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
    if (app.monitor) g_signal_connect(app.monitor, "changed", G_CALLBACK(file_changed), NULL);
    g_dbus_object_manager_client_new_for_bus(session ? G_BUS_TYPE_SESSION : G_BUS_TYPE_SYSTEM, G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_DO_NOT_AUTO_START,
        SERVICE, ROOT, NULL, NULL, NULL, NULL, manager_ready, NULL);
    g_unix_signal_add(SIGTERM, stop, NULL); g_unix_signal_add(SIGINT, stop, NULL);
    g_main_loop_run(app.loop);
    if (app.editor) { bUnfocusCard(app.wnd, app.editor); bDestroyCard(app.editor); }
    bDestroyWindow(app.wnd); g_clear_object(&app.monitor); g_clear_object(&app.manager);
    g_ptr_array_unref(app.contacts); g_ptr_array_unref(app.history); g_ptr_array_unref(app.rows); g_ptr_array_unref(app.visible); g_ptr_array_unref(app.slots);
    if (app.edit) contact_free(app.edit);
    g_free(app.current); g_free(app.history_id); g_free(app.query); g_free(app.status); g_free(app.dial_number);
    g_main_loop_unref(app.loop); close(lock); return 0;
}
