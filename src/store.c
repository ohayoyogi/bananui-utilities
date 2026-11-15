/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "store.h"
#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

const char *sms_dir(void) { const char *p = g_getenv("BANANUI_SMS_DIR"); return p && *p ? p : "/var/lib/bananui"; }
static gboolean io_error(GError **error) { g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "メッセージの保存処理に失敗しました：%s", g_strerror(errno)); return FALSE; }
static gboolean invalid(GError **error) { g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "メッセージの保存形式を読み取れません"); return FALSE; }
int sms_lock(const char *name, gboolean nonblock, GError **error)
{
    if (g_mkdir_with_parents(sms_dir(), 0700)) { io_error(error); return -1; }
    g_autofree char *path = g_build_filename(sms_dir(), name, NULL);
    int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) { io_error(error); return -1; }
    if (fchmod(fd, 0600) || flock(fd, LOCK_EX | (nonblock ? LOCK_NB : 0))) { io_error(error); close(fd); return -1; }
    return fd;
}
static gboolean atomic_save(GKeyFile *f, GError **error)
{
    gsize length; g_autofree char *data = g_key_file_to_data(f, &length, error);
    if (!data) return FALSE;
    g_autofree char *tmp = g_build_filename(sms_dir(), ".sms-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(sms_dir(), "sms.ini", NULL);
    int fd = g_mkstemp_full(tmp, O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) return io_error(error);
    gboolean ok = TRUE; gsize done = 0;
    while (done < length) { ssize_t n = write(fd, data + done, length - done); if (n < 0 && errno == EINTR) continue; if (n <= 0) { ok = FALSE; break; } done += n; }
    if (ok && fsync(fd)) ok = FALSE;
    if (close(fd)) ok = FALSE;
    if (ok && rename(tmp, path)) ok = FALSE;
    if (ok) { int dir = open(sms_dir(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); if (dir < 0) ok = FALSE; else { if (fsync(dir)) ok = FALSE; close(dir); } }
    int saved = errno; if (!ok) unlink(tmp); errno = saved;
    return ok || io_error(error);
}
GKeyFile *sms_load(GError **error)
{
    GKeyFile *f = g_key_file_new();
    g_autofree char *path = g_build_filename(sms_dir(), "sms.ini", NULL);
    GError *local = NULL;
    if (!g_key_file_load_from_file(f, path, G_KEY_FILE_NONE, &local)) {
        if (g_error_matches(local, G_FILE_ERROR, G_FILE_ERROR_NOENT)) { g_clear_error(&local); g_key_file_set_integer(f, "形式", "版", 1); return f; }
        g_propagate_error(error, local); g_key_file_unref(f); return NULL;
    }
    if (g_key_file_get_integer(f, "形式", "版", NULL) != 1) { invalid(error); g_key_file_unref(f); return NULL; }
    g_auto(GStrv) groups = g_key_file_get_groups(f, NULL);
    for (guint i = 0; groups[i]; i++) {
        if (g_str_equal(groups[i], "形式")) continue;
        const char *keys[] = {"slot", "number", "text", "time", "direction", "status", "detail", "created", "unread", NULL};
        for (int k = 0; keys[k]; k++) {
            g_autofree char *s = g_key_file_get_string(f, groups[i], keys[k], NULL);
            if (!s || !g_utf8_validate(s, -1, NULL)) goto bad;
        }
        GError *e = NULL; g_key_file_get_int64(f, groups[i], "created", &e);
        if (e) { g_clear_error(&e); goto bad; }
        g_key_file_get_boolean(f, groups[i], "unread", &e);
        if (e) { g_clear_error(&e); goto bad; }
    }
    return f;
bad: invalid(error); g_key_file_unref(f); return NULL;
}
void sms_free(Sms *m) { g_free(m->id); g_free(m->slot); g_free(m->number); g_free(m->text); g_free(m->time); g_free(m->direction); g_free(m->status); g_free(m->detail); g_free(m); }
static int newest(gconstpointer a, gconstpointer b) { const Sms *x = *(Sms *const *)a, *y = *(Sms *const *)b; return x->created == y->created ? g_strcmp0(x->id, y->id) : x->created > y->created ? -1 : 1; }
GPtrArray *sms_list(GKeyFile *f)
{
    GPtrArray *list = g_ptr_array_new_with_free_func((GDestroyNotify)sms_free);
    g_auto(GStrv) groups = g_key_file_get_groups(f, NULL);
    for (guint i = 0; groups[i]; i++) {
        const char *g = groups[i]; if (g_str_equal(g, "形式")) continue;
        Sms *m = g_new0(Sms, 1); m->id = g_strdup(g);
#define FIELD(x) m->x = g_key_file_get_string(f, g, #x, NULL)
        FIELD(slot); FIELD(number); FIELD(text); FIELD(time); FIELD(direction); FIELD(status); FIELD(detail);
#undef FIELD
        m->created = g_key_file_get_int64(f, g, "created", NULL); m->unread = g_key_file_get_boolean(f, g, "unread", NULL);
        g_ptr_array_add(list, m);
    }
    g_ptr_array_sort(list, newest); return list;
}
static void put(GKeyFile *f, const char *id, const char *slot, const char *number, const char *text, const char *time, const char *direction, const char *status, const char *detail)
{
    if (!g_key_file_has_key(f, id, "created", NULL)) g_key_file_set_int64(f, id, "created", g_get_real_time());
    g_key_file_set_string(f,id,"slot",slot); g_key_file_set_string(f,id,"number",number); g_key_file_set_string(f,id,"text",text);
    g_key_file_set_string(f,id,"time",time); g_key_file_set_string(f,id,"direction",direction); g_key_file_set_string(f,id,"status",status); g_key_file_set_string(f,id,"detail",detail);
    g_key_file_set_boolean(f,id,"unread",g_str_equal(direction,"received"));
}
gboolean sms_outgoing(const char *slot, const char *id, const char *number, const char *text, const char *status, const char *detail, GError **error)
{
    if (!id || !*id || g_str_equal(id, "形式") || strpbrk(id, "[]\r\n")) return invalid(error);
    int lock = sms_lock("sms.lock", FALSE, error); if (lock < 0) return FALSE;
    g_autoptr(GKeyFile) f = sms_load(error); gboolean ok = FALSE;
    if (f) {
        // A late acceptance signal must not overwrite a final result.
        g_autofree char *old = g_key_file_get_string(f, id, "status", NULL);
        if (old && !g_str_equal(old, "pending") && g_str_equal(status, "pending")) ok = TRUE;
        else {
            g_autoptr(GDateTime) now = g_date_time_new_now_local(); g_autofree char *time = g_date_time_format(now, "%Y-%m-%d %H:%M:%S%:z");
            put(f,id,slot,number,text,time,"sent",status,detail); ok = atomic_save(f,error);
        }
    }
    close(lock); return ok;
}
gboolean sms_receive(const char *slot, const char *number, const char *text, const char *time, guint16 ref, guint8 total, guint8 part, GError **error)
{
    int lock = sms_lock("sms.lock", FALSE, error); if (lock < 0) return FALSE;
    g_autoptr(GKeyFile) f = sms_load(error); gboolean ok = FALSE;
    if (!f) { close(lock); return FALSE; }
    gboolean multi = total > 0 && part > 0 && part <= total;
    // De-duplicate retransmissions, including ones after a multipart message completed.
    g_autofree char *stamp = g_strdup_printf("%s\n%s\n%s\n%u\n%u\n%u\n%s",slot,number,time,ref,total,part,text);
    g_autofree char *digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256,stamp,-1);
    g_autofree char *hashkey = g_strconcat("seen-",digest,NULL);
    g_auto(GStrv) groups = g_key_file_get_groups(f,NULL);
    char *id = NULL;
    for (guint i=0; groups[i]; i++) {
        if (g_key_file_has_key(f,groups[i],hashkey,NULL)) { ok = TRUE; goto done; }
        if (!multi || g_str_equal(groups[i],"形式")) continue;
        g_autofree char *peer = g_key_file_get_string(f,groups[i],"number",NULL);
        g_autofree char *source = g_key_file_get_string(f,groups[i],"slot",NULL);
        g_autofree char *state = g_key_file_get_string(f,groups[i],"status",NULL);
        g_autofree char *key = g_strdup_printf("part-%u",part);
        if (g_strcmp0(peer,number)==0 && g_strcmp0(source,slot)==0 && g_strcmp0(state,"partial")==0 &&
            g_key_file_get_integer(f,groups[i],"reference",NULL)==ref && g_key_file_get_integer(f,groups[i],"total",NULL)==total &&
            g_get_real_time()-g_key_file_get_int64(f,groups[i],"created",NULL) < G_TIME_SPAN_DAY && !g_key_file_has_key(f,groups[i],key,NULL)) { id=g_strdup(groups[i]); break; }
    }
    if (!id) id=g_uuid_string_random();
    if (!multi) put(f,id,slot,number,text,time,"received","received","");
    else {
        g_autofree char *key = g_strdup_printf("part-%u",part); g_key_file_set_string(f,id,key,text);
        g_key_file_set_integer(f,id,"reference",ref); g_key_file_set_integer(f,id,"total",total);
        GString *body = g_string_new(""); guint received=0;
        for (guint i=1;i<=total;i++) {
            g_autofree char *k=g_strdup_printf("part-%u",i); g_autofree char *value=g_key_file_get_string(f,id,k,NULL);
            if (value) { g_string_append(body,value); received++; } else g_string_append_printf(body,"［%u/%u 未受信］",i,total);
        }
        g_autofree char *detail=g_strdup_printf("%u/%u通受信",received,total);
        put(f,id,slot,number,body->str,time,"received",received==total ? "received" : "partial",detail); g_string_free(body,TRUE);
    }
    g_key_file_set_boolean(f,id,hashkey,TRUE); ok=atomic_save(f,error); g_free(id);
done: close(lock); return ok;
}
char *sms_normalize(const char *number)
{
    GString *s=g_string_new("");
    for (const char *p=number; p && *p; p=g_utf8_next_char(p)) {
        gunichar c=g_utf8_get_char(p); if (c=='-' || c=='(' || c==')' || c==0x2010 || c==0xff0d || g_unichar_isspace(c)) continue;
        g_string_append_unichar(s,c);
    }
    if (g_str_has_prefix(s->str,"+81")) { g_string_erase(s,0,3); g_string_prepend_c(s,'0'); }
    return g_string_free(s,FALSE);
}
gboolean sms_change(const char *id, const char *number, gboolean remove, GError **error)
{
    int lock=sms_lock("sms.lock",FALSE,error); if(lock<0) return FALSE;
    g_autoptr(GKeyFile) f=sms_load(error); gboolean ok=FALSE;
    if(f) {
        gboolean changed=FALSE;
        g_auto(GStrv) groups=g_key_file_get_groups(f,NULL); g_autofree char *normalized=number ? sms_normalize(number):NULL;
        for(guint i=0;groups[i];i++) {
            if(g_str_equal(groups[i],"形式")) continue;
            g_autofree char *peer=g_key_file_get_string(f,groups[i],"number",NULL); g_autofree char *key=sms_normalize(peer);
            if ((id && g_str_equal(groups[i],id)) || (!id && normalized && g_str_equal(normalized,key))) {
                if(remove) { g_key_file_remove_group(f,groups[i],NULL); changed=TRUE; }
                else if(g_key_file_get_boolean(f,groups[i],"unread",NULL)) {g_key_file_set_boolean(f,groups[i],"unread",FALSE);changed=TRUE;}
            }
        }
        ok=!changed || atomic_save(f,error);
    }
    close(lock); return ok;
}
gboolean sms_pending_unknown(GError **error)
{
    int lock=sms_lock("sms.lock",FALSE,error); if(lock<0) return FALSE;
    g_autoptr(GKeyFile) f=sms_load(error); gboolean ok=FALSE;
    if(f) {
        g_auto(GStrv) groups=g_key_file_get_groups(f,NULL); gboolean changed=FALSE;
        for(guint i=0;groups[i];i++) {
            g_autofree char *state=g_key_file_get_string(f,groups[i],"status",NULL);
            if(g_strcmp0(state,"pending")==0) {
                g_key_file_set_string(f,groups[i],"status","unknown");
                g_key_file_set_string(f,groups[i],"detail","通信サービスが終了したため結果不明です。再送すると重複する可能性があります"); changed=TRUE;
            }
        }
        ok=!changed || atomic_save(f,error);
    }
    close(lock); return ok;
}
/* contacts-app format version 1: UUID groups, name and number0..number2. */
char *sms_contact_name(const char *number)
{
    const char *dir=g_getenv("BANANUI_CONTACTS_DIR"); if(!dir || !*dir) dir="/var/lib/bananui";
    g_autofree char *path=g_build_filename(dir,"contacts.ini",NULL); g_autoptr(GKeyFile) f=g_key_file_new();
    if(!g_key_file_load_from_file(f,path,G_KEY_FILE_NONE,NULL) || g_key_file_get_integer(f,"形式","版",NULL)!=1) return g_strdup(number);
    g_auto(GStrv) groups=g_key_file_get_groups(f,NULL); g_autofree char *normalized=sms_normalize(number);
    if (!*normalized) return g_strdup("番号不明");
    for(guint i=0;groups[i];i++) for(guint n=0;n<3;n++) {
        char key[16]; g_snprintf(key,sizeof key,"number%u",n);
        g_autofree char *other=g_key_file_get_string(f,groups[i],key,NULL); g_autofree char *k=sms_normalize(other);
        if(g_str_equal(normalized,k)) { char *name=g_key_file_get_string(f,groups[i],"name",NULL); if(name && *name) return name; g_free(name); }
    }
    return g_strdup(number);
}
SmsCount sms_count(const char *text)
{
    const char *alphabet="@£$¥èéùìòÇ\nØø\rÅåΔ_ΦΓΛΩΠΨΣΘΞÆæßÉ !\"#¤%&'()*+,-./0123456789:;<=>?¡ABCDEFGHIJKLMNOPQRSTUVWXYZÄÖÑÜ§¿abcdefghijklmnopqrstuvwxyzäöñüà";
    const char *ext="\f^{}\\[~]|€";
    SmsCount c={.gsm=TRUE,.valid=TRUE};
    for(const char *p=text;*p;p=g_utf8_next_char(p)) { gunichar ch=g_utf8_get_char(p); if(!g_utf8_strchr(alphabet,-1,ch) && !g_utf8_strchr(ext,-1,ch)) c.gsm=FALSE; if(ch>0xffff) c.valid=FALSE; }
    guint single=c.gsm?160:70, multi=c.gsm?153:67, in_part=0;
    for(const char *p=text;*p;p=g_utf8_next_char(p)) { gunichar ch=g_utf8_get_char(p); c.units+=c.gsm && g_utf8_strchr(ext,-1,ch)?2:1; }
    if(c.units<=single) { c.parts=c.units?1:0; return c; }
    c.parts=1;
    for(const char *p=text;*p;p=g_utf8_next_char(p)) { gunichar ch=g_utf8_get_char(p); guint units=c.gsm && g_utf8_strchr(ext,-1,ch)?2:1; if(in_part+units>multi) {c.parts++;in_part=0;} in_part+=units; }
    if(c.parts>255) c.valid=FALSE;
    return c;
}
