/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/inbox.h"
#include "backends/edit.h"
#include <string.h>
#include <glib/gstdio.h>
static const gchar *sample="BEGIN:VCALENDAR\r\nVERSION:2.0\r\nMETHOD:CANCEL\r\nBEGIN:VEVENT\r\nUID:inbox-uid\r\nDTSTAMP:20260301T000000Z\r\nSUMMARY:Cancelled 中文\r\nORGANIZER:mailto:other@example.test\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
static void parser(void) {
  g_autoptr(CwcInboxMessage) m=cwc_inbox_message_new("source","https://example.test/inbox/","https://example.test/inbox/one.ics","\"one\"",sample);
  g_assert_no_error(m->error); g_assert_cmpstr(m->method,==,"CANCEL"); g_assert_cmpstr(m->uid,==,"inbox-uid"); g_assert_cmpstr(m->summary,==,"Cancelled 中文"); g_assert_nonnull(m->identity);
  const gchar *bad[]={"", "invalid", "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nEND:VCALENDAR\r\n", "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nMETHOD:REPLY\r\nBEGIN:VEVENT\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n"};
  for(guint i=0;i<G_N_ELEMENTS(bad);i++) { g_autoptr(CwcInboxMessage) invalid=cwc_inbox_message_new("s","inbox","href","\"tag\"",bad[i]); g_assert_nonnull(invalid->error); }
}
static void resources(void) {
  g_autoptr(GError) error=NULL; const gchar *bad[]={"../calendar/event.ics","/inbox/", "nested/event.ics","%2e%2e/calendar/event.ics","event%2fchild.ics","https://foreign.test/inbox/event.ics","http://example.test/inbox/event.ics","https://user@example.test/inbox/event.ics","event.ics?other=1","event.ics#fragment"};
  for(guint i=0;i<G_N_ELEMENTS(bad);i++) { g_autofree gchar *uri=cwc_inbox_resource_uri("https://example.test/inbox/",bad[i],&error); g_assert_null(uri); g_assert_nonnull(error); g_clear_error(&error); }
  g_autofree gchar *uri=cwc_inbox_resource_uri("https://example.test/inbox/","event.ics",&error); g_assert_no_error(error); g_assert_cmpstr(uri,==,"https://example.test/inbox/event.ics");
}
static void fault(const gchar *value) { g_assert_true(g_file_set_contents(g_getenv("CWC_TEST_MEETING_FAULT"),value,-1,NULL)); }
static guint acknowledgements(void) { g_autofree gchar *text=NULL; g_assert_true(g_file_get_contents(g_getenv("CWC_TEST_INBOX_ACK_LOG"),&text,NULL,NULL)); guint count=0; for(gchar *p=text;*p;p++) if(*p=='\n') count++; return count; }
static gpointer cancel_request(gpointer data) {
  gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(!g_file_test(g_getenv("CWC_TEST_INBOX_ACTIVE"),G_FILE_TEST_EXISTS) && g_get_monotonic_time()<until) g_usleep(1000);
  g_assert_true(g_file_test(g_getenv("CWC_TEST_INBOX_ACTIVE"),G_FILE_TEST_EXISTS)); g_cancellable_cancel(data); return NULL;
}
static void protocol(void) {
  if(!g_getenv("CWC_TEST_INBOX_MODE")) { g_test_skip("Requires the private inbox scheduling fixture"); return; }
  g_assert_cmpstr(g_getenv("CWC_TEST_ISOLATED"),==,"1"); g_assert_true(g_str_has_prefix(g_getenv("CWC_TEST_DAV_URL") ?: "","http://127.0.0.1:") || g_str_has_prefix(g_getenv("CWC_TEST_DAV_URL") ?: "","https://127.0.0.1:"));
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); g_autoptr(ESource) source=cwc_calendar_create_dav(registry,"Inbox",g_getenv("CWC_TEST_DAV_URL"),g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error); g_assert_no_error(error); g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error);
  g_autoptr(GPtrArray) messages=cwc_inbox_read(client,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(messages->len,==,4);
  CwcInboxMessage *first=messages->pdata[0],*update=messages->pdata[1],*cancel=messages->pdata[2]; g_assert_no_error(first->error); g_assert_cmpstr(first->uid,==,update->uid); g_assert_cmpstr(first->uid,==,cancel->uid); g_assert_cmpstr(first->href,!=,update->href); g_assert_cmpstr(cancel->method,==,"CANCEL");
  const gchar *invalid[]={"malformed","external","denied","redirect-report"};
  for(guint i=0;i<G_N_ELEMENTS(invalid);i++) { g_autofree gchar *setting=g_strdup_printf("{\"inbox_mode\":\"%s\"}",invalid[i]); fault(setting); g_autoptr(GPtrArray) bad=cwc_inbox_read(client,NULL,&error); g_assert_null(bad); g_assert_nonnull(error); g_clear_error(&error); }
  const gchar *partial[]={"weak","duplicate-tag","invalid-message","nested-tag","nested-data","separate","split-data"};
  for(guint i=0;i<G_N_ELEMENTS(partial);i++) { g_autofree gchar *setting=g_strdup_printf("{\"inbox_mode\":\"%s\"}",partial[i]); fault(setting); g_autoptr(GPtrArray) read=cwc_inbox_read(client,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(read->len,==,4); CwcInboxMessage *item=read->pdata[0]; if(i<5) g_assert_nonnull(item->error); else g_assert_no_error(item->error); }
  const gchar *denied[]={"changed","delete-denied","delete-redirect","delete-multistatus"};
  for(guint i=0;i<G_N_ELEMENTS(denied);i++) { g_autofree gchar *setting=g_strdup_printf("{\"inbox_mode\":\"%s\"}",denied[i]); fault(setting); g_assert_false(cwc_inbox_acknowledge(client,first,NULL,&error)); g_assert_nonnull(error); g_clear_error(&error); g_assert_cmpuint(acknowledgements(),==,0); }
  fault("{\"inbox_endpoint\":\"/new-inbox/\"}"); g_assert_false(cwc_inbox_acknowledge(client,first,NULL,&error)); g_assert_nonnull(error); g_clear_error(&error); fault("{}");
  g_autoptr(CwcInboxMessage) forged=cwc_inbox_message_new(first->source,first->inbox,"../calendar/unrelated.ics",first->etag,sample); g_assert_false(cwc_inbox_acknowledge(client,forged,NULL,&error)); g_assert_nonnull(error); g_clear_error(&error);
  g_assert_true(cwc_inbox_acknowledge(client,first,NULL,&error)); g_assert_no_error(error); g_assert_cmpuint(acknowledgements(),==,1);
  g_autoptr(GPtrArray) after=cwc_inbox_read(client,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(after->len,==,3); g_assert_cmpstr(((CwcInboxMessage *)after->pdata[0])->uid,==,first->uid);
  g_unlink(g_getenv("CWC_TEST_INBOX_ACTIVE")); fault("{\"inbox_mode\":\"slow\"}"); g_autoptr(GCancellable) inflight=g_cancellable_new(); GThread *canceller=g_thread_new("inbox-cancel",cancel_request,inflight); gint64 began=g_get_monotonic_time();
  g_autoptr(GPtrArray) interrupted=cwc_inbox_read(client,inflight,&error); g_thread_join(canceller); g_assert_null(interrupted); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED); g_clear_error(&error); g_assert_cmpint(g_get_monotonic_time()-began,<,4*G_USEC_PER_SEC); fault("{}");
  g_autoptr(GCancellable) cancellation=g_cancellable_new(); g_cancellable_cancel(cancellation); g_autoptr(GPtrArray) aborted=cwc_inbox_read(client,cancellation,&error); g_assert_null(aborted); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED); g_clear_error(&error); g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(source)); g_assert_nonnull(registered); gboolean removed=e_source_remove_sync(registered,NULL,&error); g_assert_no_error(error); g_assert_true(removed);
}
void cwc_test_inbox_search(void);
void cwc_test_inbox_actions(void);
int main(int argc,char **argv) { g_test_init(&argc,&argv,NULL); g_test_add_func("/inbox/parser",parser); g_test_add_func("/inbox/resource-boundary",resources); g_test_add_func("/inbox/protocol",protocol); g_test_add_func("/inbox/account-event-search",cwc_test_inbox_search); g_test_add_func("/inbox/durable-acknowledgements",cwc_test_inbox_actions); return g_test_run(); }
