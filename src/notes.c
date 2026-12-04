/* SPDX-License-Identifier: MIT */
#include "note-store.h"
#include "ui.h"
#include "notes-keys.h"
#include <bananui/systemsoftkeys.h>
#include <glib-unix.h>
#include <string.h>

typedef struct {
  GApplication *application;
  bWindow *window;
  bCard *editor;
  bInputWidget *input;
  BuNoteStore *store;
  GPtrArray *notes;
  BuDraft *draft;
  Screen screen, delete_return;
  double view_scroll, view_max;
  Action action;
  guint selected, choice, deferred, draft_timer, message_timer, term, interrupt;
  gboolean loading, draft_blocked, failed;
  char *message, *directory;
  gint64 message_until;
} App;

static gboolean message_expired(gpointer data)
{
  App *app = data;
  app->message_timer = 0;
  g_clear_pointer(&app->message, g_free);
  if (app->window) bRequestFrame(app->window);
  return G_SOURCE_REMOVE;
}

static void message(App *app, const char *value)
{
  g_free(app->message); app->message = g_strdup(value);
  app->message_until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  if (app->message_timer) g_source_remove(app->message_timer);
  app->message_timer = g_timeout_add_seconds(5, message_expired, app);
  if (app->window) bRequestFrame(app->window);
}

static gboolean dirty(App *app)
{
  return app->draft && g_strcmp0(app->draft->text, app->draft->original);
}

static void capture_text(App *app)
{
  if (!app->draft || app->loading) return;
  g_free(app->draft->text); app->draft->text = bGetInputText(app->input);
}

static gboolean flush_draft(App *app)
{
  if (app->draft_timer) { g_source_remove(app->draft_timer); app->draft_timer = 0; }
  if (!app->draft) return TRUE;
  g_autoptr(GError) error = NULL;
  gboolean success = dirty(app) ? bu_note_store_save_draft(app->store, app->draft, &error) :
                                 bu_note_store_clear_draft(app->store, &error);
  if (!success) {
    message(app, error->message);
    g_printerr("下書きを保存できません: %s\n", error->message);
  }
  return success;
}

static gboolean draft_timeout(gpointer data)
{
  App *app = data;
  app->draft_timer = 0;
  flush_draft(app);
  return G_SOURCE_REMOVE;
}

static int changed(void *event, void *data)
{
  App *app = data;
  if (app->loading || app->screen != EDIT || !app->draft) return 1;
  char *text = bGetInputText(app->input);
  if (!g_strcmp0(text, app->draft->text)) { g_free(text); return 1; }
  g_free(app->draft->text); app->draft->text = text;
  if (app->draft_timer) g_source_remove(app->draft_timer);
  app->draft_timer = g_timeout_add(500, draft_timeout, app);
  return 1;
}

static int keydown(void *event, void *data);

static void show(App *app, Screen screen)
{
  if (app->screen == EDIT) {
    capture_text(app);
    app->loading = TRUE;
    bUnfocusCard(app->window, app->editor);
    app->loading = FALSE;
  }
  app->screen = screen;
  if (screen == DELETE_NOTE || screen == LEAVE || screen == CONFLICT)
    g_clear_pointer(&app->message, g_free);
  if (screen == EDIT) {
    app->loading = TRUE;
    bSetInputText(app->input, app->draft->text);
    app->loading = FALSE;
    bFocusBox(app->window, app->editor, app->input->box);
    bFocusCard(app->window, app->editor);
    /* Handle app shortcuts before the widget; navigation still reaches it. */
    bUnregisterEventHandler(&app->window->keydown, keydown, app);
    bRegisterEventHandler(&app->window->keydown, keydown, app);
  }
  bRequestFrame(app->window);
}

static void refresh_list(App *app)
{
  g_autoptr(GError) error = NULL;
  GPtrArray *notes = bu_note_store_list(app->store, &error);
  if (!notes) { message(app, error->message); return; }
  g_clear_pointer(&app->notes, g_ptr_array_unref); app->notes = notes;
  app->selected = notes->len ? MIN(app->selected, notes->len - 1) : 0;
  if (app->draft)
    for (guint i = 0; i < notes->len; i++) {
      BuNoteSummary *note = g_ptr_array_index(notes, i);
      if (g_str_equal(note->id, app->draft->id)) app->selected = i;
    }
}

static void open_note(App *app, gboolean create)
{
  if (app->draft_blocked) { message(app, "下書きの保存先を確認してください"); return; }
  BuDraft *draft = g_new0(BuDraft, 1);
  if (create) {
    draft->id = g_uuid_string_random(); draft->text = g_strdup("");
  } else {
    if (!app->notes->len) { bu_draft_free(draft); return; }
    BuNoteSummary *note = g_ptr_array_index(app->notes, app->selected);
    draft->id = g_strdup(note->id);
    g_autoptr(GError) error = NULL;
    draft->text = bu_note_store_read(app->store, draft->id, &draft->etag, &error);
    if (!draft->text) { message(app, error->message); bu_draft_free(draft); return; }
  }
  draft->original = g_strdup(draft->text);
  app->loading = TRUE;
  bSetInputText(app->input, ""); /* Each document opens at its beginning. */
  app->loading = FALSE;
  bu_draft_free(app->draft); app->draft = draft;
  app->view_scroll = 0;
  show(app, create ? EDIT : VIEW);
}

static gboolean save_note(App *app, gboolean copy)
{
  if (app->screen == EDIT) capture_text(app);
  g_autofree char *new_id = copy ? g_uuid_string_random() : NULL;
  const char *id = copy ? new_id : app->draft->id;
  const char *etag = copy ? NULL : app->draft->etag;
  g_autofree char *new_etag = NULL;
  g_autoptr(GError) error = NULL;
  if (!bu_note_store_save(app->store, id, app->draft->text, etag, &new_etag, &error)) {
    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG) ||
        g_error_matches(error, G_IO_ERROR, G_IO_ERROR_EXISTS) ||
        g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
      flush_draft(app); show(app, CONFLICT);
    } else message(app, error->message);
    return FALSE;
  }
  if (copy) { g_free(app->draft->id); app->draft->id = g_strdup(new_id); }
  g_free(app->draft->etag); app->draft->etag = g_steal_pointer(&new_etag);
  g_free(app->draft->original); app->draft->original = g_strdup(app->draft->text);
  if (flush_draft(app)) message(app, "保存しました");
  return TRUE;
}

static void discard_changes(App *app)
{
  g_autoptr(GError) error = NULL;
  if (!bu_note_store_clear_draft(app->store, &error)) { message(app, error->message); return; }
  if (app->draft->etag) {
    g_free(app->draft->text); app->draft->text = g_strdup(app->draft->original);
    app->view_scroll = 0; show(app, VIEW);
  } else {
    show(app, LIST);
    bu_draft_free(app->draft); app->draft = NULL;
    refresh_list(app);
  }
}

static gboolean run_action(gpointer data)
{
  App *app = data;
  Action action = app->action;
  app->action = NO_ACTION; app->deferred = 0;
  if (action == NEW) open_note(app, TRUE);
  else if (action == OPEN) open_note(app, FALSE);
  else if (action == EDIT_NOTE) show(app, EDIT);
  else if (action == SAVE) {
    if (save_note(app, FALSE)) { refresh_list(app); app->view_scroll = 0; show(app, VIEW); }
  }
  else if (action == QUIT) {
    if (app->screen == EDIT) capture_text(app);
    if (flush_draft(app)) g_application_quit(app->application);
    else app->window->closing = 0;
  }
  else if (action == SHOW_DELETE && app->notes->len) { app->delete_return = app->screen; show(app, DELETE_NOTE); }
  else if (action == BACK) {
    if (app->screen == EDIT && dirty(app)) {
      flush_draft(app); app->choice = 0; show(app, LEAVE);
    } else if (app->screen == EDIT && app->draft && app->draft->etag) { show(app, VIEW); }
    else { show(app, LIST); refresh_list(app); }
  } else if (action == CANCEL) show(app, app->screen == DELETE_NOTE ? app->delete_return : EDIT);
  else if (action == CONFIRM) {
    if (app->screen == DELETE_NOTE) {
      BuNoteSummary *note = g_ptr_array_index(app->notes, app->selected);
      g_autoptr(GError) error = NULL;
      if (bu_note_store_trash(app->store, note->id, &error)) {
        show(app, LIST); refresh_list(app); message(app, "ゴミ箱へ移しました");
      } else message(app, error->message);
    } else if (app->screen == CONFLICT) {
      if (save_note(app, TRUE)) { refresh_list(app); app->view_scroll = 0; show(app, VIEW); }
    } else if (app->screen == LEAVE) {
      if (app->choice == 0) { if (save_note(app, FALSE)) { refresh_list(app); app->view_scroll = 0; show(app, VIEW); } }
      else if (app->choice == 1) discard_changes(app);
      else show(app, EDIT);
    }
  }
  return G_SOURCE_REMOVE;
}

static void queue(App *app, Action action)
{
  if (app->deferred) return;
  app->action = action;
  app->deferred = g_idle_add(run_action, app);
}

static gboolean input_empty(App *app)
{
  g_autofree char *text = bGetInputText(app->input);
  return !text || !*text;
}

static int keydown(void *event, void *data)
{
  App *app = data;
  xkb_keysym_t key = ((bKeyEvent *)event)->sym;
  gboolean preedit = app->screen == EDIT && app->input->preedit && *app->input->preedit;
  Action action = notes_key_action(app->screen, key, app->screen == EDIT && input_empty(app), preedit);
  if (action != NO_ACTION) queue(app, action);
  else if (app->screen == LIST) {
    if (key == XKB_KEY_Up && app->selected) app->selected--;
    else if (key == XKB_KEY_Down && app->selected + 1 < app->notes->len) app->selected++;
  } else if (app->screen == VIEW) {
    if (key == XKB_KEY_Up) app->view_scroll = MAX(0, app->view_scroll - 1);
    else if (key == XKB_KEY_Down) app->view_scroll = MIN(app->view_max, app->view_scroll + 1);
  } else if (app->screen == EDIT) return 1;
  else {
    if (key == XKB_KEY_Up && app->choice) app->choice--;
    else if (key == XKB_KEY_Down && app->choice < 2) app->choice++;
  }
  bRequestFrame(app->window);
  return 0;
}

static int editor_boundary(void *event, void *data)
{
  xkb_keysym_t key = ((bKeyEvent *)event)->sym;
  return key != XKB_KEY_Up && key != XKB_KEY_Down && key != XKB_KEY_Left && key != XKB_KEY_Right;
}

static int render(void *event, void *data)
{
  App *app = data;
  bWindow *window = app->window;
  /* The editor leaves the left soft key to the input method (symbol grid). */
  const char *left = app->screen == LIST ? "新規" : app->screen == VIEW ? "削除" : app->screen == EDIT ? "記号" : app->screen == CONFLICT ? "別名保存" : app->screen == DELETE_NOTE ? "削除" : "決定";
  const char *right = app->screen == LIST ? (app->notes->len ? "削除" : "") : app->screen == VIEW ? "編集" : app->screen == EDIT ? "保存" : "戻る";
  gboolean system_bar = bSetSystemSoftkeys(window, left, right, "", "");
  cairo_t *cr = window->renderer;
  BuNoteSummary *selected = app->notes->len ? g_ptr_array_index(app->notes, app->selected) : NULL;
  g_autoptr(GDateTime) modified = selected ? g_date_time_new_from_unix_local(selected->modified) : NULL;
  g_autofree char *date = modified ? g_date_time_format(modified, "%Y/%m/%d %H:%M") : g_strdup("");
  g_autofree char *subtitle = app->screen == EDIT && app->draft ?
    (app->draft->etag ? g_strdup_printf("編集中 · %s", date) : g_strdup("編集中 · 新規")) :
    app->screen == VIEW ? g_strdup(date) :
    app->screen == LIST ? g_strdup_printf("%u件 · 更新が新しい順", app->notes->len) :
    g_strdup(app->screen == DELETE_NOTE ? "削除の確認" : "保存の確認");
  bu_ui_background(window, "メモ帳", subtitle);
  if (app->screen == EDIT) {
    cairo_set_source_rgb(cr, .35, .75, 1);
    cairo_rectangle(cr, 6, 70, window->width - 12, window->height - 132); cairo_fill(cr);
    bRenderCard(window, app->editor);
  } else if (app->screen == VIEW) {
    g_autoptr(PangoLayout) layout = pango_cairo_create_layout(cr);
    PangoFontDescription *font = pango_font_description_from_string("Noto Sans CJK JP 16px");
    pango_layout_set_font_description(layout, font); pango_font_description_free(font);
    pango_layout_set_text(layout, app->draft->text, -1);
    pango_layout_set_width(layout, (window->width - 32) * PANGO_SCALE);
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
    double viewport = MAX(1, window->height - (system_bar ? 106 : 138));
    app->view_max = MAX(0, pango_layout_get_line_count(layout) - 1);
    app->view_scroll = MIN(app->view_scroll, app->view_max);
    PangoLayoutIter *iter = pango_layout_get_iter(layout);
    int line = 0, first_y = -1;
    cairo_set_source_rgb(cr, 1, 1, 1);
    do {
      PangoRectangle logical;
      pango_layout_iter_get_line_extents(iter, NULL, &logical);
      if (line++ < (int)app->view_scroll) continue;
      if (first_y < 0) first_y = logical.y;
      if ((logical.y + logical.height - first_y) / (double)PANGO_SCALE > viewport) break;
      double baseline = (pango_layout_iter_get_baseline(iter) - first_y) / (double)PANGO_SCALE;
      cairo_move_to(cr, 16, 72 + baseline);
      pango_cairo_show_layout_line(cr, pango_layout_iter_get_line_readonly(iter));
    } while (pango_layout_iter_next_line(iter));
    pango_layout_iter_free(iter);
  }
  else if (app->screen == LIST) {
    guint visible = MAX(1, (window->height - (system_bar ? 98 : 130)) / 62);
    guint start = (app->selected / visible) * visible;
    if (!app->notes->len) {
      cairo_set_source_rgb(cr, .7, .84, .94);
      bu_ui_text(cr, "メモはありません\n左キーで新規作成", 16, 124, window->width - 32, 15, FALSE, PANGO_ALIGN_CENTER, 2);
    }
    for (guint i = start; i < MIN(app->notes->len, start + visible); i++) {
      BuNoteSummary *note = g_ptr_array_index(app->notes, i);
      double y = 73 + (i - start) * 62;
      cairo_set_source_rgb(cr, i == app->selected ? .14 : .065, i == app->selected ? .32 : .13, i == app->selected ? .44 : .2);
      cairo_rectangle(cr, 8, y, window->width - 16, 57); cairo_fill(cr);
      cairo_set_source_rgb(cr, 1, 1, 1);
      bu_ui_text(cr, note->title, 16, y + 5, window->width - 32, 15, TRUE, PANGO_ALIGN_LEFT, 1);
      g_autoptr(GDateTime) modified = g_date_time_new_from_unix_local(note->modified);
      g_autofree char *date = modified ? g_date_time_format(modified, "%m/%d %H:%M") : g_strdup("");
      cairo_set_source_rgb(cr, .66, .81, .9);
      bu_ui_text(cr, date, 16, y + 32, window->width - 32, 10, FALSE, PANGO_ALIGN_LEFT, 1);
    }
  } else {
    cairo_set_source_rgb(cr, 1, 1, 1);
    const char *prompt = app->screen == DELETE_NOTE ? "ゴミ箱へ移しますか？" :
      app->screen == CONFLICT ? "元のメモが変更されています。\n別のメモとして保存しますか？" : "編集内容をどうしますか？";
    bu_ui_text(cr, prompt, 16, 82, window->width - 32, 14, TRUE, PANGO_ALIGN_LEFT, 3);
    if (app->screen == DELETE_NOTE && app->notes->len) {
      BuNoteSummary *note = g_ptr_array_index(app->notes, app->selected);
      cairo_set_source_rgb(cr, .68, .84, .93);
      bu_ui_text(cr, note->title, 16, 156, window->width - 32, 14, FALSE, PANGO_ALIGN_LEFT, 2);
    }
    if (app->screen == LEAVE) {
      const char *choices[] = { "保存する", "変更を破棄する", "編集を続ける" };
      for (guint i = 0; i < 3; i++) {
        double y = 145 + i * 35;
        cairo_set_source_rgb(cr, i == app->choice ? .17 : .06, i == app->choice ? .37 : .12, i == app->choice ? .49 : .18);
        cairo_rectangle(cr, 8, y, window->width - 16, 31); cairo_fill(cr);
        cairo_set_source_rgb(cr, 1, 1, 1);
        bu_ui_text(cr, choices[i], 16, y + 5, window->width - 32, 14, FALSE, PANGO_ALIGN_LEFT, 1);
      }
    }
  }
  if (app->message) {
    cairo_set_source_rgb(cr, 1, .82, .48);
    bu_ui_text(cr, app->message, 10, window->height - (system_bar ? 30 : 62), window->width - 20, 11, FALSE, PANGO_ALIGN_CENTER, 1);
  }
  if (system_bar) return 1;
  if (app->screen == LIST) bu_ui_footer(window, "新規", app->notes->len ? "開く" : "", app->notes->len ? "削除" : "");
  else if (app->screen == VIEW) bu_ui_footer(window, "削除", "", "編集");
  else if (app->screen == EDIT) bu_ui_footer(window, "記号", "保存", "保存");
  else bu_ui_footer(window, app->screen == CONFLICT ? "別名保存" : app->screen == DELETE_NOTE ? "削除" : "決定",
    app->screen == DELETE_NOTE ? "削除" : "決定", "戻る");
  return 1;
}

/* The shell asked the window to close (EndCall): save and quit. */
static int close_requested(void *param, void *data)
{
  queue(data, QUIT);
  return 1;
}

static gboolean terminate(gpointer data) { queue(data, QUIT); return G_SOURCE_CONTINUE; }

static void activate(GApplication *application, App *app)
{
  if (app->window) { bRequestFrame(app->window); return; }
  g_autoptr(GError) error = NULL;
  app->store = bu_note_store_new(app->directory, &error);
  if (!app->store) { g_printerr("%s\n", error->message); app->failed = TRUE; g_application_quit(application); return; }
  bScript *theme = bLoadScript("themes/utilities.ipt");
  if (!theme) { app->failed = TRUE; g_application_quit(application); return; }
  bDefaultTheme(theme);
  app->window = bCreateWindow("メモ帳", "org.bananui.Notes");
  if (!app->window) { app->failed = TRUE; g_application_quit(application); return; }
  g_application_hold(application);
  app->notes = g_ptr_array_new_with_free_func(bu_note_summary_free);
  app->editor = bCreateCard("notes editor");
  app->input = bCreateInputWidget("utility input", B_INPUT_MODE_ALPHA, B_INPUT_FLAG_MULTILINE_WRAP);
  if (!app->input) { app->failed = TRUE; g_application_quit(application); return; }
  bAddBox(app->editor->box, app->input->box);
  bRegisterEventHandler(&app->input->change, changed, app);
  bRegisterEventHandler(&app->editor->keydown, editor_boundary, app);
  bRegisterEventHandler(&app->window->keydown, keydown, app);
  bRegisterEventHandler(&app->window->redraw, render, app);
  refresh_list(app);
  app->draft = bu_note_store_load_draft(app->store, &error);
  if (error) {
    /* Preserve a broken draft instead of overwriting it with the next edit. */
    g_autofree char *old_path = g_build_filename(app->store->directory, ".draft.ini", NULL);
    g_autofree char *uuid = g_uuid_string_random();
    g_autofree char *name = g_strconcat(".draft-rejected-", uuid, ".ini", NULL);
    g_autofree char *new_path = g_build_filename(app->store->directory, name, NULL);
    g_autoptr(GFile) old_file = g_file_new_for_path(old_path), new_file = g_file_new_for_path(new_path);
    app->draft_blocked = !g_file_move(old_file, new_file, G_FILE_COPY_NONE, NULL, NULL, NULL, NULL);
    message(app, app->draft_blocked ? "下書きを読み込めません。保存先を確認してください" : "読み込めない下書きを退避しました");
  } else if (app->draft) { refresh_list(app); show(app, EDIT); message(app, "編集中の下書きを復元しました"); }
  bRegisterEventHandler(&app->window->closereq, close_requested, app);
  bRequestFrame(app->window);
}

static gint options(GApplication *application, GVariantDict *options, App *app)
{
  g_variant_dict_lookup(options, "data-dir", "s", &app->directory);
  return -1;
}

int main(int argc, char **argv)
{
  App app = {0};
  app.application = g_application_new("org.bananui.Notes", G_APPLICATION_DEFAULT_FLAGS);
  g_application_add_main_option(app.application, "data-dir", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_STRING, "メモの保存先", "PATH");
  g_signal_connect(app.application, "handle-local-options", G_CALLBACK(options), &app);
  g_signal_connect(app.application, "activate", G_CALLBACK(activate), &app);
  app.term = g_unix_signal_add(SIGTERM, terminate, &app);
  app.interrupt = g_unix_signal_add(SIGINT, terminate, &app);
  int status = g_application_run(app.application, argc, argv);
  if (app.deferred) g_source_remove(app.deferred);
  if (app.draft_timer) g_source_remove(app.draft_timer);
  if (app.message_timer) g_source_remove(app.message_timer);
  g_source_remove(app.term); g_source_remove(app.interrupt);
  if (app.editor) {
    app.loading = TRUE;
    if (app.editor->has_focus) bUnfocusCard(app.window, app.editor);
    bDestroyCard(app.editor);
  }
  if (app.window) bDestroyWindow(app.window);
  g_clear_pointer(&app.notes, g_ptr_array_unref);
  bu_draft_free(app.draft); bu_note_store_free(app.store);
  g_free(app.message); g_free(app.directory); g_object_unref(app.application);
  return app.failed ? 1 : status;
}
