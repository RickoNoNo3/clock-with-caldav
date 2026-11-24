/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/inbox.h"
#include "backends/dav-collections.h"
#include <libxml/uri.h>
#include <string.h>
#include "inbox-search-fixture.h"
static void fault(const gchar *json) { g_assert_true(g_file_set_contents(g_getenv("CWC_TEST_MEETING_FAULT"),json,-1,NULL)); }
static void put(ECalClient *client,ICalComponent *calendar) { g_autoptr(GError) error=NULL; g_assert_true(cwc_calendar_family_write(client,"inbox-event",calendar,NULL,NULL,&error)); g_assert_no_error(error); }
void cwc_test_inbox_search(void) {
  if(!g_getenv("CWC_TEST_INBOX_MODE")) { g_test_skip("Requires the private inbox scheduling fixture"); return; }
  g_assert_cmpstr(g_getenv("CWC_TEST_ISOLATED"),==,"1"); g_assert_true(g_str_has_prefix(g_getenv("CWC_TEST_DAV_URL") ?: "","http://127.0.0.1:") || g_str_has_prefix(g_getenv("CWC_TEST_DAV_URL") ?: "","https://127.0.0.1:"));
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  g_autoptr(ESource) origin=cwc_test_inbox_source(registry,"Origin",g_getenv("CWC_TEST_DAV_URL"),g_getenv("CWC_TEST_DAV_USER")); g_autoptr(ECalClient) client=cwc_calendar_connect(origin,NULL,&error); g_assert_no_error(error);
  g_autoptr(GPtrArray) inbox=cwc_inbox_read(client,NULL,&error); g_assert_no_error(error); CwcInboxMessage *message=inbox->pdata[0];
  g_autoptr(CwcInboxSearch) empty=cwc_inbox_find_events(client,message,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(empty->events->len,==,0); g_assert_cmpuint(empty->errors->len,==,0);
  g_autofree gchar *other_url=cwc_test_inbox_collection(registry,origin,"inbox-other"); g_autoptr(ESource) other=cwc_test_inbox_source(registry,"Other calendar",other_url,g_getenv("CWC_TEST_DAV_USER")); g_autoptr(ECalClient) other_client=cwc_calendar_connect(other,NULL,&error); g_assert_no_error(error);
  g_autoptr(ICalComponent) calendar=cwc_test_inbox_calendar("Other calendar event","external@example.test"); put(other_client,calendar);
  g_autoptr(CwcInboxSearch) one=cwc_inbox_find_events(client,message,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(one->events->len,==,1); g_assert_cmpuint(one->errors->len,==,0);
  CwcInboxEvent *found=one->events->pdata[0]; g_assert_cmpstr(found->calendar_uid,==,e_source_get_uid(other)); g_assert_nonnull(found->start_zone); g_assert_nonnull(found->end_zone); g_assert_cmpstr(i_cal_timezone_get_tzid(found->start_zone),==,"Test/Inbox");
  g_autoptr(ICalTime) start=i_cal_component_get_dtstart(found->version->component); g_autoptr(GDateTime) expected=g_date_time_new_utc(2026,3,2,6,30,0); g_assert_cmpint(i_cal_time_as_timet_with_zone(start,found->start_zone),==,g_date_time_to_unix(expected));
  put(client,calendar);
  g_autoptr(ESource) disabled=cwc_test_inbox_source(registry,"Disabled duplicate",g_getenv("CWC_TEST_DAV_URL"),g_getenv("CWC_TEST_DAV_USER")),foreign=cwc_test_inbox_source(registry,"Other principal",g_getenv("CWC_TEST_DAV_URL"),"readonly");
  g_autoptr(ESource) disable_registered=e_source_registry_ref_source(registry,e_source_get_uid(disabled)); g_assert_nonnull(disable_registered); e_source_set_enabled(disable_registered,FALSE); g_assert_true(e_source_write_sync(disable_registered,NULL,&error)); g_assert_no_error(error);
  xmlURIPtr foreign_uri=xmlParseURI(g_getenv("CWC_TEST_DAV_URL")); xmlFree(foreign_uri->server); foreign_uri->server=(char *)xmlStrdup(BAD_CAST "127.0.0.2"); xmlChar *foreign_text=xmlSaveUri(foreign_uri); g_autoptr(ESource) different_origin=cwc_test_inbox_source(registry,"Different origin",(const gchar *)foreign_text,g_getenv("CWC_TEST_DAV_USER")); xmlFree(foreign_text); xmlFreeURI(foreign_uri);
  g_autoptr(CwcInboxSearch) two=cwc_inbox_find_events(client,message,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(two->events->len,==,2); g_assert_cmpuint(two->errors->len,==,0);
  g_autofree gchar *queries=NULL; g_assert_true(g_file_get_contents(g_getenv("CWC_TEST_INBOX_SEARCH_LOG"),&queries,NULL,NULL)); g_assert_null(strstr(queries,"\"user\": \"readonly\""));
  g_autofree gchar *wrong_url=cwc_test_inbox_collection(registry,origin,"inbox-wrong"); g_autoptr(ESource) wrong=cwc_test_inbox_source(registry,"Different organizer",wrong_url,g_getenv("CWC_TEST_DAV_USER")); g_autoptr(ECalClient) wrong_client=cwc_calendar_connect(wrong,NULL,&error); g_assert_no_error(error); g_autoptr(ICalComponent) unrelated=cwc_test_inbox_calendar("Different meeting","outsider@example.test"); put(wrong_client,unrelated);
  g_autoptr(CwcInboxSearch) mismatch=cwc_inbox_find_events(client,message,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(mismatch->events->len,==,2); g_assert_nonnull(strstr(mismatch->errors->str,"Different organizer"));
  xmlURIPtr uri=xmlParseURI(other_url); g_autofree gchar *setting=g_strdup_printf("{\"lookup_denied\":\"%s\"}",uri->path); xmlFreeURI(uri); fault(setting);
  g_autoptr(CwcInboxSearch) partial=cwc_inbox_find_events(client,message,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(partial->events->len,==,1); g_assert_nonnull(strstr(partial->errors->str,"Other calendar")); fault("{}");
  xmlURIPtr partial_uri=xmlParseURI(other_url); g_autofree gchar *partial_setting=g_strdup_printf("{\"lookup_partial\":\"%s\"}",partial_uri->path); xmlFreeURI(partial_uri); fault(partial_setting);
  g_autoptr(CwcInboxSearch) multistatus=cwc_inbox_find_events(client,message,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(multistatus->events->len,==,1); g_assert_nonnull(strstr(multistatus->errors->str,"Other calendar")); fault("{}");
  const gchar *layouts[]={"grouped","split","duplicate"};
  for(guint i=0;i<G_N_ELEMENTS(layouts);i++) {
    g_autofree gchar *layout=g_strdup_printf("{\"lookup_layout\":\"%s\"}",layouts[i]); fault(layout); g_autoptr(CwcInboxSearch) parsed=cwc_inbox_find_events(client,message,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(parsed->events->len,==,i<2 ? 2:0); if(i<2) g_assert_null(strstr(parsed->errors->str,"Other calendar")); else g_assert_nonnull(strstr(parsed->errors->str,"Other calendar")); fault("{}");
  }
  g_autoptr(GCancellable) cancel=g_cancellable_new(); g_cancellable_cancel(cancel); g_autoptr(CwcInboxSearch) cancelled=cwc_inbox_find_events(client,message,cancel,&error); g_assert_null(cancelled); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED); g_clear_error(&error);
  g_autoptr(ESource) local=cwc_calendar_create_local(registry,"Local",NULL,&error); g_assert_no_error(error); g_autoptr(ECalClient) local_client=cwc_calendar_connect(local,NULL,&error); g_assert_no_error(error);
  g_autoptr(CwcInboxMessage) local_message=cwc_inbox_message_new(e_source_get_uid(local),message->inbox,message->href,message->etag,message->text); g_autoptr(CwcInboxSearch) unsupported=cwc_inbox_find_events(local_client,local_message,NULL,&error); g_assert_null(unsupported); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED);
}
