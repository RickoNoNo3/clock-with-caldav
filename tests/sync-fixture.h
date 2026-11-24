/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/dav-sync-source.h"
#include <gio/gunixsocketaddress.h>
static void pump(void) {while(g_main_context_iteration(NULL,FALSE));}
static void control(const gchar *command) {
  g_autoptr(GError) error=NULL;g_autoptr(GSocketClient) socket=g_socket_client_new();g_socket_client_set_timeout(socket,15);
  g_autoptr(GSocketAddress) address=g_unix_socket_address_new(g_getenv("CWC_TEST_DAV_CONTROL"));
  g_autoptr(GSocketConnection) connection=g_socket_client_connect(socket,G_SOCKET_CONNECTABLE(address),NULL,&error);g_assert_no_error(error);
  g_autofree gchar *request=g_strconcat(command,"\n",NULL);gsize written;
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)),request,strlen(request),&written,NULL,&error));g_assert_no_error(error);
  g_autoptr(GDataInputStream) input=g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));g_autofree gchar *response=g_data_input_stream_read_line(input,NULL,NULL,&error);g_assert_no_error(error);g_assert_cmpstr(response,==,"OK");
}
static gchar *http(const gchar *method,const gchar *url,const gchar *body,const gchar *match,guint expected) {
  g_autoptr(SoupSession) session=soup_session_new();g_autoptr(SoupMessage) message=soup_message_new(method,url);
  g_autofree gchar *pair=g_strdup_printf("%s:%s",g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"));g_autofree gchar *encoded=g_base64_encode((const guchar *)pair,strlen(pair));g_autofree gchar *auth=g_strconcat("Basic ",encoded,NULL);
#if EDS_CHECK_VERSION(3,46,0)
  SoupMessageHeaders *headers=soup_message_get_request_headers(message);soup_message_headers_append(headers,"Authorization",auth);if(match) soup_message_headers_append(headers,"If-Match",match);
  if(body) {g_autoptr(GBytes) data=g_bytes_new_static(body,strlen(body));soup_message_set_request_body_from_bytes(message,"text/calendar",data);}
  g_autoptr(GError) error=NULL;g_autoptr(GBytes) response=soup_session_send_and_read(session,message,NULL,&error);g_assert_no_error(error);guint status=soup_message_get_status(message);g_test_message("HTTP %s: %u",method,status);g_assert_true(status==expected || (expected==204 && status==200));
  return g_strdup(soup_message_headers_get_one(soup_message_get_response_headers(message),"ETag"));
#else
  soup_message_headers_append(message->request_headers,"Authorization",auth);if(match) soup_message_headers_append(message->request_headers,"If-Match",match);
  if(body) soup_message_set_request(message,"text/calendar",SOUP_MEMORY_COPY,body,strlen(body));
  guint status=soup_session_send_message(session,message);g_test_message("HTTP %s: %u",method,status);g_assert_true(status==expected || (expected==204 && status==200));
  return g_strdup(soup_message_headers_get_one(message->response_headers,"ETag"));
#endif
}
typedef struct {ESourceRegistry *registry;ESource *source;GCancellable *cancel;CwcDavSyncResult *result;GError *error;gint done;} SyncWork;
static gpointer source_worker(gpointer data) {SyncWork *w=data;w->result=cwc_dav_sync_source(w->registry,w->source,w->cancel,&w->error);g_atomic_int_set(&w->done,1);return NULL;}
static CwcDavSyncResult *source_sync(ESourceRegistry *registry,ESource *source) {
  SyncWork w={.registry=registry,.source=source};GThread *thread=g_thread_new("source-sync",source_worker,&w);
  while(!g_atomic_int_get(&w.done)) {pump();g_usleep(1000);}g_thread_join(thread);g_assert_no_error(w.error);g_assert_nonnull(w.result);return w.result;
}
