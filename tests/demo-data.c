/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/store.h"
int main(void)
{
    const char *dir = g_getenv("BANANUI_CONTACTS_DIR");
    if (!dir || !*dir || g_str_equal(dir, "/var/lib/bananui")) {
        g_printerr("試験データ専用の保存先を指定してください\n"); return 1;
    }
    GPtrArray *contacts = contacts_load(NULL), *history = history_load(NULL);
    if (!contacts || !history || contacts->len || history->len) { g_printerr("空の試験用ディレクトリを指定してください\n"); return 1; }
    const char *names[] = {"試験あおい", "試験さくら", "試験たろう"};
    const char *readings[] = {"あおい", "さくら", "たろう"};
    const char *numbers[] = {"090-0000-0001", "03-0000-0002", "090-0000-0003"};
    for (int i = 0; i < 3; i++) {
        Contact *c = contact_new();
        g_free(c->name); c->name = g_strdup(names[i]); g_free(c->reading); c->reading = g_strdup(readings[i]);
        g_free(c->number[0]); c->number[0] = g_strdup(numbers[i]); c->label[0] = i == 1 ? 1 : 0;
        g_free(c->memo); c->memo = g_strdup("画面確認用の架空データ");
        if (!i) { g_free(c->number[1]); c->number[1] = g_strdup("03-0000-0004"); c->label[1] = 1; }
        g_ptr_array_add(contacts, c);
        char *id = g_uuid_string_random();
        CallRecord r = {.id = id, .number = (char *)numbers[i], .direction = i == 0 ? "outgoing" : i == 1 ? "missed" : "incoming", .started = 1794724200 - i * 3600, .duration = i == 1 ? 0 : 65 + i};
        if (!history_append(&r, NULL)) return 1;
        g_free(id);
    }
    gboolean ok = contacts_save(contacts, NULL);
    g_ptr_array_unref(contacts); g_ptr_array_unref(history); return ok ? 0 : 1;
}
