/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/scheduling.h"
#include "backends/free-busy.h"
#include "scheduling-server.h"
#include <string.h>
static const gint64 start=1772323200,end=1772409600;
typedef struct { GSocketListener *listener; guint scenario,port,seen; } Server;
static gpointer serve(gpointer data) {
  Server *s=data; guint count=s->scenario==15 ? 1:s->scenario==18 || s->scenario==21 ? 2:(s->scenario==6 || s->scenario==7 || s->scenario==9 || s->scenario==17 || s->scenario==19 || s->scenario==23) ? 3:4;
  for(guint k=0;k<count;k++) {
    g_autoptr(GError) error=NULL; g_autoptr(GSocketConnection) connection=g_socket_listener_accept(s->listener,NULL,NULL,&error); g_assert_no_error(error); g_socket_set_timeout(g_socket_connection_get_socket(connection),10); g_autoptr(GDataInputStream) input=g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection))); g_autofree gchar *line=g_data_input_stream_read_line(input,NULL,NULL,&error); g_assert_no_error(error); g_assert_nonnull(line);
    g_assert_true(g_str_has_prefix(line,k==0 ? "OPTIONS /calendar/":k==1 ? "PROPFIND /calendar/":k==2 ? "PROPFIND /principal/":"POST /principal/outbox/")); guint64 length=0;
    for(;;) { g_autofree gchar *header=g_data_input_stream_read_line(input,NULL,NULL,&error); g_assert_no_error(error); g_assert_nonnull(header); if(!*header || !g_strcmp0(header,"\r")) break; if(!g_ascii_strncasecmp(header,"Content-Length:",15)) length=g_ascii_strtoull(header+15,NULL,10); }
    g_assert_cmpuint(length,<,100000); g_autofree gchar *body=g_malloc0(length+1); gsize got=0; g_assert_true(g_input_stream_read_all(G_INPUT_STREAM(input),body,length,&got,NULL,&error)); g_assert_no_error(error); g_assert_cmpuint(got,==,length);
    guint status=k==0 ? 200:k<3 ? 207:s->scenario==10 ? 403:200; g_autofree gchar *document=NULL,*extra=NULL;
    if(!k) { document=g_strdup(""); extra=g_strdup_printf("DAV: 1, calendar-access%s\r\nAllow: OPTIONS, PROPFIND, POST\r\n",s->scenario==15 ? "":s->scenario==16 ? ", calendar-schedule":", calendar-auto-schedule"); }
    else if(k==1) { g_assert_nonnull(strstr(body,"current-user-principal")); g_autofree gchar *principal=s->scenario==21 ? g_strdup("http://127.0.0.2/principal/"):g_strdup("../principal/"); document=g_strdup_printf("<D:multistatus xmlns:D=\"DAV:\"><D:response><D:href>/calendar/</D:href><D:propstat><D:prop><D:current-user-principal><D:href>%s</D:href></D:current-user-principal></D:prop><D:status>HTTP/1.1 %u Test</D:status></D:propstat></D:response></D:multistatus>",principal,s->scenario==18 ? 404:200); }
    else if(k==2) { g_assert_nonnull(strstr(body,"calendar-user-address-set")); g_assert_nonnull(strstr(body,"schedule-outbox-URL")); g_autofree gchar *outbox=s->scenario==9 ? g_strdup_printf("http://127.0.0.2:%u/outbox/",s->port):g_strdup("outbox/");
      g_autofree gchar *property=s->scenario==6 ? g_strdup(""):g_strdup_printf("<C:schedule-outbox-URL><D:href>%s</D:href></C:schedule-outbox-URL>",outbox);
      document=g_strdup_printf("<D:multistatus xmlns:D=\"DAV:\" xmlns:C=\"urn:ietf:params:xml:ns:caldav\"><D:response><D:href>/principal/</D:href><D:propstat><D:prop><C:calendar-user-address-set><D:href>%s</D:href>%s</C:calendar-user-address-set><C:schedule-inbox-URL><D:href>/inbox/</D:href></C:schedule-inbox-URL>%s%s</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>",s->scenario==19 ? "invalid address":"mailto:owner@example.test",s->scenario==7 || s->scenario==8 ? "<D:href>mailto:alias@example.test</D:href>":"",property,s->scenario==17 ? property:"");
    } else document=s->scenario==10 ? g_strdup("Denied"):cwc_test_scheduling_reply(body,s->scenario);
    g_autofree gchar *response=g_strdup_printf("HTTP/1.1 %u Test\r\nContent-Type: application/xml\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n%s",status,extra ?: "",strlen(document),document); gsize sent; g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)),response,strlen(response),&sent,NULL,&error)); g_assert_no_error(error); s->seen++;
  }
  return NULL;
}
static void protocol(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); g_autoptr(ESource) source=cwc_calendar_create_local(registry,"Scheduling fixture",NULL,&error); g_assert_no_error(error); g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error); ESource *transport=e_client_get_source(E_CLIENT(client)); e_source_backend_set_backend_name(e_source_get_extension(transport,E_SOURCE_EXTENSION_CALENDAR),"caldav"); ESourceWebdav *dav=e_source_get_extension(transport,E_SOURCE_EXTENSION_WEBDAV_BACKEND); e_source_authentication_set_method(e_source_get_extension(transport,E_SOURCE_EXTENSION_AUTHENTICATION),"none");
  const guint scenarios[]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,23,24,25};
  for(guint n=0;n<G_N_ELEMENTS(scenarios);n++) {
    guint scenario=scenarios[n]; g_test_message("Scheduling scenario %u",scenario); g_autoptr(GSocketListener) listener=g_socket_listener_new(); g_autoptr(GInetAddress) loopback=g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4); g_autoptr(GSocketAddress) address=g_inet_socket_address_new(loopback,0),effective=NULL; g_assert_true(g_socket_listener_add_address(listener,address,G_SOCKET_TYPE_STREAM,G_SOCKET_PROTOCOL_TCP,NULL,&effective,&error)); g_assert_no_error(error); guint port=g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(effective)); g_autofree gchar *url=g_strdup_printf("http://127.0.0.1:%u/calendar/",port);
#if EDS_CHECK_VERSION(3,46,0)
    g_autoptr(GUri) uri=g_uri_parse(url,G_URI_FLAGS_NONE,&error); g_assert_no_error(error); e_source_webdav_set_uri(dav,uri);
#else
    SoupURI *uri=soup_uri_new(url); e_source_webdav_set_uri(dav,uri); soup_uri_free(uri);
#endif
    Server server={listener,scenario,port,0}; GThread *thread=g_thread_new("scheduling-server",serve,&server); const gchar *users[]={"first@example.test","second@example.test","third@example.test","mailto:FIRST@example.test",NULL};
    g_autoptr(GPtrArray) results=cwc_participants_free_busy_as(client,scenario==8 ? "alias@example.test":scenario==23 ? "outsider@example.test":NULL,users,start,end,NULL,&error); g_thread_join(thread);
    if(scenario==3 || scenario==6 || scenario==7 || (scenario>=9 && scenario<=12) || (scenario>=17 && scenario<=19) || scenario==21 || scenario==23) { g_assert_null(results); g_assert_nonnull(error); g_clear_error(&error); continue; }
    g_assert_no_error(error); g_assert_nonnull(results); g_assert_cmpuint(results->len,==,3); CwcFreeBusy *first=results->pdata[0],*second=results->pdata[1],*third=results->pdata[2];
    if(scenario==0 || scenario==8 || scenario==16) { g_assert_true(first->complete); g_assert_true(second->complete); g_assert_true(third->complete); g_autoptr(GArray) common=cwc_free_busy_common(results,&error); g_assert_no_error(error); g_assert_cmpuint(common->len,==,3); }
    else { g_autoptr(GArray) common=cwc_free_busy_common(results,&error); g_assert_null(common); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_PARTIAL_INPUT); g_clear_error(&error); if(scenario==1 || scenario==2) { g_assert_false(third->complete); g_assert_cmpuint(third->periods->len,==,0); g_assert_nonnull(third->message); } else g_assert_false(first->complete); }
  }
  g_autoptr(GCancellable) cancel=g_cancellable_new(); g_cancellable_cancel(cancel); const gchar *users[]={"first@example.test",NULL}; g_autoptr(GPtrArray) cancelled=cwc_participants_free_busy(client,users,start,end,cancel,&error); g_assert_null(cancelled); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);
}
int main(int argc,char **argv) { g_test_init(&argc,&argv,NULL); g_test_add_func("/scheduling/discovery-and-recipient-results",protocol); return g_test_run(); }
