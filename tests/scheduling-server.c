/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "scheduling-server.h"
#include <string.h>
static const gint64 start=1772323200,end=1772409600;
static gchar *calendar_data(const gchar *uid,const gchar *email,guint scenario,guint index,gint64 range_start,gint64 range_end) {
  g_autoptr(ICalComponent) root=i_cal_component_new_vcalendar(),fb=i_cal_component_new_vfreebusy(); g_autoptr(ICalProperty) version=i_cal_property_new_version("2.0"),prodid=i_cal_property_new_prodid("-//Scheduling Test//EN"); i_cal_component_add_property(root,version); i_cal_component_add_property(root,prodid); i_cal_component_set_method(root,scenario==24 && !index ? I_CAL_METHOD_REQUEST:I_CAL_METHOD_REPLY); g_autoptr(ICalProperty) organizer=i_cal_property_new_organizer(scenario==25 && !index ? "mailto:wrong@example.test":scenario==8 ? "mailto:alias@example.test":"mailto:owner@example.test"); i_cal_component_add_property(fb,organizer); i_cal_component_set_uid(fb,scenario==4 && !index ? "different-request":uid);
  g_autoptr(ICalTime) from=i_cal_time_new_from_timet_with_zone(range_start,FALSE,i_cal_timezone_get_utc_timezone()),to=i_cal_time_new_from_timet_with_zone(scenario==14 && !index ? range_start+7200:range_end,FALSE,i_cal_timezone_get_utc_timezone()); i_cal_component_set_dtstart(fb,from); i_cal_component_set_dtend(fb,to); i_cal_component_set_dtstamp(fb,from); g_autofree gchar *uri=g_strconcat("mailto:",email,NULL); g_autoptr(ICalProperty) person=i_cal_property_new_attendee(uri); i_cal_component_add_property(fb,person);
  if(index!=1) { g_autoptr(ICalProperty) busy=i_cal_property_new_from_string(scenario==5 && !index ? "FREEBUSY:20260301T090000/PT1H":index ? "FREEBUSY;FBTYPE=BUSY-TENTATIVE:20260301T110000Z/PT1H":"FREEBUSY:20260301T090000Z/PT1H"); i_cal_component_add_property(fb,busy); }
  i_cal_component_add_component(root,fb); return cwc_component_serialize(root);
}
static gchar *reply_range(const gchar *request,guint scenario,gint64 range_start,gint64 range_end) {
  g_autoptr(ICalComponent) root=i_cal_component_new_from_string(request); g_assert_nonnull(root); g_assert_cmpint(i_cal_component_count_errors(root),==,0); g_assert_cmpint(i_cal_component_get_method(root),==,I_CAL_METHOD_REQUEST); g_assert_cmpint(i_cal_component_count_components(root,I_CAL_VEVENT_COMPONENT),==,0); g_assert_cmpint(i_cal_component_count_components(root,I_CAL_VFREEBUSY_COMPONENT),==,1);
  g_autoptr(ICalComponent) fb=i_cal_component_get_first_component(root,I_CAL_VFREEBUSY_COMPONENT); g_autoptr(ICalProperty) org=i_cal_component_get_first_property(fb,I_CAL_ORGANIZER_PROPERTY); g_assert_cmpstr(i_cal_property_get_organizer(org),==,scenario==8 ? "mailto:alias@example.test":"mailto:owner@example.test");
  g_autoptr(ICalTime) from=i_cal_component_get_dtstart(fb),to=i_cal_component_get_dtend(fb); g_assert_cmpint(i_cal_time_as_timet(from),==,range_start); g_assert_cmpint(i_cal_time_as_timet(to),==,range_end); g_assert_cmpint(i_cal_component_count_properties(fb,I_CAL_ATTENDEE_PROPERTY),==,3);
  const gchar *uid=i_cal_component_get_uid(fb); g_assert_nonnull(uid); g_assert_true(*uid!='\0'); g_autoptr(GPtrArray) users=g_ptr_array_new_with_free_func(g_free); ICalProperty *person=i_cal_component_get_first_property(fb,I_CAL_ATTENDEE_PROPERTY);
  while(person) { g_autofree gchar *email=cwc_free_busy_email(i_cal_property_get_attendee(person),NULL); g_assert_nonnull(email); g_ptr_array_add(users,g_steal_pointer(&email)); g_object_unref(person); person=i_cal_component_get_next_property(fb,I_CAL_ATTENDEE_PROPERTY); }
  if(scenario==11) return g_strdup("broken XML");
  GString *xml=g_string_new("<C:schedule-response xmlns:C=\"urn:ietf:params:xml:ns:caldav\" xmlns:D=\"DAV:\">");
  for(guint k=0;k<users->len;k++) {
    if(scenario==2 && k==2) continue;
    const gchar *email=scenario==12 && !k ? "unrequested@example.test":users->pdata[k]; g_autofree gchar *data=calendar_data(uid,email,scenario,k,range_start,range_end),*escaped=g_markup_escape_text(data,-1); const gchar *status=scenario==1 && k==2 ? "3.7;Invalid Calendar User":scenario==20 && !k ? "2..0;Invalid":"2.0;Success";
    g_string_append_printf(xml,"<C:response><C:recipient><D:href>mailto:%s</D:href></C:recipient><C:request-status>%s</C:request-status>",email,status);
    if(scenario!=13 || k) g_string_append_printf(xml,"<C:calendar-data>%s</C:calendar-data>",escaped);
    g_string_append(xml,"</C:response>");
    if(scenario==3 && !k) g_string_append_printf(xml,"<C:response><C:recipient><D:href>mailto:%s</D:href></C:recipient><C:request-status>2.0;Success</C:request-status><C:calendar-data>%s</C:calendar-data></C:response>",email,escaped);
  }
  g_string_append(xml,"</C:schedule-response>"); return g_string_free(xml,FALSE);
}
gchar *cwc_test_scheduling_reply(const gchar *request,guint scenario) {return reply_range(request,scenario,start,end);}
static gpointer live(gpointer data) {
  CwcTestScheduling *s=data;
  while(!g_cancellable_is_cancelled(s->cancel)) {
    g_autoptr(GError) error=NULL; g_autoptr(GSocketConnection) connection=g_socket_listener_accept(s->listener,NULL,s->cancel,&error); if(!connection && g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) break; g_assert_no_error(error); g_assert_nonnull(connection); g_socket_set_timeout(g_socket_connection_get_socket(connection),10);
    g_autoptr(GDataInputStream) input=g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection))); g_autofree gchar *request=g_data_input_stream_read_line(input,NULL,NULL,&error); g_assert_no_error(error); g_assert_nonnull(request); g_auto(GStrv) parts=g_strsplit(request," ",3); g_assert_nonnull(parts[1]); guint64 length=0;
    for(;;) { g_autofree gchar *line=g_data_input_stream_read_line(input,NULL,NULL,&error); g_assert_no_error(error); g_assert_nonnull(line); if(!*line || !g_strcmp0(line,"\r")) break; if(!g_ascii_strncasecmp(line,"Content-Length:",15)) length=g_ascii_strtoull(line+15,NULL,10); }
    g_assert_cmpuint(length,<,100000); g_autofree gchar *body=g_malloc0(length+1); gsize got; g_assert_true(g_input_stream_read_all(G_INPUT_STREAM(input),body,length,&got,NULL,&error)); g_assert_no_error(error); g_assert_cmpuint(got,==,length);
    guint status=200; g_autofree gchar *document=NULL; const gchar *headers="";
    if(!g_strcmp0(parts[0],"OPTIONS")) { headers="DAV: 1, calendar-access, calendar-auto-schedule\r\nAllow: OPTIONS, PROPFIND, REPORT, POST, GET, PUT, DELETE\r\n"; document=g_strdup(""); }
    else if(!g_strcmp0(parts[0],"PROPFIND")) {
      status=207;
      document=g_strdup_printf("<D:multistatus xmlns:D=\"DAV:\" xmlns:C=\"urn:ietf:params:xml:ns:caldav\" xmlns:CS=\"http://calendarserver.org/ns/\"><D:response><D:href>%s</D:href><D:propstat><D:prop><D:resourcetype><D:collection/>%s</D:resourcetype><D:displayname>Scheduling Fixture</D:displayname><D:current-user-principal><D:href>/principal/</D:href></D:current-user-principal><D:owner><D:href>/principal/</D:href></D:owner><C:calendar-user-address-set><D:href>mailto:owner@example.test</D:href>%s</C:calendar-user-address-set><C:schedule-inbox-URL><D:href>/inbox/</D:href></C:schedule-inbox-URL><C:schedule-outbox-URL><D:href>/principal/outbox/</D:href></C:schedule-outbox-URL><C:supported-calendar-component-set><C:comp name=\"VEVENT\"/></C:supported-calendar-component-set><D:supported-report-set><D:supported-report><D:report><C:calendar-query/></D:report></D:supported-report></D:supported-report-set><D:current-user-privilege-set><D:privilege><D:all/></D:privilege></D:current-user-privilege-set><CS:getctag>fixture-1</CS:getctag></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>",parts[1],!strcmp(parts[1],"/calendar/") ? "<C:calendar/>":"<D:principal/>",s->scenario==8 ? "<D:href>mailto:alias@example.test</D:href>":"");
    } else if(!g_strcmp0(parts[0],"REPORT")) { status=207; document=g_strdup("<D:multistatus xmlns:D=\"DAV:\"/>"); }
    else if(!g_strcmp0(parts[0],"POST")) { g_assert_cmpstr(parts[1],==,"/principal/outbox/"); document=reply_range(body,s->scenario,s->start,s->end); g_atomic_int_inc(&s->posts);
      if(s->scenario==27) { GPollFD pollfd; g_assert_true(g_cancellable_make_pollfd(s->cancel,&pollfd)); g_poll(&pollfd,1,-1); g_cancellable_release_fd(s->cancel); break; } }
    else { status=404; document=g_strdup(""); }
    g_autofree gchar *response=g_strdup_printf("HTTP/1.1 %u Test\r\nContent-Type: application/xml\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n%s",status,headers,strlen(document),document); gsize sent; g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)),response,strlen(response),&sent,NULL,&error)); g_assert_no_error(error);
  }
  return NULL;
}
CwcTestScheduling *cwc_test_scheduling_start_range(guint scenario,gint64 range_start,gint64 range_end) {
  CwcTestScheduling *s=g_new0(CwcTestScheduling,1); s->listener=g_socket_listener_new(); s->cancel=g_cancellable_new(); s->scenario=scenario;s->start=range_start;s->end=range_end; g_autoptr(GError) error=NULL; g_autoptr(GInetAddress) loopback=g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4); g_autoptr(GSocketAddress) address=g_inet_socket_address_new(loopback,0),effective=NULL; g_assert_true(g_socket_listener_add_address(s->listener,address,G_SOCKET_TYPE_STREAM,G_SOCKET_PROTOCOL_TCP,NULL,&effective,&error)); g_assert_no_error(error); s->url=g_strdup_printf("http://127.0.0.1:%u/calendar/",g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(effective))); s->thread=g_thread_new("live-scheduling",live,s); return s;
}
void cwc_test_scheduling_stop(CwcTestScheduling *s) { if(!s) return; g_cancellable_cancel(s->cancel); g_thread_join(s->thread); g_object_unref(s->listener); g_object_unref(s->cancel); g_free(s->url); g_free(s); }

CwcTestScheduling *cwc_test_scheduling_start(guint scenario) {return cwc_test_scheduling_start_range(scenario,start,end);}
