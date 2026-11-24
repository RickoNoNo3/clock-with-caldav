/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/inbox-cache.h"
#include <glib/gstdio.h>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
static const gchar *url="https://example.test/calendar/",*user="owner@example.test";
static const gchar *text="BEGIN:VCALENDAR\r\nVERSION:2.0\r\nMETHOD:CANCEL\r\nBEGIN:VEVENT\r\nUID:same-uid\r\nSUMMARY:会议 中文\r\nX-TEST:preserved\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
static GPtrArray *messages(const gchar *source) {
  GPtrArray *rows=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_inbox_message_unref);
  g_ptr_array_add(rows,cwc_inbox_message_new(source,"https://example.test/inbox/","https://example.test/inbox/one.ics","\"first\"",text));
  g_ptr_array_add(rows,cwc_inbox_message_new(source,"https://example.test/inbox/","https://example.test/inbox/two.ics","\"second\"",text));
  g_ptr_array_add(rows,cwc_inbox_message_new(source,"https://example.test/inbox/","https://example.test/inbox/bad.ics",NULL,"broken calendar"));
  for(guint i=0;i<rows->len;i++) ((CwcInboxMessage *)rows->pdata[i])->principal=g_strdup("https://example.test/principal/");
  return rows;
}
static void roundtrip(void) {
  g_autoptr(GError) error=NULL;
  if(g_test_subprocess()) {
    g_autoptr(CwcInboxCopy) copy=cwc_inbox_cache_read("roundtrip",url,user,NULL,&error); g_assert_no_error(error); g_assert_nonnull(copy); g_assert_cmpuint(copy->messages->len,==,3);
    CwcInboxMessage *first=copy->messages->pdata[0],*second=copy->messages->pdata[1],*bad=copy->messages->pdata[2];
    g_assert_cmpstr(first->principal,==,"https://example.test/principal/"); g_assert_cmpstr(first->text,==,text); g_assert_cmpstr(first->uid,==,"same-uid"); g_assert_cmpstr(first->summary,==,"会议 中文"); g_assert_cmpstr(second->etag,==,"\"second\""); g_assert_nonnull(bad->error); g_assert_null(bad->etag); g_assert_cmpstr(bad->text,==,"broken calendar"); g_assert_cmpint(copy->saved_at,>,0); return;
  }
  g_autoptr(GPtrArray) rows=messages("roundtrip"); g_assert_true(cwc_inbox_cache_store("roundtrip",url,user,rows,NULL,&error)); g_assert_no_error(error);
  g_test_trap_subprocess(NULL,10*G_USEC_PER_SEC,0); g_test_trap_assert_passed();
  g_ptr_array_add(rows,cwc_inbox_message_ref(rows->pdata[0])); g_assert_false(cwc_inbox_cache_store("roundtrip",url,user,rows,NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA); g_clear_error(&error);
  g_autoptr(CwcInboxCopy) retained=cwc_inbox_cache_read("roundtrip",url,user,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(retained->messages->len,==,3);
}
static void scope(void) {
  g_autoptr(GError) error=NULL; g_autoptr(GPtrArray) rows=messages("scope");
  g_assert_true(cwc_inbox_cache_store("scope",url,user,rows,NULL,&error)); g_assert_no_error(error);
  const gchar *sources[]={"other","scope","scope"},*urls[]={url,"https://example.test/other/",url},*users[]={user,user,"other@example.test"};
  for(guint i=0;i<G_N_ELEMENTS(sources);i++) { g_autoptr(CwcInboxCopy) copy=cwc_inbox_cache_read(sources[i],urls[i],users[i],NULL,&error); g_assert_null(copy); g_assert_error(error,G_FILE_ERROR,G_FILE_ERROR_NOENT); g_clear_error(&error); }
  g_autoptr(GCancellable) cancel=g_cancellable_new(); g_cancellable_cancel(cancel);
  g_assert_false(cwc_inbox_cache_store("scope",url,user,rows,cancel,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED); g_clear_error(&error);
  g_autoptr(CwcInboxCopy) cancelled=cwc_inbox_cache_read("scope",url,user,cancel,&error); g_assert_null(cancelled); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED); g_clear_error(&error);
  g_ptr_array_set_size(rows,0); g_assert_true(cwc_inbox_cache_store("scope",url,user,rows,NULL,&error)); g_assert_no_error(error);
  g_autoptr(CwcInboxCopy) empty=cwc_inbox_cache_read("scope",url,user,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(empty->messages->len,==,0);
  g_assert_true(cwc_inbox_cache_store("anonymous",url,NULL,rows,NULL,&error)); g_assert_no_error(error);
  g_autoptr(CwcInboxCopy) anonymous=cwc_inbox_cache_read("anonymous",url,"",NULL,&error); g_assert_no_error(error); g_assert_nonnull(anonymous);
}
static gchar *copy_path(const gchar *source) {
  g_autofree gchar *hash=g_compute_checksum_for_string(G_CHECKSUM_SHA256,source,-1),*folder=g_build_filename(g_get_user_cache_dir(),"clock-with-caldav","inbox-v1",hash,NULL);
  g_autoptr(GDir) dir=g_dir_open(folder,0,NULL); g_assert_nonnull(dir); const gchar *name;
  while((name=g_dir_read_name(dir))) if(g_str_has_suffix(name,".ini")) return g_build_filename(folder,name,NULL);
  g_assert_not_reached(); return NULL;
}
static void damaged(void) {
  g_autoptr(GError) error=NULL; g_autoptr(GPtrArray) rows=messages("damage");
  for(guint i=0;i<5;i++) {
    g_assert_true(cwc_inbox_cache_store("damage",url,user,rows,NULL,&error)); g_assert_no_error(error); g_autofree gchar *path=copy_path("damage");
    GStatBuf info; g_assert_cmpint(g_stat(path,&info),==,0); g_assert_cmpint(info.st_mode & 0777,==,0600);
    g_autoptr(GKeyFile) envelope=g_key_file_new(); g_assert_true(g_key_file_load_from_file(envelope,path,G_KEY_FILE_NONE,&error)); g_assert_no_error(error);
    if(!i) g_key_file_set_string(envelope,"Copy","sha256","bad checksum");
    else {
      g_autofree gchar *payload=g_key_file_get_string(envelope,"Copy","payload",NULL); g_autoptr(GKeyFile) key=g_key_file_new(); g_assert_true(g_key_file_load_from_data(key,payload,-1,G_KEY_FILE_NONE,&error)); g_assert_no_error(error);
      if(i==1) g_key_file_set_integer(key,"Inbox","version",99);
      if(i==2) g_key_file_set_string(key,"Inbox","source","different-source");
      if(i==3) g_key_file_set_string(key,"Message 0","href","https://example.test/elsewhere/one.ics");
      g_autofree gchar *changed=g_key_file_to_data(key,NULL,NULL),*checksum=g_compute_checksum_for_string(G_CHECKSUM_SHA256,changed,-1); g_key_file_set_string(envelope,"Copy","payload",changed); g_key_file_set_string(envelope,"Copy","sha256",checksum);
    }
    g_autofree gchar *serialized=g_key_file_to_data(envelope,NULL,NULL); g_assert_true(g_file_set_contents(path,serialized,-1,&error)); g_assert_no_error(error);
    if(i==4) { g_assert_true(g_file_set_contents(path,"broken copy",-1,&error)); g_assert_no_error(error); }
    g_autoptr(CwcInboxCopy) copy=cwc_inbox_cache_read("damage",url,user,NULL,&error); g_assert_null(copy); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA); g_clear_error(&error);
  }
}
static void cleanup(void) {
  g_autoptr(GError) error=NULL; g_autoptr(GPtrArray) rows=messages("removed"); g_assert_true(cwc_inbox_cache_store("removed",url,user,rows,NULL,&error)); g_assert_no_error(error);
  g_autofree gchar *path=copy_path("removed"); g_assert_true(cwc_inbox_cache_forget("removed",NULL,&error)); g_assert_no_error(error); g_assert_false(g_file_test(path,G_FILE_TEST_EXISTS));
  g_autoptr(CwcInboxCopy) copy=cwc_inbox_cache_read("removed",url,user,NULL,&error); g_assert_null(copy); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND); g_clear_error(&error);
  g_assert_false(cwc_inbox_cache_store("removed",url,user,rows,NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND); g_clear_error(&error);
  g_assert_true(cwc_inbox_cache_forget("removed",NULL,&error)); g_assert_no_error(error);
}
static void request_order(void) {
  g_autoptr(GError) error=NULL; g_autoptr(GPtrArray) original=messages("ordered"),empty=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_inbox_message_unref); gint64 started=g_get_monotonic_time();
  if(g_test_subprocess()) { g_assert_true(cwc_inbox_cache_store_started("ordered",url,user,original,0,NULL,&error)); g_assert_no_error(error); return; }
  g_assert_true(cwc_inbox_cache_store_started("ordered",url,user,empty,started+1000,NULL,&error)); g_assert_no_error(error);
  g_test_trap_subprocess(NULL,10*G_USEC_PER_SEC,0); g_test_trap_assert_passed();
  g_assert_true(cwc_inbox_cache_store_started("ordered",url,user,original,started,NULL,&error)); g_assert_no_error(error);
  g_autoptr(CwcInboxCopy) latest=cwc_inbox_cache_read("ordered",url,user,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(latest->messages->len,==,0); g_assert_cmpint(latest->requested_at,==,started+1000); g_assert_nonnull(latest->boot_id);
  g_assert_true(cwc_inbox_cache_store_started("ordered",url,user,original,started+2000,NULL,&error)); g_assert_no_error(error);
  g_autoptr(CwcInboxCopy) newer=cwc_inbox_cache_read("ordered",url,user,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(newer->messages->len,==,3);
  /* A different boot has a separate monotonic clock. */
  g_autofree gchar *path=copy_path("ordered"); g_autoptr(GKeyFile) envelope=g_key_file_new(),key=g_key_file_new(); g_assert_true(g_key_file_load_from_file(envelope,path,G_KEY_FILE_NONE,&error)); g_assert_no_error(error);
  g_autofree gchar *payload=g_key_file_get_string(envelope,"Copy","payload",NULL); g_assert_true(g_key_file_load_from_data(key,payload,-1,G_KEY_FILE_NONE,&error)); g_assert_no_error(error); g_autofree gchar *other_boot=g_uuid_string_random(); g_key_file_set_string(key,"Inbox","boot-id",other_boot);
  g_autofree gchar *changed=g_key_file_to_data(key,NULL,NULL),*sum=g_compute_checksum_for_string(G_CHECKSUM_SHA256,changed,-1); g_key_file_set_string(envelope,"Copy","payload",changed); g_key_file_set_string(envelope,"Copy","sha256",sum); g_autofree gchar *serialized=g_key_file_to_data(envelope,NULL,NULL); g_assert_true(g_file_set_contents(path,serialized,-1,&error)); g_assert_no_error(error);
  g_assert_true(cwc_inbox_cache_store_started("ordered",url,user,empty,started,NULL,&error)); g_assert_no_error(error); g_autoptr(CwcInboxCopy) rebooted=cwc_inbox_cache_read("ordered",url,user,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(rebooted->messages->len,==,0);
}
static gpointer cancel_soon(gpointer data) { g_usleep(30000); g_cancellable_cancel(data); return NULL; }
static void lock_cancel(void) {
  g_autoptr(GError) error=NULL; g_autoptr(GPtrArray) rows=messages("locked"); g_assert_true(cwc_inbox_cache_store("locked",url,user,rows,NULL,&error)); g_assert_no_error(error);
  g_autofree gchar *hash=g_compute_checksum_for_string(G_CHECKSUM_SHA256,"locked",-1),*name=g_strconcat(hash,".lock",NULL),*path=g_build_filename(g_get_user_cache_dir(),"clock-with-caldav","inbox-v1",name,NULL);
  gint fd=g_open(path,O_RDWR|O_CLOEXEC,0); g_assert_cmpint(fd,>=,0); g_assert_cmpint(flock(fd,LOCK_EX|LOCK_NB),==,0);
  g_autoptr(GCancellable) cancel=g_cancellable_new(); GThread *thread=g_thread_new("cancel-copy",cancel_soon,cancel); gint64 start=g_get_monotonic_time();
  g_autoptr(CwcInboxCopy) blocked=cwc_inbox_cache_read("locked",url,user,cancel,&error); g_thread_join(thread); close(fd); g_assert_null(blocked); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED); g_clear_error(&error); g_assert_cmpint(g_get_monotonic_time()-start,<,G_USEC_PER_SEC);
  g_autoptr(CwcInboxCopy) retained=cwc_inbox_cache_read("locked",url,user,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(retained->messages->len,==,3);
}
int main(int argc,char **argv) {
  g_assert_cmpstr(g_getenv("CWC_TEST_ISOLATED"),==,"1"); g_test_init(&argc,&argv,NULL);
  g_test_add_func("/inbox-cache/process-roundtrip",roundtrip); g_test_add_func("/inbox-cache/scope-and-empty",scope); g_test_add_func("/inbox-cache/damage",damaged); g_test_add_func("/inbox-cache/removal",cleanup); g_test_add_func("/inbox-cache/lock-cancel",lock_cancel); g_test_add_func("/inbox-cache/request-order",request_order); return g_test_run();
}
