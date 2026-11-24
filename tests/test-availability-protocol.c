/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/availability.h"
#include "backends/dav-components.h"
#include <string.h>
typedef struct {GSocketListener *listener;guint scenario,seen;} Fixture;
static gpointer serve(gpointer data) {
  Fixture *f=data;guint requests=f->scenario==0 || f->scenario==3 || f->scenario==4 || f->scenario==11 ? 3:2;
  for(guint k=0;k<requests;k++) {
    g_autoptr(GError) error=NULL;g_autoptr(GSocketConnection) connection=g_socket_listener_accept(f->listener,NULL,NULL,&error);g_assert_no_error(error);
    g_socket_set_timeout(g_socket_connection_get_socket(connection),10);
    g_autoptr(GDataInputStream) input=g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
    g_autofree gchar *line=g_data_input_stream_read_line(input,NULL,NULL,&error);g_assert_no_error(error);g_assert_nonnull(line);
    g_assert_true(g_str_has_prefix(line,k==1 ? "PROPFIND /calendar/":"OPTIONS /calendar/"));guint64 length=0;
    for(;;) {g_autofree gchar *h=g_data_input_stream_read_line(input,NULL,NULL,&error);g_assert_no_error(error);g_assert_nonnull(h);if(!*h || !strcmp(h,"\r")) break;if(!g_ascii_strncasecmp(h,"Content-Length:",15)) length=g_ascii_strtoull(h+15,NULL,10);}
    g_assert_cmpuint(length,<,10000);g_autofree gchar *body=g_malloc0(length+1);gsize got=0;g_assert_true(g_input_stream_read_all(G_INPUT_STREAM(input),body,length,&got,NULL,&error));g_assert_no_error(error);
    const gchar *kind="<D:resourcetype><D:collection/><C:calendar/></D:resourcetype>",*components="<C:supported-calendar-component-set><C:comp name=\"VAVAILABILITY\"/></C:supported-calendar-component-set>",*rights="<D:current-user-privilege-set><D:privilege><D:bind/></D:privilege><D:privilege><D:unbind/></D:privilege></D:current-user-privilege-set>";
    g_autofree gchar *props=g_strdup_printf("%s%s%s%s",f->scenario==5 ? "":kind,f->scenario==4 ? "":components,f->scenario==3 || f->scenario==9 ? "":rights,f->scenario==1 ? components:"");
    const gchar *missing=f->scenario==3 ? "<D:current-user-privilege-set/>":f->scenario==4 ? "<C:supported-calendar-component-set/>":f->scenario==5 ? "<D:resourcetype/>":f->scenario==10 ? "<C:supported-calendar-component-set/>":"";
    g_autofree gchar *xml=g_strdup_printf("%s<D:multistatus xmlns:D=\"DAV:\" xmlns:C=\"urn:ietf:params:xml:ns:caldav\"><D:response><D:href>%s</D:href><D:propstat><D:prop>%s</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat><D:propstat><D:prop>%s</D:prop><D:status>HTTP/1.1 404 Not Found</D:status></D:propstat></D:response></D:multistatus>",f->scenario==6 ? "<!DOCTYPE multistatus [<!ENTITY x 'data'>]>":"",f->scenario==2 ? "/other/":f->scenario==11 ? "/calendar":"/calendar/",props,missing);
    guint status=k!=1 ? 200:f->scenario==7 ? 200:f->scenario==8 ? 307:207;
    g_autofree gchar *reply=g_strdup_printf("HTTP/1.1 %u Test\r\nContent-Type: application/xml\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n%s",status,k!=1 ? "DAV: 1, calendar-access\r\nAllow: OPTIONS, PROPFIND\r\n":f->scenario==8 ? "Location: /other/\r\n":"",k==1 ? strlen(xml):0,k==1 ? xml:"");
    gsize sent;g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)),reply,strlen(reply),&sent,NULL,&error));g_assert_no_error(error);f->seen++;
  }
  return NULL;
}
static void protocol(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  for(guint scenario=0;scenario<=11;scenario++) {
    g_test_message("Availability discovery response %u",scenario);
    g_autoptr(GSocketListener) listener=g_socket_listener_new();
    g_autoptr(GInetAddress) loopback=g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);
    g_autoptr(GSocketAddress) address=g_inet_socket_address_new(loopback,0),effective=NULL;
    g_assert_true(g_socket_listener_add_address(listener,address,G_SOCKET_TYPE_STREAM,G_SOCKET_PROTOCOL_TCP,NULL,&effective,&error));g_assert_no_error(error);
    guint port=g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(effective));
    g_autofree gchar *url=g_strdup_printf("http://127.0.0.1:%u/calendar/",port);
    g_autoptr(ESource) source=cwc_dav_source("Availability protocol fixture",url,NULL,&error);g_assert_no_error(error);e_source_authentication_set_method(e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION),"none");
    Fixture fixture={listener,scenario,0};GThread *thread=g_thread_new("availability-protocol",serve,&fixture);
    g_autoptr(CwcAvailabilityRemote) result=cwc_availability_remote_load(registry,source,NULL,NULL,&error);g_thread_join(thread);
    if(scenario==0 || scenario==3 || scenario==4 || scenario==11) {
      g_assert_no_error(error);g_assert_nonnull(result);g_assert_cmpint(result->resource_storage,==,scenario!=4);g_assert_cmpint(result->privileges_known,==,scenario!=3);g_assert_null(result->inbox);g_assert_false(result->present);g_assert_cmpuint(fixture.seen,==,3);
    } else {g_assert_null(result);g_assert_nonnull(error);g_clear_error(&error);g_assert_cmpuint(fixture.seen,==,2);}
  }
}
static gpointer components_serve(gpointer data) {
  Fixture *f=data;g_autoptr(GError) error=NULL;
  g_autoptr(GSocketConnection) connection=g_socket_listener_accept(f->listener,NULL,NULL,&error);g_assert_no_error(error);
  g_socket_set_timeout(g_socket_connection_get_socket(connection),10);
  g_autoptr(GDataInputStream) input=g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
  g_autofree gchar *line=g_data_input_stream_read_line(input,NULL,NULL,&error);g_assert_no_error(error);g_assert_true(g_str_has_prefix(line,"PROPFIND /calendar/"));guint64 length=0;
  for(;;) {g_autofree gchar *h=g_data_input_stream_read_line(input,NULL,NULL,&error);g_assert_no_error(error);g_assert_nonnull(h);if(!*h || !strcmp(h,"\r")) break;if(!g_ascii_strncasecmp(h,"Content-Length:",15)) length=g_ascii_strtoull(h+15,NULL,10);}
  g_assert_cmpuint(length,<,10000);g_autofree gchar *body=g_malloc0(length+1);gsize got=0;g_assert_true(g_input_stream_read_all(G_INPUT_STREAM(input),body,length,&got,NULL,&error));g_assert_no_error(error);
  const gchar *set="<C:supported-calendar-component-set><C:comp name='VAVAILABILITY'/><C:comp name='VEVENT'/></C:supported-calendar-component-set>";
  const gchar *missing=f->scenario==4 ? "<D:propstat><D:prop><C:supported-calendar-component-set/></D:prop><D:status>HTTP/1.1 404 Not Found</D:status></D:propstat>":"";
  g_autofree gchar *xml=g_strdup_printf("%s<D:multistatus xmlns:D='DAV:' xmlns:C='urn:ietf:params:xml:ns:caldav'><D:response><D:href>%s</D:href><D:propstat><D:prop><D:resourcetype><D:collection/><C:calendar/></D:resourcetype>%s%s</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat>%s</D:response>%s</D:multistatus>",f->scenario==3 ? "<!DOCTYPE multistatus [<!ENTITY x 'data'>]>":"",f->scenario==2 ? "/other/":"/calendar/",f->scenario==4 ? "":set,f->scenario==1 ? set:"",missing,f->scenario==5 ? "<D:response><D:href>/calendar/</D:href></D:response>":"");
  g_autofree gchar *reply=g_strdup_printf("HTTP/1.1 %u Test\r\nContent-Type: application/xml\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",f->scenario==6 ? 200:207,strlen(xml),xml);
  gsize sent;g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)),reply,strlen(reply),&sent,NULL,&error));g_assert_no_error(error);return NULL;
}
static void component_responses(void) {
  g_autoptr(GError) error=NULL;
  for(guint scenario=0;scenario<7;scenario++) {
    g_autoptr(GSocketListener) listener=g_socket_listener_new();
    g_autoptr(GInetAddress) loopback=g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);
    g_autoptr(GSocketAddress) address=g_inet_socket_address_new(loopback,0),effective=NULL;
    g_assert_true(g_socket_listener_add_address(listener,address,G_SOCKET_TYPE_STREAM,G_SOCKET_PROTOCOL_TCP,NULL,&effective,&error));g_assert_no_error(error);
    guint16 port=g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(effective));
    g_autofree gchar *url=g_strdup_printf("http://127.0.0.1:%u/calendar/",port);
    g_autoptr(ESource) source=cwc_dav_source("Components",url,NULL,&error);g_assert_no_error(error);g_autoptr(EWebDAVSession) session=e_webdav_session_new(source);
    Fixture fixture={listener,scenario,0};GThread *thread=g_thread_new("component-response",components_serve,&fixture);
    CwcDavComponents info;gboolean ok=cwc_dav_components_read(session,url,&info,NULL,&error);g_thread_join(thread);
    if(scenario==0 || scenario==4) {g_assert_true(ok);g_assert_no_error(error);g_assert_true(info.calendar);g_assert_cmpint(info.known,==,scenario==0);g_assert_cmpuint(info.supports,==,scenario==0 ? CWC_DAV_SUPPORTS_AVAILABILITY | E_WEBDAV_RESOURCE_SUPPORTS_EVENTS:0);}
    else {g_assert_false(ok);g_assert_nonnull(error);g_clear_error(&error);}
    g_assert_false(cwc_dav_components_read(session,"https://foreign.invalid/calendar/",&info,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED);g_clear_error(&error);
  }
}
void availability_protocol_register(void) {g_test_add_func("/availability-remote/protocol-responses",protocol);g_test_add_func("/availability-remote/component-responses",component_responses);}
