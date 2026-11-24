/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "inbox-search-fixture.h"
#include "backends/dav-collections.h"
#include <libxml/uri.h>
gchar *cwc_test_inbox_collection(ESourceRegistry *registry,ESource *source,const gchar *name) {
  g_autoptr(GError) error=NULL; g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,NULL,&error); g_assert_no_error(error);
  g_autofree gchar *relative=g_strdup_printf("../%s/",name); xmlChar *full=xmlBuildURI(BAD_CAST relative,BAD_CAST g_getenv("CWC_TEST_DAV_URL")); gchar *url=g_strdup((const gchar *)full); xmlFree(full);
  g_assert_true(e_webdav_session_mkcalendar_sync(session,url,name,"","#3584e4",E_WEBDAV_RESOURCE_SUPPORTS_EVENTS,NULL,&error)); g_assert_no_error(error); return url;
}
ESource *cwc_test_inbox_source(ESourceRegistry *registry,const gchar *name,const gchar *url,const gchar *user) {
  g_autoptr(GError) error=NULL; ESource *source=cwc_calendar_create_dav(registry,name,url,user,g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error); g_assert_no_error(error); return source;
}
ICalComponent *cwc_test_inbox_calendar(const gchar *title,const gchar *organizer) {
  g_autofree gchar *text=g_strdup_printf("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Clock with CalDAV tests//EN\r\nBEGIN:VTIMEZONE\r\nTZID:Test/Inbox\r\nBEGIN:STANDARD\r\nDTSTART:19700101T000000\r\nTZOFFSETFROM:+0230\r\nTZOFFSETTO:+0230\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\nBEGIN:VEVENT\r\nUID:inbox-event\r\nDTSTAMP:20260301T000000Z\r\nDTSTART;TZID=Test/Inbox:20260302T090000\r\nDTEND;TZID=Test/Inbox:20260302T100000\r\nRRULE:FREQ=DAILY;COUNT=2\r\nSUMMARY:%s\r\nORGANIZER:mailto:%s\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:owner@example.test\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n",title,organizer); return i_cal_component_new_from_string(text);
}
