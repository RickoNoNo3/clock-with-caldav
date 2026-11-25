/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/dav-sync.h"
#include <string.h>
#define COLLECTION "https://example.test/cal/"
static gchar *response(const gchar *items,const gchar *token) {
  return g_strdup_printf("<D:multistatus xmlns:D='DAV:'>%s<D:sync-token>%s</D:sync-token></D:multistatus>",items,token);
}
static void valid(void) {
  const gchar *members="<D:response><D:href>/cal/a.ics</D:href><D:propstat><D:prop><D:getetag>&quot;a&quot;</D:getetag></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>"
    "<D:response><D:href>https://EXAMPLE.test:443/cal/b.ics</D:href><D:status>HTTP/1.1 404 Not Found</D:status></D:response>";
  g_autofree gchar *xml=response(members,"urn:sync:1");g_autoptr(GError) error=NULL;
  g_autoptr(CwcDavDelta) d=cwc_dav_delta_parse(COLLECTION,xml,strlen(xml),&error);g_assert_no_error(error);g_assert_nonnull(d);
  g_assert_cmpstr(d->token,==,"urn:sync:1");g_assert_cmpuint(g_hash_table_size(d->changes),==,2);
  g_assert_cmpstr(g_hash_table_lookup(d->changes,COLLECTION "a.ics"),==,"\"a\"");
  g_assert_true(g_hash_table_contains(d->changes,COLLECTION "b.ics"));g_assert_null(g_hash_table_lookup(d->changes,COLLECTION "b.ics"));g_assert_false(d->truncated);
  g_autofree gchar *opaque=response("","CiABCD_opaque-sync-token==");
  g_autoptr(CwcDavDelta) other=cwc_dav_delta_parse(COLLECTION,opaque,strlen(opaque),&error);
  g_assert_no_error(error);g_assert_nonnull(other);g_assert_cmpstr(other->token,==,"CiABCD_opaque-sync-token==");
}
static void truncated(void) {
  for(guint i=0;i<2;i++) {
    g_autofree gchar *items=g_strdup_printf("<D:response><D:href>/cal/</D:href><D:status>HTTP/1.1 507 Insufficient Storage</D:status>%s</D:response>",i ? "<D:error><D:number-of-matches-within-limits/></D:error>":"");
    g_autofree gchar *xml=response(items,"urn:sync:2");g_autoptr(GError) error=NULL;g_autoptr(CwcDavDelta) d=cwc_dav_delta_parse(COLLECTION,xml,strlen(xml),&error);g_assert_no_error(error);g_assert_nonnull(d);g_assert_true(d->truncated);
  }
}
static void reject(const gchar *xml) {
  g_autoptr(GError) error=NULL;g_autoptr(CwcDavDelta) d=cwc_dav_delta_parse(COLLECTION,xml,strlen(xml),&error);g_assert_null(d);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA);
}
static void invalid(void) {
  const gchar *urls[]={"https://evil.test/cal/a.ics","/other/a.ics","/cal/a/b.ics","/cal/a%2Fb.ics","/cal/a.ics#fragment","https://user@example.test/cal/a.ics","/cal/a.ics?query"};
  for(guint i=0;i<G_N_ELEMENTS(urls);i++) {
    g_autofree gchar *items=g_strdup_printf("<D:response><D:href>%s</D:href><D:status>HTTP/1.1 404 Not Found</D:status></D:response>",urls[i]);g_autofree gchar *xml=response(items,"urn:sync:1");reject(xml);
  }
  const gchar *items[]={"<D:response><D:href>/cal/</D:href><D:status>HTTP/1.1 404 Not Found</D:status></D:response>",
    "<D:response><D:href>/cal/a.ics</D:href><D:status>HTTP/1.1 403 Forbidden</D:status></D:response>",
    "<D:response><D:href>/cal/a.ics</D:href><D:propstat><D:prop><D:getetag>unquoted</D:getetag></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>",
    "<D:response><D:href>/cal/a.ics</D:href><D:status>HTTP/1.1 404 Not Found</D:status></D:response><D:response><D:href>/cal/a.ics</D:href><D:status>HTTP/1.1 404 Not Found</D:status></D:response>"};
  for(guint i=0;i<G_N_ELEMENTS(items);i++) {g_autofree gchar *xml=response(items[i],"urn:sync:1");reject(xml);}
  const gchar *tokens[]={"","urn:has space","<D:child/>","urn:sync:1</D:sync-token><D:sync-token>urn:sync:2"};
  for(guint i=0;i<G_N_ELEMENTS(tokens);i++) {g_autofree gchar *xml=response("",tokens[i]);reject(xml);}
  reject("<!DOCTYPE x [<!ENTITY secret SYSTEM 'file:///etc/passwd'>]><D:multistatus xmlns:D='DAV:'><D:sync-token>urn:sync:1</D:sync-token></D:multistatus>");
  reject("<wrong/>");reject("<");
}
typedef struct {GSocketListener *listener;GCancellable *cancel;GThread *thread;gchar *url;guint scenario;gint requests;} Fixture;
static gpointer serve(gpointer data) {
  Fixture *f=data;
  while(!g_cancellable_is_cancelled(f->cancel)) {
    g_autoptr(GError) error=NULL;g_autoptr(GSocketConnection) connection=g_socket_listener_accept(f->listener,NULL,f->cancel,&error);
    if(!connection && g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) break;
    g_assert_no_error(error);g_assert_nonnull(connection);g_socket_set_timeout(g_socket_connection_get_socket(connection),10);
    g_autoptr(GDataInputStream) input=g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
    g_autofree gchar *line=g_data_input_stream_read_line(input,NULL,NULL,&error);g_assert_no_error(error);g_assert_cmpstr(line,==,"REPORT /cal/ HTTP/1.1\r");
    guint64 length=0;gboolean depth=FALSE;
    for(;;) {g_autofree gchar *h=g_data_input_stream_read_line(input,NULL,NULL,&error);g_assert_no_error(error);g_assert_nonnull(h);if(!*h || !strcmp(h,"\r")) break;if(!g_ascii_strncasecmp(h,"Content-Length:",15)) length=g_ascii_strtoull(h+15,NULL,10);if(!g_ascii_strcasecmp(h,"Depth: 0\r")) depth=TRUE;}
    g_assert_true(depth);g_assert_cmpuint(length,<,65536);g_autofree gchar *body=g_malloc0(length+1);gsize got;
    g_assert_true(g_input_stream_read_all(G_INPUT_STREAM(input),body,length,&got,NULL,&error));g_assert_no_error(error);g_assert_cmpuint(got,==,length);
    xmlDoc *doc=xmlReadMemory(body,length,"request.xml",NULL,XML_PARSE_NONET);g_assert_nonnull(doc);xmlNode *root=xmlDocGetRootElement(doc);g_assert_true(e_xml_is_element_name(root,E_WEBDAV_NS_DAV,"sync-collection"));
    g_autofree gchar *token=NULL;gboolean level=FALSE;
    for(xmlNode *n=root->children;n;n=n->next) {if(e_xml_is_element_name(n,E_WEBDAV_NS_DAV,"sync-token")) {xmlChar *v=xmlNodeGetContent(n);token=g_strdup((gchar *)v);xmlFree(v);}if(e_xml_is_element_name(n,E_WEBDAV_NS_DAV,"sync-level")) {xmlChar *v=xmlNodeGetContent(n);level=!xmlStrcmp(v,BAD_CAST "1");xmlFree(v);}}
    xmlFreeDoc(doc);g_assert_nonnull(token);g_assert_true(level);guint index=g_atomic_int_add(&f->requests,1);
    guint code=207;const gchar *headers="";g_autofree gchar *document=NULL;
    if(f->scenario==1 && !index) {g_assert_cmpstr(token,==,"urn:sync:old");code=403;document=g_strdup("<D:error xmlns:D='DAV:'><D:valid-sync-token/></D:error>");}
    else if(f->scenario==2) {code=403;document=g_strdup("<D:error xmlns:D='DAV:'><D:need-privileges/></D:error>");}
    else if(f->scenario==3) {code=302;headers="Location: /redirect-target/\r\n";document=g_strdup("");}
    else if(f->scenario==4) {g_assert_cmpstr(token,==,"urn:sync:old");document=response("<D:response><D:href>/cal/</D:href><D:status>HTTP/1.1 507 Insufficient Storage</D:status></D:response>","urn:sync:old");}
    else if(f->scenario==5) {code=501;document=g_strdup("");}
    else if(f->scenario==1) {g_assert_cmpuint(index,==,1);g_assert_cmpstr(token,==,"");document=response("<D:response><D:href>/cal/gone.ics</D:href><D:status>HTTP/1.1 404 Not Found</D:status></D:response>","urn:sync:reset");}
    else if(!index) {g_assert_cmpstr(token,==,"urn:sync:old");document=response("<D:response><D:href>/cal/a.ics</D:href><D:propstat><D:prop><D:getetag>&quot;first&quot;</D:getetag></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response><D:response><D:href>/cal/</D:href><D:status>HTTP/1.1 507 Insufficient Storage</D:status></D:response>","urn:sync:page");}
    else {g_assert_cmpuint(index,==,1);g_assert_cmpstr(token,==,"urn:sync:page");document=response("<D:response><D:href>/cal/a.ics</D:href><D:status>HTTP/1.1 404 Not Found</D:status></D:response><D:response><D:href>/cal/b.ics</D:href><D:propstat><D:prop><D:getetag>&quot;final&quot;</D:getetag></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>","urn:sync:final");}
    g_autofree gchar *reply=g_strdup_printf("HTTP/1.1 %u Test\r\nContent-Type: application/xml\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n%s",code,headers,strlen(document),document);gsize sent;
    g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)),reply,strlen(reply),&sent,NULL,&error));g_assert_no_error(error);
  }
  return NULL;
}
static void network(void) {
  for(guint scenario=0;scenario<7;scenario++) {
    Fixture f={0};f.scenario=scenario;f.listener=g_socket_listener_new();f.cancel=g_cancellable_new();g_autoptr(GError) error=NULL;
    g_autoptr(GInetAddress) loopback=g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);g_autoptr(GSocketAddress) address=g_inet_socket_address_new(loopback,0),effective=NULL;
    g_assert_true(g_socket_listener_add_address(f.listener,address,G_SOCKET_TYPE_STREAM,G_SOCKET_PROTOCOL_TCP,NULL,&effective,&error));g_assert_no_error(error);
    f.url=g_strdup_printf("http://127.0.0.1:%u/cal/",g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(effective)));f.thread=g_thread_new("sync-report",serve,&f);
    g_autoptr(ESource) source=cwc_dav_source("Sync fixture",f.url,"test",&error);g_assert_no_error(error);g_autoptr(EWebDAVSession) session=e_webdav_session_new(source);
    g_autoptr(GProxyResolver) direct=G_PROXY_RESOLVER(g_simple_proxy_resolver_new(NULL,NULL));g_object_set(session,"proxy-resolver",direct,NULL);
    g_autoptr(GCancellable) cancel=g_cancellable_new();if(scenario==6) g_cancellable_cancel(cancel);
    g_autoptr(CwcDavDelta) d=cwc_dav_delta_fetch(session,f.url,"urn:sync:old",cancel,&error);
    g_cancellable_cancel(f.cancel);g_thread_join(f.thread);g_object_unref(f.listener);g_object_unref(f.cancel);
    if(!scenario) {g_assert_no_error(error);g_assert_nonnull(d);g_assert_cmpuint(d->pages,==,2);g_assert_false(d->reset);g_assert_cmpstr(d->token,==,"urn:sync:final");g_assert_cmpuint(g_hash_table_size(d->changes),==,2);g_autofree gchar *a=g_strconcat(f.url,"a.ics",NULL),*b=g_strconcat(f.url,"b.ics",NULL);g_assert_true(g_hash_table_contains(d->changes,a));g_assert_null(g_hash_table_lookup(d->changes,a));g_assert_cmpstr(g_hash_table_lookup(d->changes,b),==,"\"final\"");}
    else if(scenario==1) {g_assert_no_error(error);g_assert_nonnull(d);g_assert_true(d->reset);g_assert_cmpuint(g_hash_table_size(d->changes),==,0);g_assert_cmpstr(d->token,==,"urn:sync:reset");}
    else {g_assert_null(d);g_assert_nonnull(error);if(scenario==2) g_assert_error(error,E_SOUP_SESSION_ERROR,403);if(scenario==4) g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA);if(scenario==5) g_assert_error(error,E_SOUP_SESSION_ERROR,501);if(scenario==6) g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);}
    g_assert_cmpint(g_atomic_int_get(&f.requests),==,scenario==6 ? 0:scenario<2 ? 2:1);g_free(f.url);
  }
}
int main(int argc,char **argv) {g_test_init(&argc,&argv,NULL);g_test_add_func("/dav-delta/members",valid);g_test_add_func("/dav-delta/truncation",truncated);g_test_add_func("/dav-delta/invalid",invalid);g_test_add_func("/dav-delta/network",network);return g_test_run();}
