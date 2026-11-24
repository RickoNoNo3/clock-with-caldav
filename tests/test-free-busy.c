/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/free-busy.h"
#include "backends/edit.h"
#include <string.h>
static const gint64 start=1772323200,end=1772409600;
static CwcFreeBusy *parse(const gchar *properties,GError **error) {
  g_autofree gchar *text=g_strdup_printf("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Availability Test//EN\r\nBEGIN:VFREEBUSY\r\nUID:availability-test\r\nDTSTAMP:20260101T000000Z\r\n%sEND:VFREEBUSY\r\nEND:VCALENDAR\r\n",properties); return cwc_free_busy_parse(text,"person@example.test",start,end,error);
}
static void periods(void) {
  g_autoptr(GError) error=NULL; g_autoptr(CwcFreeBusy) result=parse("DTSTART:20260301T000000Z\r\nDTEND:20260302T000000Z\r\nFREEBUSY:20260301T090000Z/20260301T100000Z,20260301T110000Z/PT1H\r\nFREEBUSY;FBTYPE=BUSY-TENTATIVE:20260301T140000Z/PT30M\r\nFREEBUSY;FBTYPE=BUSY-UNAVAILABLE:20260301T150000Z/PT1H\r\nFREEBUSY;FBTYPE=FREE:20260301T160000Z/PT1H\r\nFREEBUSY;FBTYPE=X-CUSTOM:20260301T180000Z/PT1H\r\n",&error); g_assert_no_error(error); g_assert_nonnull(result); g_assert_true(result->complete); g_assert_cmpuint(result->periods->len,==,6);
  g_assert_cmpint(g_array_index(result->periods,CwcBusyPeriod,0).start,==,start+9*3600); g_assert_cmpint(g_array_index(result->periods,CwcBusyPeriod,1).end,==,start+12*3600); g_assert_cmpint(g_array_index(result->periods,CwcBusyPeriod,2).kind,==,CWC_BUSY_TENTATIVE); g_assert_cmpint(g_array_index(result->periods,CwcBusyPeriod,5).kind,==,CWC_BUSY_OTHER);
  g_autoptr(GPtrArray) all=g_ptr_array_new(); g_ptr_array_add(all,result); g_autoptr(GArray) common=cwc_free_busy_common(all,&error); g_assert_no_error(error); g_assert_cmpuint(common->len,==,6); g_assert_cmpint(g_array_index(common,CwcBusyPeriod,5).start,==,start+19*3600);
}
static void coverage(void) {
  g_autoptr(GError) error=NULL; g_autoptr(CwcFreeBusy) unknown=parse("",&error); g_assert_no_error(error); g_assert_false(unknown->complete); g_autoptr(GPtrArray) all=g_ptr_array_new(); g_ptr_array_add(all,unknown); g_autoptr(GArray) gaps=cwc_free_busy_common(all,&error); g_assert_null(gaps); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_PARTIAL_INPUT); g_clear_error(&error);
  g_autoptr(CwcFreeBusy) partial=parse("DTSTART:20260301T000000Z\r\nDTEND:20260301T120000Z\r\n",&error); g_assert_no_error(error); g_assert_false(partial->complete);
  g_autoptr(ICalComponent) rest=i_cal_component_new_from_string("BEGIN:VFREEBUSY\r\nDTSTART:20260301T120000Z\r\nDTEND:20260302T000000Z\r\nEND:VFREEBUSY\r\n"); g_assert_true(cwc_free_busy_add(partial,rest,&error)); g_assert_no_error(error); g_assert_true(partial->complete);
  g_ptr_array_set_size(all,0); g_ptr_array_add(all,partial); gaps=cwc_free_busy_common(all,&error); g_assert_no_error(error); g_assert_cmpuint(gaps->len,==,1); g_assert_cmpint(g_array_index(gaps,CwcBusyPeriod,0).end,==,end);
  g_autoptr(CwcFreeBusy) overlap=parse("DTSTART:20260301T000000Z\r\nDTEND:20260302T000000Z\r\nFREEBUSY:20260228T230000Z/PT3H,20260301T010000Z/PT3H,20260301T230000Z/PT3H\r\n",&error); g_assert_no_error(error); g_ptr_array_add(all,overlap); g_clear_pointer(&gaps,g_array_unref); gaps=cwc_free_busy_common(all,&error); g_assert_no_error(error); g_assert_cmpuint(gaps->len,==,1); g_assert_cmpint(g_array_index(gaps,CwcBusyPeriod,0).start,==,start+4*3600); g_assert_cmpint(g_array_index(gaps,CwcBusyPeriod,0).end,==,end-3600);
}
static void invalid(void) {
  const gchar *bad[]={"DTSTART:20260301T000000\r\nDTEND:20260302T000000\r\n","DTSTART:20260301T000000Z\r\n","DTSTART:20260302T000000Z\r\nDTEND:20260301T000000Z\r\n","FREEBUSY:20260301T100000Z/20260301T090000Z\r\n","FREEBUSY:20260301T090000Z/-PT1H\r\n","FREEBUSY:20260301T090000/PT1H\r\n","RRULE:FREQ=DAILY\r\n","DTSTART;VALUE=DATE:20260301\r\nDTEND;VALUE=DATE:20260302\r\n"};
  for(guint k=0;k<G_N_ELEMENTS(bad);k++) { g_autoptr(GError) error=NULL; g_autoptr(CwcFreeBusy) result=parse(bad[k],&error); if(result) g_test_message("Accepted invalid case %u",k); g_assert_null(result); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA); }
  g_autoptr(GError) error=NULL; g_autoptr(CwcFreeBusy) result=parse("DTSTART:20260301T000000Z\r\nDTEND:20260302T000000Z\r\n",&error); g_assert_no_error(error); g_autoptr(ICalComponent) badcomp=i_cal_component_new_from_string("BEGIN:VFREEBUSY\r\nFREEBUSY:20260301T090000Z/PT1H\r\nFREEBUSY:20260301T100000/PT1H\r\nEND:VFREEBUSY\r\n"); g_assert_false(cwc_free_busy_add(result,badcomp,&error)); g_assert_cmpuint(result->periods->len,==,0); g_assert_true(result->complete);
}
static void address(void) {
  g_autoptr(GError) error=NULL; g_autofree gchar *email=cwc_free_busy_email("name+tag@example.test",&error); g_assert_no_error(error); g_assert_cmpstr(email,==,"name+tag@example.test"); g_autofree gchar *escaped=cwc_free_busy_email("mailto:with%23tag@example.test",&error); g_assert_no_error(error); g_assert_cmpstr(escaped,==,"with#tag@example.test");
  const gchar *bad[]={"", "broken", "https://example.test/user", "mailto:person@example.test?subject=hello", "mailto:person%0A@example.test", "mailto:person%20@example.test", "mailto:person%FF@example.test"}; for(guint k=0;k<G_N_ELEMENTS(bad);k++) { g_autofree gchar *no=cwc_free_busy_email(bad[k],&error); g_assert_null(no); g_assert_nonnull(error); g_clear_error(&error); }
}
static void backend(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); const gchar *url=g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source=url ? cwc_calendar_create_dav(registry,"Availability",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error):cwc_calendar_create_local(registry,"Availability",NULL,&error); g_assert_no_error(error); g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error);
  const gchar *ids[]={"normal","transparent","cancelled","tentative"};
  for(guint k=0;k<4;k++) {
    g_autoptr(GDateTime) from=g_date_time_new_from_unix_utc(start+(9+k)*3600),to=g_date_time_add_hours(from,1); g_autoptr(ICalComponent) event=cwc_event_build(ids[k],from,to,FALSE,&error); g_assert_no_error(error); i_cal_component_set_uid(event,ids[k]);
    if(k==1) { g_autoptr(ICalProperty) transparency=i_cal_property_new_transp(I_CAL_TRANSP_TRANSPARENT); i_cal_component_add_property(event,transparency); }
    if(k==2) i_cal_component_set_status(event,I_CAL_STATUS_CANCELLED);
    if(k==3) i_cal_component_set_status(event,I_CAL_STATUS_TENTATIVE);
    g_assert_true(cwc_calendar_save(client,event,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error);
  }
  g_autoptr(CwcFreeBusy) result=cwc_calendar_free_busy(client,start,end,NULL,&error); g_assert_no_error(error); g_assert_nonnull(result); g_assert_true(result->complete); guint blocked=0; for(guint k=0;k<result->periods->len;k++) if(g_array_index(result->periods,CwcBusyPeriod,k).kind!=CWC_BUSY_FREE) blocked++; g_assert_cmpuint(blocked,==,2);
  gboolean normal=FALSE,tentative=FALSE; for(guint k=0;k<result->periods->len;k++) { CwcBusyPeriod p=g_array_index(result->periods,CwcBusyPeriod,k); if(p.start==start+9*3600) normal=TRUE; if(p.start==start+12*3600) tentative=TRUE; } g_assert_true(normal); g_assert_true(tentative);
  g_autoptr(CwcFreeBusy) empty=cwc_calendar_free_busy(client,end,end+86400,NULL,&error); g_assert_no_error(error); g_assert_true(empty->complete); g_assert_cmpuint(empty->periods->len,==,0);
  g_autoptr(ICalComponent) recurring=i_cal_component_new_from_string("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Busy Recurrence//EN\r\nBEGIN:VEVENT\r\nUID:busy-recurrence\r\nDTSTAMP:20260101T000000Z\r\nDTSTART:20260301T160000Z\r\nDTEND:20260301T170000Z\r\nRRULE:FREQ=DAILY;COUNT=3\r\nSUMMARY:Recurring busy\r\nEND:VEVENT\r\nBEGIN:VEVENT\r\nUID:busy-recurrence\r\nDTSTAMP:20260101T000000Z\r\nRECURRENCE-ID:20260302T160000Z\r\nDTSTART:20260302T180000Z\r\nDTEND:20260302T190000Z\r\nSUMMARY:Moved busy\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n"); g_assert_true(cwc_calendar_family_write(client,"busy-recurrence",recurring,NULL,NULL,&error)); g_assert_no_error(error);
  g_autoptr(CwcFreeBusy) expanded=cwc_calendar_free_busy(client,start,end+2*86400,NULL,&error); g_assert_no_error(error); g_assert_true(expanded->complete); guint occurrences=0; gboolean moved=FALSE;
  for(guint k=0;k<expanded->periods->len;k++) { CwcBusyPeriod p=g_array_index(expanded->periods,CwcBusyPeriod,k); if(p.kind==CWC_BUSY_FREE) continue; occurrences++; if(p.start==end+18*3600) moved=TRUE; g_assert_cmpint(p.start,!=,end+16*3600); }
  g_assert_cmpuint(occurrences,==,5); g_assert_true(moved);
  g_autoptr(CwcFreeBusy) historical=cwc_calendar_free_busy(client,-157766400,-157680000,NULL,&error); g_assert_no_error(error); g_assert_true(historical->complete); g_assert_cmpuint(historical->periods->len,==,0);
  const gchar *users[]={"unknown@example.test","mailto:UNKNOWN@example.test",NULL}; g_autoptr(GPtrArray) unknown=cwc_participants_free_busy(client,users,start,end,NULL,&error);
  if(!unknown && !g_strcmp0(g_getenv("CWC_TEST_DAV_PROVIDER"),"nextcloud")) { g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED); g_test_message("Nextcloud does not advertise a scheduling address; participant free-busy is unavailable"); g_clear_error(&error); }
  else { g_assert_no_error(error); g_assert_cmpuint(unknown->len,==,1); g_assert_false(((CwcFreeBusy *)unknown->pdata[0])->complete); }
  g_autoptr(GCancellable) cancel=g_cancellable_new(); g_cancellable_cancel(cancel); g_autoptr(CwcFreeBusy) cancelled=cwc_calendar_free_busy(client,start,end,cancel,&error); g_assert_null(cancelled); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED); g_clear_error(&error);
  const gchar *bad[]={"invalid",NULL}; g_autoptr(GPtrArray) invalid=cwc_participants_free_busy(client,bad,start,end,NULL,&error); g_assert_null(invalid); g_assert_nonnull(error);
}
typedef struct { GSocketListener *listener; const gchar *first,*second; guint first_status,second_status,count; const gchar *third; } Server;
static gpointer serve(gpointer data) {
  Server *server=data;
  for(guint k=0;k<server->count;k++) {
    g_autoptr(GError) error=NULL; g_autoptr(GSocketConnection) connection=g_socket_listener_accept(server->listener,NULL,NULL,&error); g_assert_no_error(error); g_socket_set_timeout(g_socket_connection_get_socket(connection),10);
    g_autoptr(GDataInputStream) input=g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection))); g_autofree gchar *request=g_data_input_stream_read_line(input,NULL,NULL,&error); g_assert_no_error(error); g_assert_true(g_str_has_prefix(request,"REPORT ")); guint64 length=0; gboolean depth=FALSE;
    for(;;) { g_autofree gchar *line=g_data_input_stream_read_line(input,NULL,NULL,&error); g_assert_no_error(error); g_assert_nonnull(line); if(!*line || !g_strcmp0(line,"\r")) break; if(!g_ascii_strncasecmp(line,"Content-Length:",15)) length=g_ascii_strtoull(line+15,NULL,10); if(!g_ascii_strncasecmp(line,"Depth:",6) && g_ascii_strtoull(line+6,NULL,10)==1) depth=TRUE; }
    g_assert_true(depth); g_assert_cmpuint(length,<,10000); g_autofree gchar *body=g_malloc0(length+1); gsize read=0; g_assert_true(g_input_stream_read_all(G_INPUT_STREAM(input),body,length,&read,NULL,&error)); g_assert_no_error(error); g_assert_cmpuint(read,==,length);
    if(!k) { g_assert_nonnull(strstr(body,"free-busy-query")); g_assert_nonnull(strstr(body,"20260301T000000Z")); g_assert_nonnull(strstr(body,"20260302T000000Z")); } else { g_assert_nonnull(strstr(body,"calendar-query")); if(k==2) g_assert_nonnull(strstr(body,"VFREEBUSY")); }
    const gchar *document=k==2 ? server->third:k ? server->second:server->first; guint status=k ? server->second_status:server->first_status;
    g_autofree gchar *reply=g_strdup_printf("HTTP/1.1 %u Test\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",status,k ? "application/xml":"text/calendar",strlen(document),document); gsize written=0; g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)),reply,strlen(reply),&written,NULL,&error)); g_assert_no_error(error);
  }
  return NULL;
}
static void reports(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); g_autoptr(ESource) source=cwc_calendar_create_local(registry,"Report transport",NULL,&error); g_assert_no_error(error); g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error);
  g_autoptr(GDateTime) cached_from=g_date_time_new_from_unix_utc(start+3600),cached_to=g_date_time_add_hours(cached_from,1); g_autoptr(ICalComponent) cached=cwc_event_build("Cached event",cached_from,cached_to,FALSE,&error); g_assert_no_error(error); g_assert_true(cwc_calendar_save(client,cached,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error);
  ESource *transport=e_client_get_source(E_CLIENT(client)); e_source_backend_set_backend_name(e_source_get_extension(transport,E_SOURCE_EXTENSION_CALENDAR),"caldav"); ESourceWebdav *dav=e_source_get_extension(transport,E_SOURCE_EXTENSION_WEBDAV_BACKEND); e_source_authentication_set_method(e_source_get_extension(transport,E_SOURCE_EXTENSION_AUTHENTICATION),"none");
  const gchar *valid="BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Protocol Test//EN\r\nBEGIN:VFREEBUSY\r\nUID:protocol\r\nDTSTAMP:20260101T000000Z\r\nFREEBUSY;FBTYPE=BUSY:20260301T090000Z/PT1H\r\nEND:VFREEBUSY\r\nEND:VCALENDAR\r\n";
  const gchar *partial="BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Protocol Test//EN\r\nBEGIN:VFREEBUSY\r\nUID:protocol\r\nDTSTAMP:20260101T000000Z\r\nDTSTART:20260301T090000Z\r\nDTEND:20260301T100000Z\r\nEND:VFREEBUSY\r\nEND:VCALENDAR\r\n";
  const gchar *empty="<D:multistatus xmlns:D=\"DAV:\"/>";
  const gchar *stored="<D:multistatus xmlns:D=\"DAV:\" xmlns:C=\"urn:ietf:params:xml:ns:caldav\"><D:response><D:href>/stored.ics</D:href><D:propstat><D:prop><C:calendar-data>BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Stored Busy//EN\r\nBEGIN:VFREEBUSY\r\nUID:stored-busy\r\nDTSTAMP:20260101T000000Z\r\nFREEBUSY;FBTYPE=BUSY-UNAVAILABLE:20260301T130000Z/PT1H\r\nEND:VFREEBUSY\r\nEND:VCALENDAR\r\n</C:calendar-data></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>";
  const gchar *failed="<D:multistatus xmlns:D=\"DAV:\"><D:response><D:href>/missing.ics</D:href><D:status>HTTP/1.1 403 Forbidden</D:status></D:response></D:multistatus>";
  const gchar *zoned="<D:multistatus xmlns:D=\"DAV:\" xmlns:C=\"urn:ietf:params:xml:ns:caldav\"><D:response><D:href>/custom.ics</D:href><D:propstat><D:prop><C:calendar-data>BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Zoned Busy//EN\r\nBEGIN:VTIMEZONE\r\nTZID:Custom/Busy\r\nBEGIN:STANDARD\r\nDTSTART:19700101T000000\r\nTZOFFSETFROM:+0530\r\nTZOFFSETTO:+0530\r\nTZNAME:Custom\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\nBEGIN:VEVENT\r\nUID:custom-busy\r\nDTSTAMP:20260101T000000Z\r\nDTSTART;TZID=Custom/Busy:20260301T090000\r\nDTEND;TZID=Custom/Busy:20260301T100000\r\nSUMMARY:Current zoned event\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n</C:calendar-data></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>";
  for(guint k=0;k<6;k++) {
    g_autoptr(GSocketListener) listener=g_socket_listener_new(); g_autoptr(GInetAddress) loopback=g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4); g_autoptr(GSocketAddress) requested=g_inet_socket_address_new(loopback,0),effective=NULL; g_assert_true(g_socket_listener_add_address(listener,requested,G_SOCKET_TYPE_STREAM,G_SOCKET_PROTOCOL_TCP,NULL,&effective,&error)); g_assert_no_error(error); guint port=g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(effective)); g_autofree gchar *url=g_strdup_printf("http://127.0.0.1:%u/calendar/",port);
#if EDS_CHECK_VERSION(3,46,0)
    g_autoptr(GUri) uri=g_uri_parse(url,G_URI_FLAGS_NONE,&error); g_assert_no_error(error); e_source_webdav_set_uri(dav,uri);
#else
    SoupURI *uri=soup_uri_new(url); e_source_webdav_set_uri(dav,uri); soup_uri_free(uri);
#endif
    Server server={listener,k==0 ? valid:k==1 ? partial:"broken",k==3 ? failed:k==5 ? zoned:empty,k==4 ? 403:200,207,k==2 || k==5 ? 3:k==3 ? 2:1,k==5 ? empty:stored}; GThread *thread=g_thread_new("busy-report",serve,&server);
    g_autoptr(CwcFreeBusy) result=cwc_calendar_free_busy(client,start,end,NULL,&error); g_thread_join(thread);
    if(k==3 || k==4) { g_assert_null(result); g_assert_nonnull(error); g_clear_error(&error); }
    else { g_assert_no_error(error); g_assert_nonnull(result); g_assert_cmpint(result->complete,==,k!=1); if(!k) { g_assert_cmpuint(result->periods->len,==,1); g_assert_null(result->message); } if(k==2) { g_assert_cmpuint(result->periods->len,==,1); CwcBusyPeriod p=g_array_index(result->periods,CwcBusyPeriod,0); g_assert_cmpint(p.start,==,start+13*3600); g_assert_cmpint(p.kind,==,CWC_BUSY_UNAVAILABLE); g_assert_nonnull(result->message); } if(k==5) { g_assert_cmpuint(result->periods->len,==,1); CwcBusyPeriod p=g_array_index(result->periods,CwcBusyPeriod,0); g_assert_cmpint(p.start,==,start+3*3600+1800); g_assert_cmpint(p.end,==,start+4*3600+1800); } }
  }
}
static void native_participant(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  g_autoptr(ESource) identity=e_source_new(NULL,NULL,&error),account=e_source_new(NULL,NULL,&error); g_assert_no_error(error); e_source_set_display_name(identity,"Availability Identity"); ESourceMailIdentity *mail=e_source_get_extension(identity,E_SOURCE_EXTENSION_MAIL_IDENTITY); e_source_mail_identity_set_address(mail,"owner@example.test");
  ESourceMailAccount *settings=e_source_get_extension(account,E_SOURCE_EXTENSION_MAIL_ACCOUNT); e_source_mail_account_set_identity_uid(settings,e_source_get_uid(identity)); e_source_backend_set_backend_name(E_SOURCE_BACKEND(settings),"none"); e_source_set_display_name(account,"Availability Mail"); g_assert_true(e_source_registry_commit_source_sync(registry,identity,NULL,&error)); g_assert_no_error(error); g_assert_true(e_source_registry_commit_source_sync(registry,account,NULL,&error)); g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_local(registry,"Availability Owner",NULL,&error); g_assert_no_error(error); g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error); g_autoptr(GDateTime) from=g_date_time_new_from_unix_utc(start+3600),to=g_date_time_add_hours(from,1); g_autoptr(ICalComponent) event=cwc_event_build("Owner busy",from,to,FALSE,&error); g_assert_no_error(error); g_assert_true(cwc_calendar_save(client,event,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error);
  const gchar *users[]={"owner@example.test","unknown@example.test",NULL}; g_autoptr(GPtrArray) results=cwc_participants_free_busy(client,users,start,end,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(results->len,==,2); CwcFreeBusy *owner=results->pdata[0],*unknown=results->pdata[1]; g_assert_true(owner->complete); g_assert_cmpuint(owner->periods->len,==,1); g_assert_false(unknown->complete); g_autoptr(GArray) common=cwc_free_busy_common(results,&error); g_assert_null(common); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_PARTIAL_INPUT);
}
int main(int argc,char **argv) { g_test_init(&argc,&argv,NULL); g_test_add_func("/free-busy/periods",periods); g_test_add_func("/free-busy/coverage-and-common",coverage); g_test_add_func("/free-busy/invalid-and-atomic",invalid); g_test_add_func("/free-busy/address",address); g_test_add_func("/free-busy/backend",backend); g_test_add_func("/free-busy/report-transport",reports); g_test_add_func("/free-busy/native-participant",native_participant); return g_test_run(); }
