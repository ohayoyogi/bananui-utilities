/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gio/gio.h>
typedef struct {
    char *id, *name, *reading, *memo;
    char *number[3];
    int label[3];
} Contact;
typedef struct {
    char *id, *number, *direction;
    gint64 started, duration;
} CallRecord;
const char *store_dir(void);
Contact *contact_new(void);
Contact *contact_copy(const Contact *c);
void contact_free(Contact *c);
void record_free(CallRecord *r);
GPtrArray *contacts_load(GError **error);
GPtrArray *history_load(GError **error);
gboolean contacts_save(GPtrArray *contacts, GError **error);
gboolean history_append(CallRecord *record, GError **error);
gboolean history_delete(const char *id, GError **error);
char *number_normalize(const char *number);
char *reading_key(const char *reading);
void contacts_sort(GPtrArray *contacts);
Contact *contacts_match(GPtrArray *contacts, const char *number);
gboolean store_atomic_write(const char *path, const char *data, gsize length, GError **error);
int store_lock(const char *name, gboolean nonblock, GError **error);
