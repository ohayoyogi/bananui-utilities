/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/store.h"
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <glib/gstdio.h>
static void out(const char *id,const char *status){GError *e=NULL;g_assert_true(sms_outgoing("/test/slot",id,"090-0000-0001","日本語\n[]\\文字",status,"QMI 55",&e));g_assert_no_error(e);}
static void storage(void)
{
    GError *e=NULL;out("one","pending");out("one","failed");out("one","pending");
    g_autoptr(GKeyFile) f=sms_load(&e);g_assert_no_error(e);g_autofree char *s=g_key_file_get_string(f,"one","status",NULL);g_assert_cmpstr(s,==,"failed");
    g_autofree char *text=g_key_file_get_string(f,"one","text",NULL);g_assert_cmpstr(text,==,"日本語\n[]\\文字");
    g_autofree char *path=g_build_filename(sms_dir(),"sms.ini",NULL);struct stat st;g_assert_cmpint(stat(path,&st),==,0);g_assert_cmpint(st.st_mode&0777,==,0600);
    g_assert_true(sms_receive("/test/slot","090-0000-0002","後","2026-11-15 10:00:01+09:00",42,2,2,&e));
    g_assert_true(sms_receive("/test/slot","090-0000-0002","前","2026-11-15 10:00:00+09:00",42,2,1,&e));
    g_assert_true(sms_receive("/test/slot","090-0000-0002","前","2026-11-15 10:00:00+09:00",42,2,1,&e));g_assert_no_error(e);
    g_autoptr(GKeyFile) joined=sms_load(&e);g_autoptr(GPtrArray) list=sms_list(joined);g_assert_cmpuint(list->len,==,2);
    Sms *m=g_ptr_array_index(list,0);g_assert_cmpstr(m->text,==,"前後");g_assert_cmpstr(m->status,==,"received");g_assert_cmpint(m->created,>,0);g_assert_true(m->unread);
    g_assert_true(sms_change(NULL,"09000000002",FALSE,&e));
    out("two","pending");g_assert_true(sms_pending_unknown(&e));g_autoptr(GKeyFile) final=sms_load(&e);g_autofree char *unknown=g_key_file_get_string(final,"two","status",NULL);g_assert_cmpstr(unknown,==,"unknown");
    g_assert_true(sms_change("one",NULL,TRUE,&e));g_assert_true(sms_change(NULL,"+819000000002",TRUE,&e));g_assert_no_error(e);
    g_autoptr(GKeyFile) after=sms_load(&e);g_autoptr(GPtrArray) remaining=sms_list(after);g_assert_cmpuint(remaining->len,==,1);
}
static void count(void)
{
    SmsCount c=sms_count("hellohello");g_assert_true(c.gsm);g_assert_cmpuint(c.units,==,10);g_assert_cmpuint(c.parts,==,1);
    GString *s=g_string_new("");for(int i=0;i<135;i++)g_string_append(s,"あ");c=sms_count(s->str);g_assert_false(c.gsm);g_assert_cmpuint(c.parts,==,3);g_string_free(s,TRUE);
    c=sms_count("^{}\\[~]|€");g_assert_true(c.gsm);g_assert_cmpuint(c.units,==,18);g_assert_false(sms_count("😀").valid);
    g_autofree char *a=g_strnfill(152,'A');g_autofree char *b=g_strnfill(8,'B');g_autofree char *mixed=g_strconcat(a,"^",b,NULL);g_assert_cmpuint(sms_count(mixed).parts,==,2);
    g_assert_cmpuint(sms_count("").parts,==,0);
}
static void concurrent(void)
{
    for(int i=0;i<3;i++){pid_t pid=fork();g_assert_cmpint(pid,>=,0);if(!pid){for(int j=0;j<8;j++){g_autofree char *id=g_strdup_printf("parallel-%d-%d",i,j);out(id,"sent");}_exit(0);}}
    for(int i=0;i<3;i++){int status;g_assert_cmpint(wait(&status),>,0);g_assert_cmpint(status,==,0);}
    g_autoptr(GKeyFile) f=sms_load(NULL);g_autoptr(GPtrArray) list=sms_list(f);g_assert_cmpuint(list->len,==,25);
}
static void contact(void)
{
    g_autofree char *path=g_build_filename(sms_dir(),"contacts.ini",NULL);g_setenv("BANANUI_CONTACTS_DIR",sms_dir(),TRUE);
    g_assert_true(g_file_set_contents(path,"[形式]\n版=1\n[11111111-1111-4111-8111-111111111111]\nname=テスト連絡先\nnumber0=090-0000-0001\n",-1,NULL));
    g_autofree char *name=sms_contact_name("+819000000001");g_assert_cmpstr(name,==,"テスト連絡先");
}
static void corruption(void)
{
    g_autofree char *path=g_build_filename(sms_dir(),"sms.ini",NULL);g_assert_true(g_file_set_contents(path,"壊れたファイル",-1,NULL));
    GError *e=NULL;g_assert_false(sms_outgoing("/test/slot","three","090-0000-0001","本文","sent","",&e));g_assert_nonnull(e);g_clear_error(&e);
    g_autofree char *data=NULL;g_file_get_contents(path,&data,NULL,NULL);g_assert_cmpstr(data,==,"壊れたファイル");
}
int main(int argc,char **argv)
{
    g_test_init(&argc,&argv,NULL);g_autofree char *dir=g_dir_make_tmp("sms-store-XXXXXX",NULL);g_setenv("BANANUI_SMS_DIR",dir,TRUE);
    g_test_add_func("/sms/01-storage",storage);g_test_add_func("/sms/02-count",count);g_test_add_func("/sms/03-concurrent",concurrent);g_test_add_func("/sms/04-contact",contact);g_test_add_func("/sms/05-corruption",corruption);
    int status=g_test_run();g_autoptr(GDir) d=g_dir_open(dir,0,NULL);const char *name;while((name=g_dir_read_name(d))){g_autofree char *p=g_build_filename(dir,name,NULL);g_unlink(p);}g_rmdir(dir);return status;
}
