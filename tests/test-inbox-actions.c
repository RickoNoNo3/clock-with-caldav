/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/inbox-actions.h"
#include "service/synchronization.h"
#include <string.h>
#include <glib/gstdio.h>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
static void fault(const gchar *text) { g_assert_true(g_file_set_contents(g_getenv("CWC_TEST_MEETING_FAULT"),text,-1,NULL)); }
static guint count_acks(void) { g_autofree gchar *text=NULL; g_assert_true(g_file_get_contents(g_getenv("CWC_TEST_INBOX_ACK_LOG"),&text,NULL,NULL)); guint count=0; for(gchar *p=text;*p;p++) if(*p=='\n') count++; return count; }
static GPtrArray *pending(const gchar *source,guint count) { g_autoptr(GError) error=NULL; GPtrArray *list=cwc_inbox_acks_list(source,&error); g_assert_no_error(error); g_assert_nonnull(list); g_assert_cmpuint(list->len,==,count); return list; }
static gint hold_source(void) {
  g_autofree gchar *root=g_build_filename(g_get_user_data_dir(),"clock-with-caldav","inbox-actions-v1",NULL); g_autoptr(GDir) dir=g_dir_open(root,0,NULL); g_assert_nonnull(dir); const gchar *name;
  while((name=g_dir_read_name(dir))) if(strcmp(name,".lock") && g_str_has_suffix(name,".lock")) { g_autofree gchar *path=g_build_filename(root,name,NULL); gint fd=g_open(path,O_RDWR|O_CLOEXEC,0); g_assert_cmpint(fd,>=,0); g_assert_cmpint(flock(fd,LOCK_EX|LOCK_NB),==,0); return fd; }
  g_assert_not_reached(); return -1;
}
static void pump(void) { while(g_main_context_iteration(NULL,FALSE)); g_usleep(1000); }
void cwc_test_inbox_actions(void) {
  if(!g_getenv("CWC_TEST_INBOX_MODE")) { g_test_skip("Requires private scheduling fixture"); return; }
  g_assert_cmpstr(g_getenv("CWC_TEST_ISOLATED"),==,"1"); const gchar *url=g_getenv("CWC_TEST_DAV_URL"); g_assert_true(g_str_has_prefix(url,"http://127.0.0.1:"));
  g_autoptr(GError) error=NULL;
  if(g_test_subprocess()) { g_autoptr(GPtrArray) list=pending(NULL,1); CwcInboxAck *ack=list->pdata[0]; g_assert_nonnull(ack->message->text); g_assert_cmpuint(ack->attempts,==,1); g_assert_false(ack->blocked); return; }
  fault("{}"); g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_dav(registry,"Durable inbox",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error); g_assert_no_error(error);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error);
  g_autoptr(GPtrArray) messages=cwc_inbox_read(client,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(messages->len,>=,2); CwcInboxMessage *message=messages->pdata[0]; const gchar *uid=e_source_get_uid(source); guint before=count_acks();
  g_autoptr(GCancellable) cancel=g_cancellable_new(); g_cancellable_cancel(cancel); g_assert_false(cwc_inbox_ack_submit(registry,source,message,NULL,cancel,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED); g_clear_error(&error); g_autoptr(GPtrArray) zero=pending(uid,0);
  fault("{\"inbox_mode\":\"delete-unavailable\"}"); g_assert_true(cwc_inbox_ack_submit(registry,source,message,NULL,NULL,&error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) first=pending(uid,1); CwcInboxAck *original=first->pdata[0]; g_assert_false(original->blocked); g_assert_cmpuint(original->attempts,==,1); g_assert_nonnull(strstr(original->last_error,"503")); g_assert_cmpuint(count_acks(),==,before);
  g_test_trap_subprocess(NULL,10*G_USEC_PER_SEC,0); g_test_trap_assert_passed();
  g_autofree gchar *store_root=g_build_filename(g_get_user_data_dir(),"clock-with-caldav","inbox-actions-v1",NULL),*record_name=g_strconcat(original->id,".ini",NULL),*record_path=g_build_filename(store_root,record_name,NULL),*saved_record=NULL;
  g_assert_true(g_file_get_contents(record_path,&saved_record,NULL,&error)); g_assert_no_error(error); GStatBuf info; g_assert_cmpint(g_stat(record_path,&info),==,0); g_assert_cmpint(info.st_mode & 0777,==,0600);
  g_assert_true(g_file_set_contents(record_path,"broken acknowledgement",-1,&error)); g_assert_no_error(error); g_autoptr(GPtrArray) damaged=cwc_inbox_acks_list(uid,&error); g_assert_null(damaged); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA); g_clear_error(&error); g_assert_true(g_file_test(record_path,G_FILE_TEST_EXISTS)); g_assert_true(g_file_set_contents(record_path,saved_record,-1,&error)); g_assert_no_error(error);
  gint lock=hold_source(); g_assert_false(cwc_inbox_ack_submit(registry,source,message,original->fingerprint,NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_BUSY); g_clear_error(&error); g_assert_false(cwc_inbox_ack_cancel(original,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_BUSY); g_clear_error(&error); g_autofree CwcReplayResult *busy=cwc_inbox_acks_replay(registry,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(busy->busy,==,1); close(lock);
  g_autoptr(ESource) registered=e_source_registry_ref_source(registry,uid); g_assert_nonnull(registered); e_source_set_enabled(registered,FALSE); g_assert_false(cwc_inbox_ack_submit(registry,source,message,original->fingerprint,NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED); g_clear_error(&error); e_source_set_enabled(registered,TRUE);
  g_autofree CwcReplayResult *early=cwc_inbox_acks_replay(registry,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(early->blocked,==,1);
  g_assert_true(cwc_inbox_ack_submit(registry,source,message,original->fingerprint,NULL,&error)); g_assert_no_error(error); g_autoptr(GPtrArray) second=pending(uid,1); CwcInboxAck *newer=second->pdata[0]; g_assert_cmpuint(newer->attempts,==,2);
  g_assert_false(cwc_inbox_ack_cancel(original,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG); g_clear_error(&error);
  g_autoptr(CwcInboxMessage) changed=cwc_inbox_message_new(uid,message->inbox,message->href,"\"new-version\"",message->text); changed->principal=g_strdup(message->principal); g_assert_false(cwc_inbox_ack_submit(registry,source,changed,NULL,NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG); g_clear_error(&error);
  g_assert_true(cwc_inbox_ack_cancel(newer,&error)); g_assert_no_error(error); g_autoptr(GPtrArray) cancelled=pending(uid,0);
  g_assert_true(cwc_inbox_ack_submit(registry,source,message,NULL,NULL,&error)); g_assert_no_error(error); g_autoptr(GPtrArray) recreated=pending(uid,1); CwcInboxAck *replacement=recreated->pdata[0]; g_assert_cmpstr(replacement->fingerprint,!=,original->fingerprint); g_assert_false(cwc_inbox_ack_cancel(original,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG); g_clear_error(&error); g_assert_true(cwc_inbox_ack_cancel(replacement,&error)); g_assert_no_error(error);
  fault("{\"inbox_discovery_status\":404}"); g_assert_true(cwc_inbox_ack_submit(registry,source,message,NULL,NULL,&error)); g_assert_no_error(error); g_autoptr(GPtrArray) discovery=pending(uid,1); CwcInboxAck *missing=discovery->pdata[0]; g_assert_true(missing->blocked); g_assert_cmpuint(count_acks(),==,before); g_assert_true(cwc_inbox_ack_cancel(missing,&error)); g_assert_no_error(error);
  fault("{\"principal_endpoint\":\"/different-principal/\"}"); g_assert_true(cwc_inbox_ack_submit(registry,source,message,NULL,NULL,&error)); g_assert_no_error(error); g_autoptr(GPtrArray) principal=pending(uid,1); CwcInboxAck *moved=principal->pdata[0]; g_assert_true(moved->blocked); g_autoptr(CwcInboxSearch) switched=cwc_inbox_find_events(client,message,NULL,&error); g_assert_null(switched); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED); g_clear_error(&error); g_assert_cmpuint(count_acks(),==,before); g_assert_true(cwc_inbox_ack_cancel(moved,&error)); g_assert_no_error(error);
  fault("{\"inbox_mode\":\"changed\"}"); g_assert_true(cwc_inbox_ack_submit(registry,source,message,NULL,NULL,&error)); g_assert_no_error(error); g_autoptr(GPtrArray) conflict=pending(uid,1); CwcInboxAck *blocked=conflict->pdata[0]; g_assert_true(blocked->blocked); g_assert_nonnull(strstr(blocked->last_error,"412"));
  fault("{}"); g_assert_true(cwc_inbox_ack_submit(registry,source,message,blocked->fingerprint,NULL,&error)); g_assert_no_error(error); g_autoptr(GPtrArray) done=pending(uid,0); g_assert_cmpuint(count_acks(),==,before+1);
  fault("{\"inbox_mode\":\"delete-gone\"}");
  g_assert_true(cwc_inbox_ack_submit(registry,source,message,NULL,NULL,&error)); g_assert_no_error(error); g_autoptr(GPtrArray) repeated=pending(uid,0); g_assert_cmpuint(count_acks(),==,before+1);
  CwcInboxMessage *next=messages->pdata[1]; fault("{\"inbox_mode\":\"delete-drop\"}"); g_assert_true(cwc_inbox_ack_submit(registry,source,next,NULL,NULL,&error)); g_assert_no_error(error); g_assert_cmpuint(count_acks(),==,before+2); g_autoptr(GPtrArray) interrupted=cwc_inbox_acks_list(uid,&error); g_assert_no_error(error); if(interrupted->len) { CwcInboxAck *pending=interrupted->pdata[0]; g_test_message("Interrupted acknowledgement: %s:%d (%s)",pending->error_domain,pending->error_code,pending->last_error); g_assert_false(pending->blocked); } fault("{}");
  if(interrupted->len) { CwcInboxAck *pending=interrupted->pdata[0]; g_assert_cmpint(pending->retry_at,<=,g_get_real_time()/G_USEC_PER_SEC+5); while(g_get_real_time()/G_USEC_PER_SEC<pending->retry_at) pump(); }
  g_autofree CwcReplayResult *loss_replay=cwc_inbox_acks_replay(registry,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(loss_replay->completed,==,interrupted->len); g_assert_cmpuint(count_acks(),==,before+2);
  g_assert_true(cwc_inbox_ack_submit(registry,source,next,NULL,NULL,&error)); g_assert_no_error(error); g_autoptr(GPtrArray) lost=pending(uid,0); g_assert_cmpuint(count_acks(),==,before+2);
  g_autoptr(GPtrArray) remaining=cwc_inbox_read(client,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(remaining->len,>=,1); CwcInboxMessage *last=remaining->pdata[0];
  fault("{\"inbox_mode\":\"delete-unavailable\"}"); g_assert_true(cwc_inbox_ack_submit(registry,source,last,NULL,NULL,&error)); g_assert_no_error(error); lock=hold_source(); g_assert_true(cwc_inbox_acks_forget(uid,&error)); g_assert_no_error(error); close(lock); g_autofree CwcReplayResult *removed=cwc_inbox_acks_replay(registry,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(removed->completed,==,1); g_autoptr(GPtrArray) forgotten=pending(uid,0); g_assert_false(cwc_inbox_ack_submit(registry,source,last,NULL,NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND); g_clear_error(&error);
  g_autoptr(ESource) resumed=cwc_calendar_create_dav(registry,"Resumed inbox",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error); g_assert_no_error(error);
  g_autoptr(CwcInboxMessage) rebound=cwc_inbox_message_new(e_source_get_uid(resumed),last->inbox,last->href,last->etag,last->text);
  rebound->principal=g_strdup(last->principal);
  g_assert_true(cwc_inbox_ack_submit(registry,resumed,rebound,NULL,NULL,&error)); g_assert_no_error(error);
  g_autoptr(CwcSynchronization) stopped=cwc_synchronization_new(registry); cwc_synchronization_stop(stopped); fault("{}"); g_autoptr(CwcSynchronization) background=cwc_synchronization_new(registry);
  gint64 deadline=g_get_monotonic_time()+20*G_USEC_PER_SEC; gboolean finished=FALSE;
  while(g_get_monotonic_time()<deadline) { g_autoptr(GPtrArray) list=cwc_inbox_acks_list(e_source_get_uid(resumed),&error); g_assert_no_error(error); if(!list->len) { finished=TRUE; break; } pump(); }
  cwc_synchronization_stop(background); g_assert_true(finished); g_assert_cmpuint(count_acks(),==,before+3);
}
