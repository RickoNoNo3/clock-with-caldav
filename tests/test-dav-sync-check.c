/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/dav-sync-state.h"
#include <string.h>
#define COLLECTION "https://example.test/cal/"
static gchar *calendar(const gchar *components) {return g_strdup_printf("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//CWC//Test//EN\r\n%sEND:VCALENDAR\r\n",components);}
static const gchar *family="BEGIN:VEVENT\r\nUID:family\r\nDTSTART:20260301T090000Z\r\nDTEND:20260301T100000Z\r\nRRULE:FREQ=DAILY;COUNT=3\r\nEND:VEVENT\r\nBEGIN:VEVENT\r\nUID:family\r\nRECURRENCE-ID:20260302T090000Z\r\nDTSTART:20260302T110000Z\r\nDTEND:20260302T120000Z\r\nEND:VEVENT\r\n";
static CwcDavDelta *inventory(void) {
  CwcDavDelta *d=g_new0(CwcDavDelta,1);d->reset=TRUE;d->token=g_strdup("urn:sync:1");d->changes=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);d->identities=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,(GDestroyNotify)cwc_dav_identity_free);
  g_autofree gchar *wire=calendar(family);g_autoptr(GError) error=NULL;CwcDavIdentity *i=cwc_dav_identity_parse(wire,strlen(wire),&error);g_assert_no_error(error);g_assert_nonnull(i);g_hash_table_insert(d->changes,g_strdup(COLLECTION "a.ics"),g_strdup("\"version\""));g_hash_table_insert(d->identities,g_strdup(COLLECTION "a.ics"),i);return d;
}
static void identities(void) {
  g_autoptr(CwcDavDelta) d=inventory();CwcDavIdentity *i=g_hash_table_lookup(d->identities,COLLECTION "a.ics");g_assert_cmpstr(i->uid,==,"family");g_assert_cmpint(i->kind,==,I_CAL_VEVENT_COMPONENT);g_assert_cmpuint(g_hash_table_size(i->instances),==,2);g_assert_true(g_hash_table_contains(i->instances,""));g_assert_true(g_hash_table_contains(i->instances,"20260302T090000Z"));
  const gchar *bad[]={"BEGIN:VEVENT\r\nUID:a\r\nEND:VEVENT\r\nBEGIN:VEVENT\r\nUID:b\r\nEND:VEVENT\r\n","BEGIN:VEVENT\r\nUID:a\r\nEND:VEVENT\r\nBEGIN:VTODO\r\nUID:a\r\nEND:VTODO\r\n","BEGIN:VEVENT\r\nUID:a\r\nEND:VEVENT\r\nBEGIN:VEVENT\r\nUID:a\r\nEND:VEVENT\r\n","BEGIN:VEVENT\r\nDTSTART:20260301T090000Z\r\nEND:VEVENT\r\n"};
  for(guint n=0;n<G_N_ELEMENTS(bad);n++) {g_autofree gchar *text=calendar(bad[n]);g_autoptr(GError) error=NULL;g_autoptr(CwcDavIdentity) rejected=cwc_dav_identity_parse(text,strlen(text),&error);g_assert_null(rejected);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA);}
}
static void empty_text_fields(void) {
  const gchar *data="BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:empty-text\r\nDTSTART:20261125T090000Z\r\nDTEND:20261125T100000Z\r\nDESCRIPTION:\r\nLOCATION:\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
  g_autoptr(GError) error=NULL;
  g_autoptr(CwcDavIdentity) parsed=cwc_dav_identity_parse(data,strlen(data),&error);
  g_assert_no_error(error);g_assert_nonnull(parsed);g_assert_cmpstr(parsed->uid,==,"empty-text");
  g_autoptr(ICalComponent) valid=cwc_component_parse(data);g_assert_cmpint(i_cal_component_count_errors(valid),==,0);
  g_autoptr(ICalComponent) invalid=cwc_component_parse("BEGIN:VEVENT\r\nUID:bad-date\r\nDTSTART:not-a-date\r\nEND:VEVENT\r\n");
  g_assert_nonnull(invalid);g_assert_cmpint(i_cal_component_count_errors(invalid),>,0);
}
static void cache_match(void) {
  g_autoptr(CwcDavDelta) d=inventory();g_autofree gchar *wire=calendar(family);g_autoptr(ICalComponent) root=i_cal_component_new_from_string(wire);GSList *objects=NULL;
  for(ICalComponent *c=i_cal_component_get_first_component(root,I_CAL_VEVENT_COMPONENT);c;c=i_cal_component_get_next_component(root,I_CAL_VEVENT_COMPONENT)) {e_cal_util_component_set_x_property(c,"X-EVOLUTION-CALDAV-ETAG","version");objects=g_slist_append(objects,c);}
  gboolean match=FALSE;g_autoptr(GError) error=NULL;g_assert_true(cwc_dav_sync_objects_match(d,I_CAL_VEVENT_COMPONENT,objects,&match,&error));g_assert_no_error(error);g_assert_true(match);
  g_assert_true(cwc_dav_sync_objects_match(d,I_CAL_VEVENT_COMPONENT,objects->next,&match,&error));g_assert_no_error(error);g_assert_false(match);
  e_cal_util_component_set_x_property(objects->data,"X-EVOLUTION-CALDAV-ETAG","stale");g_assert_true(cwc_dav_sync_objects_match(d,I_CAL_VEVENT_COMPONENT,objects,&match,&error));g_assert_no_error(error);g_assert_false(match);
  e_cal_util_component_set_x_property(objects->data,"X-EVOLUTION-CALDAV-ETAG","version");i_cal_component_set_uid(objects->data,"wrong-uid");g_assert_true(cwc_dav_sync_objects_match(d,I_CAL_VEVENT_COMPONENT,objects,&match,&error));g_assert_no_error(error);g_assert_false(match);i_cal_component_set_uid(objects->data,"family");
  GSList *extra=g_slist_append(g_slist_copy(objects),objects->data);g_assert_true(cwc_dav_sync_objects_match(d,I_CAL_VEVENT_COMPONENT,extra,&match,&error));g_assert_no_error(error);g_assert_false(match);g_slist_free(extra);
  g_assert_true(cwc_dav_sync_objects_match(d,I_CAL_VTODO_COMPONENT,NULL,&match,&error));g_assert_no_error(error);g_assert_true(match);g_slist_free_full(objects,g_object_unref);
}
static void retention(void) {
  g_autoptr(CwcDavDelta) previous=inventory(),delta=g_new0(CwcDavDelta,1);delta->token=g_strdup("urn:sync:2");delta->changes=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);
  g_autoptr(GError) error=NULL;g_autoptr(CwcDavDelta) unchanged=cwc_dav_delta_apply(previous,delta,&error);g_assert_no_error(error);g_assert_cmpuint(g_hash_table_size(unchanged->identities),==,1);g_assert_true(g_hash_table_lookup(previous->identities,COLLECTION "a.ics")!=g_hash_table_lookup(unchanged->identities,COLLECTION "a.ics"));
  g_hash_table_insert(delta->changes,g_strdup(COLLECTION "a.ics"),g_strdup("\"changed\""));g_autoptr(CwcDavDelta) changed=cwc_dav_delta_apply(previous,delta,&error);g_assert_no_error(error);g_assert_cmpuint(g_hash_table_size(changed->identities),==,0);
  g_hash_table_replace(delta->changes,g_strdup(COLLECTION "a.ics"),NULL);g_autoptr(CwcDavDelta) deleted=cwc_dav_delta_apply(previous,delta,&error);g_assert_no_error(error);g_assert_cmpuint(g_hash_table_size(deleted->changes),==,0);g_assert_cmpuint(g_hash_table_size(deleted->identities),==,0);
  g_autofree gchar *source=g_uuid_string_random(),*binding=g_compute_checksum_for_string(G_CHECKSUM_SHA256,"identity-test",-1);g_autoptr(CwcDavSyncState) state=cwc_dav_sync_state_open(source,binding,COLLECTION,NULL,&error);g_assert_no_error(error);g_assert_nonnull(state);g_assert_true(cwc_dav_sync_state_commit(state,previous,NULL,&error));g_assert_no_error(error);g_clear_pointer(&state,cwc_dav_sync_state_free);
  state=cwc_dav_sync_state_open(source,binding,COLLECTION,NULL,&error);g_assert_no_error(error);g_assert_nonnull(state);CwcDavIdentity *i=g_hash_table_lookup(cwc_dav_sync_state_snapshot(state)->identities,COLLECTION "a.ics");g_assert_nonnull(i);g_assert_cmpstr(i->uid,==,"family");g_assert_cmpuint(g_hash_table_size(i->instances),==,2);g_clear_pointer(&state,cwc_dav_sync_state_free);
  /* Version 1 records retain their cursor and acquire identities on demand. */
  g_autofree gchar *key=g_compute_checksum_for_string(G_CHECKSUM_SHA256,source,-1),*name=g_strconcat(binding,".ini",NULL),*path=g_build_filename(g_get_user_cache_dir(),"clock-with-caldav","dav-sync-v1",key,name,NULL);
  g_autoptr(GKeyFile) envelope=g_key_file_new(),file=g_key_file_new();g_assert_true(g_key_file_load_from_file(envelope,path,G_KEY_FILE_NONE,&error));g_assert_no_error(error);g_autofree gchar *payload=g_key_file_get_string(envelope,"Sync","payload",NULL);g_assert_true(g_key_file_load_from_data(file,payload,-1,G_KEY_FILE_NONE,&error));g_assert_no_error(error);g_key_file_set_integer(file,"Inventory","version",1);g_key_file_remove_key(file,"Resource 0","uid",NULL);g_key_file_remove_key(file,"Resource 0","kind",NULL);g_key_file_remove_key(file,"Resource 0","instances",NULL);g_free(payload);payload=g_key_file_to_data(file,NULL,NULL);g_autofree gchar *sum=g_compute_checksum_for_string(G_CHECKSUM_SHA256,payload,-1);g_key_file_set_string(envelope,"Sync","payload",payload);g_key_file_set_string(envelope,"Sync","sha256",sum);g_assert_true(g_key_file_save_to_file(envelope,path,&error));g_assert_no_error(error);
  state=cwc_dav_sync_state_open(source,binding,COLLECTION,NULL,&error);g_assert_no_error(error);g_assert_nonnull(state);g_assert_false(cwc_dav_sync_state_recovered(state));g_assert_cmpstr(cwc_dav_sync_state_snapshot(state)->token,==,"urn:sync:1");g_assert_null(cwc_dav_sync_state_snapshot(state)->identities);
}
typedef struct {GSocketListener *listener;GCancellable *cancel;GThread *thread;gchar *url;guint scenario;gint requests,resources;} Server;
static gpointer serve(gpointer data) {
  Server *s=data;
  while(!g_cancellable_is_cancelled(s->cancel)) {
    g_autoptr(GError) error=NULL;g_autoptr(GSocketConnection) conn=g_socket_listener_accept(s->listener,NULL,s->cancel,&error);if(!conn && g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) break;g_assert_no_error(error);g_assert_nonnull(conn);g_socket_set_timeout(g_socket_connection_get_socket(conn),10);
    g_autoptr(GDataInputStream) input=g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(conn)));g_autofree gchar *line=g_data_input_stream_read_line(input,NULL,NULL,&error);g_assert_no_error(error);g_assert_cmpstr(line,==,"REPORT /cal/ HTTP/1.1\r");guint64 length=0;
    for(;;) {g_autofree gchar *h=g_data_input_stream_read_line(input,NULL,NULL,&error);g_assert_no_error(error);g_assert_nonnull(h);if(!*h || !strcmp(h,"\r")) break;if(!g_ascii_strncasecmp(h,"Content-Length:",15)) length=g_ascii_strtoull(h+15,NULL,10);}
    g_assert_cmpuint(length,<,65536);g_autofree gchar *body=g_malloc0(length+1);gsize got;g_assert_true(g_input_stream_read_all(G_INPUT_STREAM(input),body,length,&got,NULL,&error));g_assert_no_error(error);g_assert_cmpuint(got,==,length);
    xmlDoc *doc=xmlReadMemory(body,length,"request.xml",NULL,XML_PARSE_NONET);g_assert_nonnull(doc);xmlNode *root=xmlDocGetRootElement(doc);g_assert_true(e_xml_is_element_name(root,E_WEBDAV_NS_CALDAV,"calendar-multiget"));GString *reply=g_string_new("<D:multistatus xmlns:D='DAV:' xmlns:C='urn:ietf:params:xml:ns:caldav'>");guint members=0;
    for(xmlNode *n=root->children;n;n=n->next) {
      if(!e_xml_is_element_name(n,E_WEBDAV_NS_DAV,"href")) continue;
      xmlChar *url=xmlNodeGetContent(n);g_assert_true(g_str_has_prefix((gchar *)url,s->url));const gchar *name=strrchr((gchar *)url,'/')+1;g_autofree gchar *component=g_strdup_printf("BEGIN:VEVENT\r\nUID:%s\r\nDTSTART:20260301T090000Z\r\nEND:VEVENT\r\n",name),*wire=calendar(component),*escaped=g_markup_escape_text(s->scenario==6 ? "invalid ICS":wire,-1);
      if(s->scenario!=3) {g_string_append_printf(reply,"<D:response><D:href>%s</D:href><D:propstat><D:prop><D:getetag>&quot;%s&quot;</D:getetag></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat>%s",s->scenario==5 ? "/cal/unrequested.ics":(gchar *)url,s->scenario==1 ? "stale":"a",s->scenario==2 ? "":"<D:propstat><D:prop><C:calendar-data>");if(s->scenario!=2) {g_string_append(reply,escaped);g_string_append(reply,"</C:calendar-data></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat>");}g_string_append(reply,"</D:response>");if(s->scenario==4) g_string_append_printf(reply,"<D:response><D:href>%s</D:href></D:response>",(gchar *)url);}
      xmlFree(url);members++;
    }
    g_assert_cmpuint(members,<=,64);g_assert_cmpuint(members,>,0);xmlFreeDoc(doc);g_string_append(reply,"</D:multistatus>");g_atomic_int_inc(&s->requests);g_atomic_int_add(&s->resources,members);
    g_autofree gchar *message=g_strdup_printf("HTTP/1.1 207 Multi-Status\r\nContent-Type: application/xml\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",reply->len,reply->str);g_string_free(reply,TRUE);gsize sent;g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)),message,strlen(message),&sent,NULL,&error));g_assert_no_error(error);
  }
  return NULL;
}
static void network(void) {
  for(guint scenario=0;scenario<7;scenario++) {
    Server s={.scenario=scenario};s.listener=g_socket_listener_new();s.cancel=g_cancellable_new();g_autoptr(GError) error=NULL;g_autoptr(GInetAddress) ip=g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);g_autoptr(GSocketAddress) address=g_inet_socket_address_new(ip,0),effective=NULL;g_assert_true(g_socket_listener_add_address(s.listener,address,G_SOCKET_TYPE_STREAM,G_SOCKET_PROTOCOL_TCP,NULL,&effective,&error));g_assert_no_error(error);s.url=g_strdup_printf("http://127.0.0.1:%u/cal/",g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(effective)));s.thread=g_thread_new("multiget-fixture",serve,&s);
    g_autoptr(ESource) source=cwc_dav_source("multiget",s.url,"test",&error);g_assert_no_error(error);g_autoptr(EWebDAVSession) session=e_webdav_session_new(source);g_autoptr(GProxyResolver) direct=G_PROXY_RESOLVER(g_simple_proxy_resolver_new(NULL,NULL));g_object_set(session,"proxy-resolver",direct,NULL);
    g_autoptr(CwcDavDelta) d=g_new0(CwcDavDelta,1);d->token=g_strdup("urn:sync:1");d->changes=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);for(guint i=0;i<(scenario ? 1:67);i++) {g_autofree gchar *url=g_strdup_printf("%sa%u.ics",s.url,i);g_hash_table_insert(d->changes,g_strdup(url),g_strdup("\"a\""));}
    gboolean ok=cwc_dav_sync_identify(session,s.url,d,NULL,&error);
    if(!scenario) {g_assert_true(ok);g_assert_no_error(error);g_assert_cmpint(g_atomic_int_get(&s.requests),==,2);g_assert_cmpuint(g_hash_table_size(d->identities),==,67);g_assert_true(cwc_dav_sync_identify(session,s.url,d,NULL,&error));g_assert_no_error(error);g_assert_cmpint(g_atomic_int_get(&s.requests),==,2);g_autoptr(CwcDavDelta) delta=g_new0(CwcDavDelta,1);delta->token=g_strdup("urn:sync:2");delta->changes=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);g_autofree gchar *url=g_strconcat(s.url,"a0.ics",NULL);g_hash_table_insert(delta->changes,g_strdup(url),g_strdup("\"changed\""));g_autoptr(CwcDavDelta) candidate=cwc_dav_delta_apply(d,delta,&error);g_assert_no_error(error);g_assert_cmpuint(g_hash_table_size(candidate->identities),==,66);g_hash_table_replace(candidate->changes,g_strdup(url),g_strdup("\"a\""));g_assert_true(cwc_dav_sync_identify(session,s.url,candidate,NULL,&error));g_assert_no_error(error);g_assert_cmpint(g_atomic_int_get(&s.requests),==,3);g_assert_cmpint(g_atomic_int_get(&s.resources),==,68);}
    else {g_assert_false(ok);gint expected=scenario==1 ? G_IO_ERROR_WRONG_ETAG:G_IO_ERROR_INVALID_DATA;g_assert_error(error,G_IO_ERROR,expected);}
    g_cancellable_cancel(s.cancel);g_thread_join(s.thread);g_object_unref(s.listener);g_object_unref(s.cancel);g_free(s.url);
  }
}
int main(int argc,char **argv) {g_test_init(&argc,&argv,NULL);g_test_add_func("/dav-sync-check/identities",identities);g_test_add_func("/dav-sync-check/empty-text-fields",empty_text_fields);g_test_add_func("/dav-sync-check/cache",cache_match);g_test_add_func("/dav-sync-check/retention-and-storage",retention);g_test_add_func("/dav-sync-check/network",network);return g_test_run();}
