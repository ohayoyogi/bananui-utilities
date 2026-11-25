/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gio/gio.h>
typedef struct { char *id, *slot, *number, *text, *time, *direction, *status, *detail; gint64 created; gboolean unread; } Sms;
const char *sms_dir(void);
GKeyFile *sms_load(GError **error);
GPtrArray *sms_list(GKeyFile *file);
void sms_free(Sms *sms);
int sms_lock(const char *name, gboolean nonblock, GError **error);
gboolean sms_receive(const char *slot, const char *number, const char *text, const char *time, guint16 ref, guint8 total, guint8 part, GError **error);
gboolean sms_outgoing(const char *slot, const char *id, const char *number, const char *text, const char *status, const char *detail, GError **error);
gboolean sms_change(const char *id, const char *number, gboolean remove, GError **error);
gboolean sms_pending_unknown(GError **error);
char *sms_normalize(const char *number);
char *sms_contact_name(const char *number);
typedef struct { gboolean gsm, valid; guint units, parts; } SmsCount;
SmsCount sms_count(const char *text);
