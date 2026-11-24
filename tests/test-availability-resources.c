/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/availability.h"
#include "calendar/revision.h"
#include "backends/dav-lock.h"
#include "backends/availability-pending.h"
#include "backends/availability-cache.h"
#include "backends/replay.h"
#include "service/synchronization.h"
#include <glib/gstdio.h>
#include <sys/stat.h>
#include <string.h>
typedef struct {gchar *text,*etag;} Entry;
static void entry_free(Entry *e) {g_free(e->text);g_free(e->etag);g_free(e);}
typedef enum {NORMAL,LOST_REPLY,ALTER_WRITE,READ_FAILURE,WEAK_TAG,REDIRECT_WRITE,DENY_DELETE,BAD_REPORT,OUTSIDE_REPORT,DUPLICATE_REPORT,DTD_REPORT,DROP_LOCK,FAIL_UNLOCK,ALTER_LOCK,EXPIRE_LOCK,EXPIRE_UNLOCK,PROP_READ_DENIED,REVOKE_AT_LOCK,UNAVAILABLE} Mode;
typedef struct {
  GSocketListener *listener;GCancellable *cancel;GThread *thread;
  GHashTable *entries;GMutex mutex;guint version,writes,reads;Mode mode;
  gchar *url,*replacement,*property,*lock_token,*lock_owner,*lock_path;
  gboolean scheduling,supports_lock,allow_lock,allow_properties,fail_read,unknown_rights;
  guint locks;
} Server;
static gchar *multistatus(const gchar *path,const gchar *props) {
  return g_strdup_printf("<D:multistatus xmlns:D='DAV:' xmlns:C='urn:ietf:params:xml:ns:caldav'><D:response><D:href>%s</D:href><D:propstat><D:prop>%s</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>",path,props);
}
static gchar *report(Server *s) {
  GString *xml=g_string_new(s->mode==DTD_REPORT ? "<!DOCTYPE multistatus [<!ENTITY x 'bad'>]>":"");g_string_append(xml,"<D:multistatus xmlns:D='DAV:' xmlns:C='urn:ietf:params:xml:ns:caldav'>");
  GHashTableIter iter;gpointer path,value;g_hash_table_iter_init(&iter,s->entries);
  while(g_hash_table_iter_next(&iter,&path,&value)) {
    Entry *e=value;g_autofree gchar *text=g_markup_escape_text(e->text,-1),*tag=g_markup_escape_text(e->etag,-1),*href=g_markup_escape_text(s->mode==OUTSIDE_REPORT ? "/other/resource.ics":path,-1);
    g_autofree gchar *row=g_strdup_printf("<D:response><D:href>%s</D:href><D:propstat><D:prop><D:getetag>%s</D:getetag>%s<C:calendar-data>%s</C:calendar-data></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>",href,tag,s->mode==BAD_REPORT ? "<D:getetag>&quot;duplicate&quot;</D:getetag>":"",text);
    g_string_append(xml,row);if(s->mode==DUPLICATE_REPORT) g_string_append(xml,row);
  }
  g_string_append(xml,"</D:multistatus>");return g_string_free(xml,FALSE);
}
static gchar *inbox_properties(Server *s,const gchar *path,const gchar *body,guint *status) {
  if(strstr(body,"lockdiscovery")) {
    g_autofree gchar *active=NULL;
    if(s->lock_token) {
      g_autofree gchar *token=g_strndup(s->lock_token+1,strlen(s->lock_token)-2);
      active=g_strdup_printf("<D:activelock><D:owner><D:href>%s</D:href></D:owner><D:locktoken><D:href>%s</D:href></D:locktoken></D:activelock>",s->lock_owner,token);
    }
    g_autofree gchar *props=g_strdup_printf("<D:lockdiscovery>%s</D:lockdiscovery>",active ?: "");return multistatus(path,props);
  }
  if(strstr(body,"current-user-principal")) return multistatus(path,"<D:current-user-principal><D:href>/principal/</D:href></D:current-user-principal>");
  if(!strcmp(path,"/principal/")) return multistatus(path,"<C:schedule-inbox-URL><D:href>/inbox/</D:href></C:schedule-inbox-URL><C:schedule-outbox-URL><D:href>/outbox/</D:href></C:schedule-outbox-URL><C:calendar-user-address-set><D:href>mailto:owner@example.test</D:href></C:calendar-user-address-set>");
  if(strcmp(path,"/inbox/")) return NULL;
  if(s->fail_read) {*status=503;return g_strdup("Unavailable");}
  g_autofree gchar *escaped=s->property ? g_markup_escape_text(s->property,-1):NULL;
  g_autoptr(GString) props=g_string_new("");
  if(!s->unknown_rights) g_string_append(props,"<D:current-user-privilege-set><D:privilege><D:read/></D:privilege>");
  if(!s->unknown_rights && s->allow_properties) g_string_append(props,"<D:privilege><D:write-properties/></D:privilege>");
  if(!s->unknown_rights && s->allow_lock) g_string_append(props,"<D:privilege><D:write-content/></D:privilege>");
  if(!s->unknown_rights) g_string_append(props,"</D:current-user-privilege-set>");
  g_string_append(props,"<D:supportedlock>");
  if(s->supports_lock) g_string_append(props,"<D:lockentry><D:lockscope><D:exclusive/></D:lockscope><D:locktype><D:write/></D:locktype></D:lockentry>");
  g_string_append(props,"</D:supportedlock>");
  gboolean known=s->property && s->mode!=PROP_READ_DENIED;
  if(known) g_string_append_printf(props,"<C:calendar-availability>%s</C:calendar-availability>",escaped);
  g_autofree gchar *xml=multistatus(path,props->str);
  if(known && !s->unknown_rights) return g_steal_pointer(&xml);
  g_autoptr(GString) result=g_string_new(xml);gchar *end=strstr(result->str,"</D:response>");g_autofree gchar *missing=g_strdup_printf("<D:propstat><D:prop>%s%s</D:prop><D:status>HTTP/1.1 %u Missing</D:status></D:propstat>",known ? "":"<C:calendar-availability/>",s->unknown_rights ? "<D:current-user-privilege-set/>":"",s->mode==PROP_READ_DENIED ? 403:404);g_string_insert(result,end-result->str,missing);return g_string_free(g_steal_pointer(&result),FALSE);
}
static gchar *xml_property(const gchar *text,const gchar *space,const gchar *name) {
  xmlDoc *doc=e_xml_parse_data(text,strlen(text));g_assert_nonnull(doc);xmlNode *root=xmlDocGetRootElement(doc),*value=NULL;
  for(xmlNode *n=root;n && !value;) {
    if(e_xml_is_element_name(n,space,name)) {value=n;break;}
    if(n->children) {n=n->children;continue;}
    while(n && !n->next) n=n->parent;
    if(n) n=n->next;
  }
  xmlChar *raw=value ? xmlNodeGetContent(value):NULL;gchar *result=raw ? g_strdup((const gchar *)raw):NULL;xmlFree(raw);xmlFreeDoc(doc);return result;
}
static gpointer serve_resources(gpointer data) {
  Server *s=data;
  for(;;) {
    g_autoptr(GError) error=NULL;g_autoptr(GSocketConnection) c=g_socket_listener_accept(s->listener,NULL,s->cancel,&error);
    if(!c) {g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);break;}
    g_socket_set_timeout(g_socket_connection_get_socket(c),10);
    g_autoptr(GDataInputStream) in=g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(c)));
    g_autofree gchar *line=g_data_input_stream_read_line(in,NULL,NULL,&error);if(!line) {g_clear_error(&error);continue;}g_assert_no_error(error);
    g_auto(GStrv) words=g_strsplit(line," ",3);g_assert_nonnull(words[1]);g_autoptr(GHashTable) headers=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);guint64 length=0;gboolean incomplete=FALSE;
    for(;;) {
      g_autofree gchar *h=g_data_input_stream_read_line(in,NULL,NULL,&error);if(!h) {incomplete=TRUE;break;}g_assert_no_error(error);if(!*h || !strcmp(h,"\r")) break;
      gchar *colon=strchr(h,':');g_assert_nonnull(colon);*colon=0;g_hash_table_replace(headers,g_ascii_strdown(h,-1),g_strdup(g_strstrip(colon+1)));
    }
    if(incomplete) {g_clear_error(&error);continue;}
    const gchar *cl=g_hash_table_lookup(headers,"content-length");if(cl) length=g_ascii_strtoull(cl,NULL,10);g_assert_cmpuint(length,<,1024*1024);
    g_autofree gchar *body=g_malloc0(length+1);gsize got;if(!g_input_stream_read_all(G_INPUT_STREAM(in),body,length,&got,NULL,&error) || got!=length) {g_clear_error(&error);continue;}g_assert_no_error(error);
    guint status=200;g_autofree gchar *reply=NULL,*extra=NULL;gboolean lost=FALSE;
    g_mutex_lock(&s->mutex);Entry *entry=g_hash_table_lookup(s->entries,words[1]);
    if(s->mode==UNAVAILABLE) {status=503;reply=g_strdup("Unavailable");}
    else if(!strcmp(words[0],"OPTIONS")) {reply=g_strdup("");extra=g_strdup_printf("DAV: 1, calendar-access%s\r\nAllow: OPTIONS, PROPFIND, REPORT, GET, PUT, DELETE, LOCK, UNLOCK, PROPPATCH\r\n",s->scheduling ? ", calendar-auto-schedule, calendar-availability":"");}
    else if(!strcmp(words[0],"PROPFIND")) {
      g_assert_cmpstr(g_hash_table_lookup(headers,"depth"),==,"0");status=207;
      if(s->scheduling) reply=inbox_properties(s,words[1],body,&status);
      if(!reply) reply=multistatus("/calendar/","<D:resourcetype><D:collection/><C:calendar/></D:resourcetype><C:supported-calendar-component-set><C:comp name='VAVAILABILITY'/></C:supported-calendar-component-set><D:current-user-privilege-set><D:privilege><D:all/></D:privilege></D:current-user-privilege-set>");
    } else if(!strcmp(words[0],"LOCK")) {
      if(s->lock_token) status=423;
      else if(!s->allow_lock) status=403;
      else {
        g_assert_nonnull(strstr(body,"exclusive"));s->lock_owner=xml_property(body,E_WEBDAV_NS_DAV,"href");g_assert_true(g_str_has_prefix(s->lock_owner,"urn:uuid:"));s->lock_token=g_strdup_printf("<opaquelocktoken:cwc-%u>",++s->locks);s->lock_path=g_strdup(words[1]);extra=g_strdup_printf("Lock-Token: %s\r\n",s->lock_token);
        if(s->mode==ALTER_LOCK) {g_free(s->property);s->property=g_strdup(s->replacement);}
        if(s->mode==REVOKE_AT_LOCK) s->allow_properties=FALSE;
        if(s->mode==DROP_LOCK) {lost=TRUE;s->mode=NORMAL;}
      }
      reply=g_strdup("");
    } else if(!strcmp(words[0],"UNLOCK")) {
      if(s->mode==FAIL_UNLOCK) status=503;
      else if(!s->lock_token || g_strcmp0(g_hash_table_lookup(headers,"lock-token"),s->lock_token)) status=409;
      else {
        g_clear_pointer(&s->lock_token,g_free);g_clear_pointer(&s->lock_owner,g_free);g_clear_pointer(&s->lock_path,g_free);status=s->mode==EXPIRE_UNLOCK ? 503:204;
      }
      reply=g_strdup("");
    } else if(!strcmp(words[0],"PROPPATCH")) {
      s->writes++;g_autofree gchar *condition=s->lock_token ? g_strdup_printf("(%s)",s->lock_token):NULL;
      if(!s->allow_properties) status=403;
      else if(s->lock_token && g_strcmp0(condition,g_hash_table_lookup(headers,"if"))) status=423;
      else if(s->mode==REDIRECT_WRITE) {status=307;extra=g_strdup("Location: /outside/\r\n");}
      else if(s->mode==EXPIRE_LOCK) {status=412;g_clear_pointer(&s->lock_token,g_free);g_clear_pointer(&s->lock_owner,g_free);g_clear_pointer(&s->lock_path,g_free);}
      else {
        g_autofree gchar *removal=xml_property(body,E_WEBDAV_NS_DAV,"remove");gboolean remove=removal!=NULL;g_autofree gchar *value=xml_property(body,E_WEBDAV_NS_CALDAV,"calendar-availability");g_free(s->property);s->property=remove ? NULL:g_strdup(s->mode==ALTER_WRITE ? s->replacement:value);status=204;
        if(s->mode==LOST_REPLY) {lost=TRUE;s->mode=NORMAL;}
        if(s->mode==READ_FAILURE) s->fail_read=TRUE;
        if(remove) {status=207;reply=g_strdup_printf("<D:multistatus xmlns:D='DAV:' xmlns:C='urn:ietf:params:xml:ns:caldav'><D:response><D:href>%s</D:href><D:propstat><D:prop><C:calendar-availability/></D:prop><D:status>HTTP/1.1 204 No Content</D:status></D:propstat></D:response></D:multistatus>",words[1]);}
      }
      if(!reply) reply=g_strdup("");
    } else if(!strcmp(words[0],"REPORT") && strstr(body,"sync-collection")) {
      g_assert_cmpstr(g_hash_table_lookup(headers,"depth"),==,"0");status=501;reply=g_strdup("");
    } else if(!strcmp(words[0],"REPORT")) {
      g_assert_cmpstr(g_hash_table_lookup(headers,"depth"),==,"1");g_assert_nonnull(strstr(body,"VAVAILABILITY"));status=207;reply=report(s);
    } else if(!strcmp(words[0],"GET")) {
      s->reads++;
      if(s->mode==READ_FAILURE) {status=503;reply=g_strdup("Unavailable");}
      else if(!entry) {status=404;reply=g_strdup("");}
      else {reply=g_strdup(entry->text);extra=g_strdup_printf("ETag: %s%s\r\n",s->mode==WEAK_TAG ? "W/":"",entry->etag);}
    } else if(!strcmp(words[0],"PUT") || !strcmp(words[0],"DELETE")) {
      s->writes++;const gchar *match=g_hash_table_lookup(headers,"if-match"),*none=g_hash_table_lookup(headers,"if-none-match");
      g_assert_true((match!=NULL)!=(none!=NULL));if(none) g_assert_cmpstr(none,==,"*");
      if(s->mode==REDIRECT_WRITE) {status=307;extra=g_strdup("Location: /calendar/redirected.ics\r\n");}
      else if(s->mode==DENY_DELETE && !strcmp(words[0],"DELETE")) status=403;
      else if((none && entry) || (match && (!entry || strcmp(match,entry->etag)))) status=412;
      else if(!strcmp(words[0],"DELETE")) {g_hash_table_remove(s->entries,words[1]);status=204;}
      else {
        status=entry ? 204:201;Entry *e=g_new0(Entry,1);e->text=g_strdup(s->mode==ALTER_WRITE ? s->replacement:body);e->etag=g_strdup_printf("\"v%u\"",++s->version);g_hash_table_replace(s->entries,g_strdup(words[1]),e);
        if(s->mode==LOST_REPLY) {lost=TRUE;s->mode=NORMAL;}
      }
      reply=g_strdup("");
    } else g_error("Unexpected resource method: %s",words[0]);
    g_mutex_unlock(&s->mutex);
    if(lost) continue;
    g_autofree gchar *response=g_strdup_printf("HTTP/1.1 %u Test\r\n%s%sContent-Length: %zu\r\nConnection: close\r\n\r\n%s",status,status==204 ? "":"Content-Type: application/xml\r\n",extra ?: "",strlen(reply),reply);
    gsize sent;if(!g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(c)),response,strlen(response),&sent,NULL,&error)) {g_assert_true(g_error_matches(error,G_IO_ERROR,G_IO_ERROR_BROKEN_PIPE) || g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CONNECTION_CLOSED) || g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CLOSED));g_clear_error(&error);}
  }
  return NULL;
}
static void mode(Server *s,Mode value) {g_mutex_lock(&s->mutex);s->mode=value;if(value==NORMAL) s->fail_read=FALSE;g_mutex_unlock(&s->mutex);}
static void external(Server *s,const gchar *path,const gchar *text) {
  g_mutex_lock(&s->mutex);Entry *e=g_new0(Entry,1);e->text=g_strdup(text);e->etag=g_strdup_printf("\"v%u\"",++s->version);g_hash_table_replace(s->entries,g_strdup(path),e);g_mutex_unlock(&s->mutex);
}
static guint writes(Server *s) {g_mutex_lock(&s->mutex);guint count=s->writes;g_mutex_unlock(&s->mutex);return count;}
static ESource *fixture_source(ESourceRegistry *registry,const gchar *name,const gchar *url) {
  g_autoptr(GError) error=NULL;ESource *source=cwc_dav_source(name,url,NULL,&error);g_assert_no_error(error);
  e_source_authentication_set_method(e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION),"none");
  g_assert_true(e_source_registry_commit_source_sync(registry,source,NULL,&error));g_assert_no_error(error);return source;
}
static void remove_source(ESourceRegistry *registry,ESource *source) {
  g_autoptr(GError) error=NULL;g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(source));g_assert_nonnull(registered);gboolean removed=e_source_remove_sync(registered,NULL,&error);g_assert_no_error(error);g_assert_true(removed);
  gint64 until=g_get_monotonic_time()+5*G_USEC_PER_SEC;
  for(;;) {for(guint i=0;i<64 && g_main_context_iteration(NULL,FALSE);i++);g_autoptr(ESource) current=e_source_registry_ref_source(registry,e_source_get_uid(source));if(!current) break;g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(1000);}
}
static CwcAvailabilityResource *read_resource(ESourceRegistry *registry,ESource *source,CwcAvailabilityRemote *remote,const gchar *href) {
  g_autoptr(GError) error=NULL;CwcAvailabilityResource *r=cwc_availability_resource_read(registry,source,remote,href,NULL,&error);g_assert_no_error(error);g_assert_nonnull(r);return r;
}
static void start_server(Server *s) {
  s->listener=g_socket_listener_new();s->cancel=g_cancellable_new();s->entries=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,(GDestroyNotify)entry_free);g_mutex_init(&s->mutex);s->supports_lock=TRUE;s->allow_lock=TRUE;s->allow_properties=TRUE;
  g_autoptr(GError) error=NULL;g_autoptr(GInetAddress) loop=g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);g_autoptr(GSocketAddress) address=g_inet_socket_address_new(loop,0),effective=NULL;
  g_assert_true(g_socket_listener_add_address(s->listener,address,G_SOCKET_TYPE_STREAM,G_SOCKET_PROTOCOL_TCP,NULL,&effective,&error));g_assert_no_error(error);
  s->url=g_strdup_printf("http://127.0.0.1:%u/calendar/",g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(effective)));s->thread=g_thread_new("availability-resources",serve_resources,s);
}
#ifdef CWC_AVAIL_UI
static void pause_server(Server *s) {
  g_cancellable_cancel(s->cancel);g_thread_join(s->thread);s->thread=NULL;g_socket_listener_close(s->listener);g_clear_object(&s->listener);g_clear_object(&s->cancel);
}
static void resume_server(Server *s) {
  guint port=g_ascii_strtoull(strrchr(s->url,':')+1,NULL,10);s->listener=g_socket_listener_new();s->cancel=g_cancellable_new();
  g_autoptr(GError) error=NULL;g_autoptr(GInetAddress) loop=g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);g_autoptr(GSocketAddress) address=g_inet_socket_address_new(loop,port);
  g_assert_true(g_socket_listener_add_address(s->listener,address,G_SOCKET_TYPE_STREAM,G_SOCKET_PROTOCOL_TCP,NULL,NULL,&error));g_assert_no_error(error);s->thread=g_thread_new("availability-resources",serve_resources,s);
}
#endif
static void stop_server(Server *s) {
  g_cancellable_cancel(s->cancel);g_thread_join(s->thread);g_object_unref(s->cancel);g_object_unref(s->listener);g_hash_table_unref(s->entries);g_mutex_clear(&s->mutex);g_free(s->replacement);g_free(s->url);g_free(s->property);g_free(s->lock_token);g_free(s->lock_owner);g_free(s->lock_path);
}
static void resources(void) {
  Server server={0};start_server(&server);g_autoptr(GError) error=NULL;
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Resource protocol fixture",server.url);
  g_autoptr(CwcAvailabilityRemote) remote=cwc_availability_remote_load(registry,source,NULL,NULL,&error);g_assert_no_error(error);g_assert_true(remote->resource_storage);
  g_autoptr(ICalComponent) calendar=cwc_availability_weekly("UTC","2030-01-01",31,540,1020,&error);g_assert_no_error(error);
  g_autoptr(ICalComponent) top=i_cal_component_get_first_component(calendar,I_CAL_VAVAILABILITY_COMPONENT);i_cal_component_set_summary(top,"Working hours ✓");g_autoptr(ICalProperty) x=i_cal_property_new_from_string("X-CWC-OPAQUE;X-PARAM=keep:unknown");i_cal_component_add_property(top,x);
  g_autofree gchar *target=cwc_availability_resource_target(remote,&error);g_assert_no_error(error);g_assert_true(g_str_has_prefix(target,server.url));
  g_autoptr(CwcAvailabilityWrite) created=cwc_availability_resource_write(registry,source,remote,target,NULL,calendar,NULL,&error);g_assert_no_error(error);g_assert_nonnull(created);g_assert_true(created->submitted);g_assert_true(created->acknowledged);g_assert_true(created->verified);g_assert_no_error(created->problem);g_assert_nonnull(strstr(created->current->text,"X-CWC-OPAQUE"));
  g_autoptr(GPtrArray) rows=cwc_availability_resources(registry,source,remote,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(rows->len,==,1);g_assert_cmpstr(((CwcAvailabilityResource *)rows->pdata[0])->uid,==,created->current->uid);
  i_cal_component_set_summary(top,"Updated hours");g_autoptr(CwcAvailabilityWrite) updated=cwc_availability_resource_write(registry,source,remote,NULL,created->current,calendar,NULL,&error);g_assert_no_error(error);g_assert_true(updated->verified);g_assert_cmpstr(updated->current->etag,!=,created->current->etag);
  g_autoptr(CwcAvailabilityWrite) conflict=cwc_availability_resource_write(registry,source,remote,NULL,created->current,created->current->calendar,NULL,&error);g_assert_no_error(error);g_assert_false(conflict->verified);g_assert_false(conflict->acknowledged);g_assert_error(conflict->problem,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG);g_assert_nonnull(conflict->current);
  g_autoptr(CwcAvailabilityWrite) collision=cwc_availability_resource_write(registry,source,remote,target,NULL,created->current->calendar,NULL,&error);g_assert_no_error(error);g_assert_false(collision->verified);g_assert_error(collision->problem,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG);
  mode(&server,LOST_REPLY);i_cal_component_set_summary(top,"Lost reply, saved state");g_autoptr(CwcAvailabilityWrite) lost=cwc_availability_resource_write(registry,source,remote,NULL,updated->current,calendar,NULL,&error);g_assert_no_error(error);g_assert_true(lost->uncertain);g_assert_false(lost->acknowledged);g_assert_true(lost->verified);g_assert_cmpstr(lost->href,==,target);
  g_autofree gchar *different=cwc_component_serialize(created->current->calendar);g_mutex_lock(&server.mutex);server.replacement=g_strdup(different);g_mutex_unlock(&server.mutex);
  mode(&server,ALTER_WRITE);g_autoptr(CwcAvailabilityWrite) altered=cwc_availability_resource_write(registry,source,remote,NULL,lost->current,calendar,NULL,&error);g_assert_no_error(error);g_assert_true(altered->acknowledged);g_assert_false(altered->verified);g_assert_nonnull(altered->current);g_assert_nonnull(altered->problem);mode(&server,NORMAL);
  mode(&server,READ_FAILURE);g_autoptr(CwcAvailabilityWrite) unread=cwc_availability_resource_write(registry,source,remote,NULL,altered->current,calendar,NULL,&error);g_assert_no_error(error);g_assert_true(unread->acknowledged);g_assert_false(unread->verified);g_assert_null(unread->current);g_assert_nonnull(unread->problem);mode(&server,NORMAL);
  g_autoptr(CwcAvailabilityResource) current=read_resource(registry,source,remote,target);
  mode(&server,REDIRECT_WRITE);g_autoptr(CwcAvailabilityWrite) redirected=cwc_availability_resource_write(registry,source,remote,NULL,current,created->current->calendar,NULL,&error);g_assert_no_error(error);g_assert_false(redirected->acknowledged);g_assert_false(redirected->verified);mode(&server,NORMAL);
  mode(&server,DENY_DELETE);g_autoptr(CwcAvailabilityWrite) denied=cwc_availability_resource_write(registry,source,remote,NULL,current,NULL,NULL,&error);g_assert_no_error(error);g_assert_false(denied->verified);g_assert_error(denied->problem,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED);mode(&server,NORMAL);
  const Mode invalid[]={BAD_REPORT,OUTSIDE_REPORT,DUPLICATE_REPORT,DTD_REPORT};
  for(guint i=0;i<G_N_ELEMENTS(invalid);i++) {mode(&server,invalid[i]);g_assert_null(cwc_availability_resources(registry,source,remote,NULL,&error));g_assert_nonnull(error);g_clear_error(&error);}mode(&server,NORMAL);
  mode(&server,WEAK_TAG);g_autoptr(CwcAvailabilityResource) weak=read_resource(registry,source,remote,target);g_assert_nonnull(weak->error);guint before=writes(&server);g_assert_null(cwc_availability_resource_write(registry,source,remote,NULL,weak,calendar,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);g_clear_error(&error);g_assert_cmpuint(writes(&server),==,before);mode(&server,NORMAL);
  g_autoptr(ICalComponent) invalid_uid=cwc_component_clone(calendar),invalid_top=i_cal_component_get_first_component(invalid_uid,I_CAL_VAVAILABILITY_COMPONENT);i_cal_component_set_uid(invalid_top,"different-profile");g_assert_null(cwc_availability_resource_write(registry,source,remote,NULL,current,invalid_uid,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);g_clear_error(&error);
  g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(source));g_assert_nonnull(registered);ESourceAuthentication *registered_auth=e_source_get_extension(registered,E_SOURCE_EXTENSION_AUTHENTICATION);e_source_authentication_set_user(registered_auth,"updated-registration");g_assert_null(cwc_availability_resource_write(registry,source,remote,NULL,current,calendar,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG);g_clear_error(&error);e_source_authentication_set_user(registered_auth,"");g_assert_cmpuint(writes(&server),==,before);
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);e_source_authentication_set_user(auth,"changed-identity");g_assert_null(cwc_availability_resource_write(registry,source,remote,NULL,current,calendar,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG);g_clear_error(&error);e_source_authentication_set_user(auth,"");g_assert_cmpuint(writes(&server),==,before);
  e_source_set_enabled(source,FALSE);g_assert_null(cwc_availability_resource_write(registry,source,remote,NULL,current,calendar,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED);g_clear_error(&error);e_source_set_enabled(source,TRUE);
  g_autoptr(GCancellable) cancel=g_cancellable_new();g_cancellable_cancel(cancel);g_assert_null(cwc_availability_resource_write(registry,source,remote,NULL,current,calendar,cancel,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_clear_error(&error);
  g_assert_null(cwc_availability_resource_read(registry,source,remote,"../outside.ics",NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA);g_clear_error(&error);g_assert_cmpuint(writes(&server),==,before);
  g_autoptr(CwcAvailabilityWrite) removed=cwc_availability_resource_write(registry,source,remote,NULL,current,NULL,NULL,&error);g_assert_no_error(error);g_assert_true(removed->acknowledged);g_assert_true(removed->verified);g_assert_null(removed->current);
  external(&server,"/calendar/broken.ics","broken raw calendar");g_autoptr(GPtrArray) broken=cwc_availability_resources(registry,source,remote,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(broken->len,==,1);CwcAvailabilityResource *bad=broken->pdata[0];g_assert_nonnull(bad->error);g_assert_cmpstr(bad->text,==,"broken raw calendar");
  g_autoptr(CwcAvailabilityWrite) repaired=cwc_availability_resource_write(registry,source,remote,NULL,bad,calendar,NULL,&error);g_assert_no_error(error);g_assert_true(repaired->verified);
  remove_source(registry,source);g_assert_null(cwc_availability_resource_write(registry,source,remote,NULL,repaired->current,calendar,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND);g_clear_error(&error);
  stop_server(&server);
}
static CwcAvailabilityRemote *property_load(ESourceRegistry *registry,ESource *source) {
  g_autoptr(GError) error=NULL;CwcAvailabilityRemote *r=cwc_availability_remote_load(registry,source,NULL,NULL,&error);g_assert_no_error(error);g_assert_nonnull(r);return r;
}
static void title(ICalComponent *calendar,const gchar *text) {
  g_autoptr(ICalComponent) top=i_cal_component_get_first_component(calendar,I_CAL_VAVAILABILITY_COMPONENT);i_cal_component_set_summary(top,text);
}
static CwcAvailabilityPropertyWrite *property_write(ESourceRegistry *registry,ESource *source,const CwcAvailabilityRemote *base,ICalComponent *calendar) {
  g_autoptr(GError) error=NULL;CwcAvailabilityPropertyWrite *r=cwc_availability_property_write(registry,source,base,calendar,NULL,&error);g_assert_no_error(error);g_assert_nonnull(r);return r;
}
static void permissions(Server *s,gboolean properties,gboolean lock,gboolean supported) {
  g_mutex_lock(&s->mutex);s->allow_properties=properties;s->allow_lock=lock;s->supports_lock=supported;g_mutex_unlock(&s->mutex);
}
static void property_protocol(void) {
  Server server={.scheduling=TRUE};start_server(&server);g_autoptr(GError) error=NULL;
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Property protocol fixture",server.url);
  g_autoptr(CwcAvailabilityRemote) empty=property_load(registry,source);g_assert_true(empty->property_known);g_assert_false(empty->present);g_assert_true(empty->locking);
  g_autoptr(ICalComponent) calendar=cwc_availability_weekly("America/New_York","2030-01-01",31,540,1020,&error);g_assert_no_error(error);title(calendar,"Initial hours ✓");
  g_autoptr(CwcAvailabilityPropertyWrite) created=property_write(registry,source,empty,calendar);g_assert_no_error(created->problem);g_assert_no_error(created->unlock_problem);g_assert_true(created->verified);g_assert_true(created->acknowledged);g_assert_true(created->locked);g_assert_false(cwc_dav_lock_saved(empty->inbox));
  g_autoptr(CwcAvailabilityPropertyWrite) replay=property_write(registry,source,empty,calendar);g_assert_true(replay->verified);g_assert_false(replay->submitted);
  g_autoptr(ICalComponent) draft=cwc_component_clone(calendar);title(draft,"Saved after a lost response");
  g_autoptr(CwcAvailabilityPropertyWrite) conflict=property_write(registry,source,empty,draft);g_assert_false(conflict->submitted);g_assert_error(conflict->problem,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG);
  mode(&server,LOST_REPLY);g_autoptr(CwcAvailabilityPropertyWrite) lost=property_write(registry,source,created->current,draft);g_assert_true(lost->submitted);g_assert_false(lost->acknowledged);g_assert_true(lost->uncertain);g_assert_true(lost->verified);g_assert_no_error(lost->unlock_problem);g_assert_false(cwc_dav_lock_saved(empty->inbox));
  g_mutex_lock(&server.mutex);server.replacement=cwc_component_serialize(calendar);g_mutex_unlock(&server.mutex);mode(&server,ALTER_LOCK);title(draft,"Concurrent acquisition");guint count=writes(&server);
  g_autoptr(CwcAvailabilityPropertyWrite) raced=property_write(registry,source,lost->current,draft);g_assert_true(raced->locked);g_assert_false(raced->submitted);g_assert_error(raced->problem,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG);g_assert_no_error(raced->unlock_problem);g_assert_cmpuint(writes(&server),==,count);mode(&server,NORMAL);
  permissions(&server,FALSE,TRUE,TRUE);g_autoptr(CwcAvailabilityPropertyWrite) denied=property_write(registry,source,raced->current,draft);g_assert_false(denied->submitted);g_assert_error(denied->problem,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED);g_assert_no_error(denied->unlock_problem);g_assert_false(cwc_dav_lock_saved(empty->inbox));permissions(&server,TRUE,TRUE,TRUE);
  mode(&server,REVOKE_AT_LOCK);g_autoptr(CwcAvailabilityPropertyWrite) revoked=property_write(registry,source,raced->current,draft);g_assert_true(revoked->locked);g_assert_false(revoked->submitted);g_assert_error(revoked->problem,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED);g_assert_no_error(revoked->unlock_problem);mode(&server,NORMAL);permissions(&server,TRUE,TRUE,TRUE);
  mode(&server,DROP_LOCK);g_autoptr(CwcAvailabilityPropertyWrite) missing_lock=property_write(registry,source,raced->current,draft);g_assert_false(missing_lock->submitted);g_assert_nonnull(missing_lock->problem);g_assert_true(cwc_dav_lock_saved(empty->inbox));g_assert_true(cwc_availability_property_unlock(registry,source,empty,NULL,&error));g_assert_no_error(error);g_assert_false(cwc_dav_lock_saved(empty->inbox));
  g_autoptr(CwcAvailabilityPropertyWrite) retried=property_write(registry,source,raced->current,draft);g_assert_true(retried->verified);g_assert_no_error(retried->problem);g_assert_no_error(retried->unlock_problem);
  mode(&server,FAIL_UNLOCK);title(draft,"Saved with release pending");g_autoptr(CwcAvailabilityPropertyWrite) release=property_write(registry,source,retried->current,draft);g_assert_true(release->verified);g_assert_nonnull(release->unlock_problem);g_assert_true(cwc_dav_lock_saved(empty->inbox));
  g_autoptr(CwcAvailabilityPropertyWrite) pending=property_write(registry,source,release->current,draft);g_assert_false(pending->submitted);g_assert_error(pending->problem,G_IO_ERROR,G_IO_ERROR_PENDING);mode(&server,NORMAL);
  g_assert_true(cwc_availability_property_unlock(registry,source,empty,NULL,&error));g_assert_no_error(error);g_assert_false(cwc_dav_lock_saved(empty->inbox));
  mode(&server,EXPIRE_UNLOCK);title(draft,"Release reply lost");g_autoptr(CwcAvailabilityPropertyWrite) expired_release=property_write(registry,source,release->current,draft);g_assert_true(expired_release->verified);g_assert_nonnull(expired_release->unlock_problem);g_assert_true(cwc_dav_lock_saved(empty->inbox));mode(&server,NORMAL);g_assert_true(cwc_availability_property_unlock(registry,source,empty,NULL,&error));g_assert_no_error(error);g_assert_false(cwc_dav_lock_saved(empty->inbox));
  mode(&server,EXPIRE_LOCK);title(draft,"An expired write token");g_autoptr(CwcAvailabilityPropertyWrite) expired=property_write(registry,source,expired_release->current,draft);g_assert_true(expired->locked);g_assert_false(expired->verified);g_assert_false(expired->acknowledged);g_assert_error(expired->problem,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG);g_assert_no_error(expired->unlock_problem);g_assert_false(cwc_dav_lock_saved(empty->inbox));mode(&server,NORMAL);
  mode(&server,READ_FAILURE);g_autoptr(CwcAvailabilityPropertyWrite) unread=property_write(registry,source,expired_release->current,draft);g_assert_true(unread->acknowledged);g_assert_false(unread->verified);g_assert_null(unread->current);g_assert_nonnull(unread->problem);g_assert_no_error(unread->unlock_problem);mode(&server,NORMAL);g_autoptr(CwcAvailabilityRemote) recovered=property_load(registry,source);g_assert_true(cwc_component_content_equal(recovered->calendar,draft));
  mode(&server,ALTER_WRITE);title(draft,"Server changed the submitted body");g_autoptr(CwcAvailabilityPropertyWrite) altered=property_write(registry,source,recovered,draft);g_assert_true(altered->acknowledged);g_assert_false(altered->verified);g_assert_nonnull(altered->current);g_assert_nonnull(altered->problem);g_assert_no_error(altered->unlock_problem);mode(&server,NORMAL);
  permissions(&server,TRUE,TRUE,FALSE);g_autoptr(CwcAvailabilityRemote) no_lock=property_load(registry,source);g_assert_false(no_lock->locking);g_autoptr(CwcAvailabilityPropertyWrite) optimistic=property_write(registry,source,no_lock,draft);g_assert_true(optimistic->verified);g_assert_false(optimistic->locked);g_assert_no_error(optimistic->problem);
  permissions(&server,TRUE,FALSE,TRUE);g_autoptr(CwcAvailabilityRemote) no_right=property_load(registry,source);g_assert_true(no_right->locking);g_assert_false(no_right->inbox_write_content);title(draft,"Property-only permission");g_autoptr(CwcAvailabilityPropertyWrite) property_only=property_write(registry,source,no_right,draft);g_assert_true(property_only->verified);g_assert_false(property_only->locked);g_assert_no_error(property_only->problem);permissions(&server,TRUE,TRUE,TRUE);
  g_mutex_lock(&server.mutex);server.unknown_rights=TRUE;g_mutex_unlock(&server.mutex);permissions(&server,TRUE,FALSE,TRUE);
  g_autoptr(CwcAvailabilityRemote) unknown=property_load(registry,source);g_assert_false(unknown->inbox_privileges_known);title(draft,"An optional privilege property");g_autoptr(CwcAvailabilityPropertyWrite) fallback=property_write(registry,source,unknown,draft);g_assert_true(fallback->verified);g_assert_false(fallback->locked);g_assert_no_error(fallback->problem);g_assert_nonnull(fallback->lock_problem);g_assert_false(cwc_dav_lock_saved(empty->inbox));
  g_mutex_lock(&server.mutex);server.unknown_rights=FALSE;g_mutex_unlock(&server.mutex);permissions(&server,TRUE,TRUE,TRUE);
  mode(&server,PROP_READ_DENIED);g_autoptr(CwcAvailabilityRemote) hidden=property_load(registry,source);g_assert_true(hidden->resource_storage);g_assert_false(hidden->property_known);g_assert_error(hidden->property_error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED);mode(&server,NORMAL);
  g_autoptr(GCancellable) cancel=g_cancellable_new();g_cancellable_cancel(cancel);count=writes(&server);g_assert_null(cwc_availability_property_write(registry,source,fallback->current,NULL,cancel,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_clear_error(&error);
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);e_source_authentication_set_user(auth,"changed-account");g_assert_null(cwc_availability_property_write(registry,source,fallback->current,NULL,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG);g_clear_error(&error);e_source_authentication_set_user(auth,"");g_assert_cmpuint(writes(&server),==,count);
  g_autoptr(CwcAvailabilityPropertyWrite) removed=property_write(registry,source,fallback->current,NULL);g_assert_true(removed->verified);g_assert_no_error(removed->problem);g_assert_no_error(removed->unlock_problem);g_assert_true(removed->current->property_known);g_assert_false(removed->current->present);
  g_mutex_lock(&server.mutex);server.property=g_strdup("broken raw data");g_mutex_unlock(&server.mutex);g_autoptr(CwcAvailabilityRemote) damaged=property_load(registry,source);g_assert_true(damaged->property_known);g_assert_nonnull(damaged->property_error);
  g_autoptr(CwcAvailabilityPropertyWrite) repaired=property_write(registry,source,damaged,draft);g_assert_true(repaired->verified);g_assert_no_error(repaired->problem);g_assert_no_error(repaired->unlock_problem);
  count=writes(&server);remove_source(registry,source);g_assert_null(cwc_availability_property_write(registry,source,repaired->current,NULL,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND);g_clear_error(&error);g_assert_cmpuint(writes(&server),==,count);
  stop_server(&server);
}
static void queue_child(void) {
  const gchar *directory=g_getenv("CWC_TEST_AVAIL_PENDING_DIR"),*id=g_getenv("CWC_TEST_AVAIL_PENDING_ID");
  if(!directory || !id) {g_test_skip("Pending-operation subprocess entry");return;}
  g_autoptr(GError) error=NULL;g_autoptr(CwcPending) p=cwc_outbox_read(directory,id,&error);g_assert_no_error(error);g_assert_nonnull(p);g_assert_nonnull(p->availability);g_assert_true(cwc_availability_pending_validate(p,&error));g_assert_no_error(error);
  if(g_getenv("CWC_TEST_AVAIL_PENDING_REPLAY")) {
    g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);CwcReplayResult *batch=cwc_replay_batch(registry,directory,NULL,&error);g_assert_no_error(error);g_assert_nonnull(batch);g_assert_cmpuint(batch->completed,==,1);g_assert_cmpuint(batch->failed,==,0);g_free(batch);
  } else {g_autofree gchar *text=cwc_component_serialize(p->resource);g_assert_nonnull(strstr(text,"X-CWC-QUEUE;X-PARAM=keep:opaque"));}
}
static void child(const gchar *directory,const gchar *id,gboolean replay) {
  g_autoptr(GError) error=NULL;g_autoptr(GSubprocessLauncher) launcher=g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE|G_SUBPROCESS_FLAGS_STDERR_PIPE);
  g_subprocess_launcher_setenv(launcher,"CWC_TEST_AVAIL_PENDING_DIR",directory,TRUE);g_subprocess_launcher_setenv(launcher,"CWC_TEST_AVAIL_PENDING_ID",id,TRUE);if(replay) g_subprocess_launcher_setenv(launcher,"CWC_TEST_AVAIL_PENDING_REPLAY","1",TRUE);
  g_autofree gchar *binary=g_file_read_link("/proc/self/exe",&error);g_assert_no_error(error);g_autoptr(GSubprocess) process=g_subprocess_launcher_spawn(launcher,&error,binary,"-p","/availability-remote/pending-child",NULL);g_assert_no_error(error);
  g_autofree gchar *out=NULL,*err=NULL;g_assert_true(g_subprocess_communicate_utf8(process,NULL,NULL,&out,&err,&error));g_assert_no_error(error);if(!g_subprocess_get_successful(process)) g_test_message("Pending subprocess: %s\n%s",out,err);g_assert_true(g_subprocess_get_successful(process));
}
static ICalComponent *queue_calendar(void) {
  g_autoptr(GError) error=NULL;ICalComponent *calendar=cwc_availability_weekly("UTC","2030-01-01",31,540,1020,&error);g_assert_no_error(error);title(calendar,"Queued availability ✓");g_autoptr(ICalProperty) x=i_cal_property_new_from_string("X-CWC-QUEUE;X-PARAM=keep:opaque");i_cal_component_add_property(calendar,x);return calendar;
}
static CwcPending *read_pending(const gchar *directory,const gchar *id) {g_autoptr(GError) error=NULL;CwcPending *p=cwc_outbox_read(directory,id,&error);g_assert_no_error(error);g_assert_nonnull(p);return p;}
static CwcReplayResult batch(ESourceRegistry *registry,const gchar *directory) {g_autoptr(GError) error=NULL;CwcReplayResult *p=cwc_replay_batch(registry,directory,NULL,&error);g_assert_no_error(error);g_assert_nonnull(p);CwcReplayResult copy=*p;g_free(p);return copy;}
static gchar *queue_directory(const gchar *name) {gchar *path=g_build_filename(g_get_user_cache_dir(),name,NULL);g_assert_nonnull(g_mkdtemp(path));return path;}
void availability_queue_replay_child(const gchar *directory,const gchar *id) {child(directory,id,TRUE);}
static void queue_roundtrip(void) {
  Server server={0};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Queued resource",server.url);g_autoptr(CwcAvailabilityRemote) remote=property_load(registry,source);g_autoptr(ICalComponent) calendar=queue_calendar();
  g_autofree gchar *directory=queue_directory("cwc-av-queue-XXXXXX");g_assert_no_error(error);g_autoptr(CwcPending) p=cwc_availability_pending_new(registry,source,remote,NULL,FALSE,calendar,&error);g_assert_no_error(error);g_assert_true(cwc_outbox_store(directory,p,&error));g_assert_no_error(error);
  g_autofree gchar *path=g_strdup_printf("%s/%s.ini",directory,p->id);GStatBuf st;g_assert_cmpint(g_stat(path,&st),==,0);g_assert_cmpuint(st.st_mode & 0777,==,0600);child(directory,p->id,FALSE);
  g_autoptr(CwcPending) old=read_pending(directory,p->id);g_free(p->last_error);p->last_error=g_strdup("Retained warning");g_assert_true(cwc_outbox_store(directory,p,&error));g_assert_no_error(error);g_assert_false(cwc_outbox_store(directory,old,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_BUSY);g_clear_error(&error);
  g_autoptr(CwcOutboxLease) held=cwc_outbox_claim(directory,p->id,&error);g_assert_no_error(error);CwcReplayResult busy=batch(registry,directory);g_assert_cmpuint(busy.busy,==,1);g_clear_pointer(&held,cwc_outbox_lease_unref);
  g_autofree gchar *good=NULL;g_assert_true(g_file_get_contents(path,&good,NULL,&error));g_assert_no_error(error);
  const gchar *keys[]={"availability-unknown","availability-target","availability-original","record-kind","draft"};const gchar *values[]={"unsupported","https://other.invalid/item.ics","not base64","7","BEGIN:VEVENT\nEND:VEVENT"};
  for(guint i=0;i<G_N_ELEMENTS(keys);i++) {
    g_autoptr(GKeyFile) file=g_key_file_new();g_assert_true(g_key_file_load_from_data(file,good,-1,G_KEY_FILE_NONE,&error));g_assert_no_error(error);g_key_file_set_string(file,"Operation",keys[i],values[i]);g_autofree gchar *bad=g_key_file_to_data(file,NULL,NULL);g_assert_true(g_file_set_contents(path,bad,-1,&error));g_assert_no_error(error);g_assert_null(cwc_outbox_read(directory,p->id,&error));g_assert_nonnull(error);g_clear_error(&error);
  }
  g_assert_true(g_file_set_contents(path,good,-1,&error));g_assert_no_error(error);g_assert_true(cwc_outbox_remove(directory,p->id,p->generation,&error));g_assert_no_error(error);
  CwcAvailabilityResource raw={.href="",.text="bad\xfftext",.etag="\"v\xff\"",.binding=remote->binding};g_autofree gchar *raw_url=g_strconcat(server.url,"broken.ics",NULL);raw.href=raw_url;
  g_autoptr(CwcPending) opaque=cwc_availability_pending_new(registry,source,remote,&raw,FALSE,calendar,&error);g_assert_no_error(error);g_assert_true(cwc_outbox_store(directory,opaque,&error));g_assert_no_error(error);g_autoptr(CwcPending) restored=read_pending(directory,opaque->id);g_assert_cmpmem(restored->availability->original,strlen(restored->availability->original),raw.text,strlen(raw.text));g_assert_cmpmem(restored->revision,strlen(restored->revision),raw.etag,strlen(raw.etag));g_assert_true(cwc_outbox_remove(directory,opaque->id,opaque->generation,&error));g_assert_no_error(error);
  remove_source(registry,source);stop_server(&server);
}
static void queue_replay(void) {
  Server server={0};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Replay resource",server.url);g_autoptr(CwcAvailabilityRemote) remote=property_load(registry,source);g_autoptr(ICalComponent) calendar=queue_calendar();g_autofree gchar *directory=queue_directory("cwc-av-replay-XXXXXX");g_assert_no_error(error);
  g_autoptr(CwcPending) p=cwc_availability_pending_new(registry,source,remote,NULL,FALSE,calendar,&error);g_assert_no_error(error);g_assert_true(cwc_outbox_store(directory,p,&error));g_assert_no_error(error);g_autofree gchar *target=g_strdup(p->availability->target);
  mode(&server,UNAVAILABLE);CwcReplayResult failed=batch(registry,directory);g_assert_cmpuint(failed.failed,==,1);g_assert_cmpuint(failed.blocked,==,0);g_autoptr(CwcPending) waiting=read_pending(directory,p->id);g_assert_cmpuint(waiting->attempts,==,1);g_assert_false(waiting->availability->attempted);g_assert_false(waiting->blocked);g_assert_cmpint(waiting->retry_at,>,g_get_real_time()/G_USEC_PER_SEC);CwcReplayResult delayed=batch(registry,directory);g_assert_cmpuint(delayed.failed,==,0);g_assert_cmpuint(writes(&server),==,0);
  waiting->retry_at=0;g_assert_true(cwc_outbox_store(directory,waiting,&error));g_assert_no_error(error);mode(&server,NORMAL);
  {g_autoptr(CwcOutboxLease) lease=cwc_outbox_claim(directory,waiting->id,&error);g_assert_no_error(error);g_assert_true(cwc_availability_pending_apply(registry,directory,waiting,NULL,&error));g_assert_no_error(error);}
  g_assert_true(waiting->availability->attempted);g_assert_cmpuint(writes(&server),==,1);child(directory,waiting->id,TRUE);g_assert_cmpuint(writes(&server),==,1);g_autoptr(GPtrArray) empty=cwc_outbox_list(directory,&error);g_assert_no_error(error);g_assert_cmpuint(empty->len,==,0);
  g_autoptr(CwcAvailabilityResource) row=read_resource(registry,source,remote,target);title(calendar,"A queued update");g_autoptr(CwcPending) edit=cwc_availability_pending_new(registry,source,remote,row,FALSE,calendar,&error);g_assert_no_error(error);g_assert_true(cwc_outbox_store(directory,edit,&error));g_assert_no_error(error);
  g_autoptr(ICalComponent) external_calendar=cwc_component_clone(calendar);title(external_calendar,"Externally changed");g_autofree gchar *wire=cwc_component_serialize(external_calendar);external(&server,strstr(target,"/calendar/"),wire);CwcReplayResult conflict_result=batch(registry,directory);g_assert_cmpuint(conflict_result.failed,==,1);g_assert_cmpuint(conflict_result.blocked,==,1);g_autoptr(CwcPending) conflict=read_pending(directory,edit->id);g_assert_true(conflict->blocked);g_assert_true(cwc_component_content_equal(conflict->resource,calendar));g_autoptr(CwcAvailabilityResource) latest=NULL;g_autoptr(CwcAvailabilityRemote) shown=cwc_availability_pending_current(registry,conflict,&latest,NULL,&error);g_assert_no_error(error);g_assert_nonnull(latest);g_assert_true(cwc_availability_pending_rebase(conflict,shown,latest,&error));g_assert_no_error(error);g_assert_true(cwc_outbox_store(directory,conflict,&error));g_assert_no_error(error);CwcReplayResult saved=batch(registry,directory);g_assert_cmpuint(saved.completed,==,1);
  g_autoptr(CwcAvailabilityResource) current=read_resource(registry,source,remote,target);g_autoptr(CwcPending) removed=cwc_availability_pending_new(registry,source,remote,current,FALSE,NULL,&error);g_assert_no_error(error);g_assert_true(cwc_outbox_store(directory,removed,&error));g_assert_no_error(error);CwcReplayResult deleted=batch(registry,directory);g_assert_cmpuint(deleted.completed,==,1);
  remove_source(registry,source);stop_server(&server);
}
static void queue_property(void) {
  Server server={.scheduling=TRUE};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Replay property",server.url);g_autoptr(CwcAvailabilityRemote) remote=property_load(registry,source);g_autoptr(ICalComponent) calendar=queue_calendar();g_autofree gchar *directory=queue_directory("cwc-av-property-XXXXXX");g_assert_no_error(error);
  g_autoptr(CwcPending) p=cwc_availability_pending_new(registry,source,remote,NULL,TRUE,calendar,&error);g_assert_no_error(error);g_assert_true(cwc_outbox_store(directory,p,&error));g_assert_no_error(error);mode(&server,FAIL_UNLOCK);CwcReplayResult failed=batch(registry,directory);g_assert_cmpuint(failed.failed,==,1);g_assert_true(cwc_dav_lock_saved(remote->inbox));g_autoptr(CwcPending) queued=read_pending(directory,p->id);g_assert_true(queued->availability->attempted);mode(&server,NORMAL);queued->blocked=FALSE;queued->retry_at=0;g_assert_true(cwc_outbox_store(directory,queued,&error));g_assert_no_error(error);guint written=writes(&server);child(directory,queued->id,TRUE);g_assert_cmpuint(writes(&server),==,written);g_assert_false(cwc_dav_lock_saved(remote->inbox));
  g_autoptr(CwcAvailabilityRemote) latest=property_load(registry,source);title(calendar,"Background update");g_autofree gchar *id=NULL;mode(&server,UNAVAILABLE);g_assert_true(cwc_availability_submit(registry,source,latest,NULL,TRUE,calendar,&id,NULL,&error));g_assert_no_error(error);g_assert_nonnull(id);g_autoptr(CwcPending) stored=read_pending(NULL,id);g_assert_false(stored->blocked);mode(&server,NORMAL);stored->retry_at=0;g_assert_true(cwc_outbox_store(NULL,stored,&error));g_assert_no_error(error);
  g_autoptr(CwcSynchronization) service=cwc_synchronization_new(registry);gint64 until=g_get_monotonic_time()+15*G_USEC_PER_SEC;
  for(;;) {for(guint i=0;i<64 && g_main_context_iteration(NULL,FALSE);i++);g_autoptr(GPtrArray) items=cwc_outbox_list(NULL,&error);g_assert_no_error(error);if(!items->len) break;g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}cwc_synchronization_stop(service);
  g_autoptr(CwcAvailabilityRemote) after=property_load(registry,source);g_assert_true(cwc_component_content_equal(after->calendar,calendar));
  remove_source(registry,source);stop_server(&server);
}

static void cache_child(void) {
  const gchar *uid=g_getenv("CWC_TEST_AV_CACHE_UID"),*url=g_getenv("CWC_TEST_AV_CACHE_URL");if(!uid) {g_test_skip("Saved availability subprocess entry");return;}
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=e_source_registry_ref_source(registry,uid);g_assert_nonnull(source);
  g_autoptr(CwcAvailabilityCopy) copy=cwc_availability_cache_read(registry,source,url,NULL,&error);g_assert_no_error(error);g_assert_nonnull(copy);g_assert_cmpint(copy->requested_at,==,200);g_assert_cmpstr(copy->remote->text,==,"broken\xffproperty");g_assert_nonnull(copy->remote->property_error);g_assert_cmpuint(copy->resources->len,==,1);CwcAvailabilityResource *row=copy->resources->pdata[0];g_assert_cmpstr(row->text,==,"broken\xffresource");g_assert_cmpstr(row->etag,==,"\"v\xff\"");g_assert_nonnull(row->error);
}
static void cache_roundtrip(void) {
  Server server={.scheduling=TRUE};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Availability copy",server.url);g_autoptr(CwcAvailabilityRemote) remote=property_load(registry,source);
  remote->present=TRUE;remote->text=g_strdup("broken\xffproperty");g_autofree gchar *href=g_strconcat(server.url,"raw.ics",NULL);g_autoptr(GPtrArray) rows=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_availability_resource_free);g_ptr_array_add(rows,cwc_availability_resource_restore(remote,href,"\"v\xff\"","broken\xffresource",&error));g_assert_no_error(error);
  g_assert_true(cwc_availability_cache_store(registry,source,remote,rows,200,NULL,&error));g_assert_no_error(error);g_autofree gchar *hash=g_compute_checksum_for_string(G_CHECKSUM_SHA256,e_source_get_uid(source),-1),*folder=g_build_filename(g_get_user_cache_dir(),"clock-with-caldav","availability-v1",hash,NULL),*filename=g_strdup_printf("%s/%s.ini",folder,remote->binding);GStatBuf st;g_assert_cmpint(g_stat(folder,&st),==,0);g_assert_cmpuint(st.st_mode & 0777,==,0700);g_assert_cmpint(g_stat(filename,&st),==,0);g_assert_cmpuint(st.st_mode & 0777,==,0600);
  g_autoptr(GSubprocessLauncher) launcher=g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE|G_SUBPROCESS_FLAGS_STDERR_PIPE);g_subprocess_launcher_setenv(launcher,"CWC_TEST_AV_CACHE_UID",e_source_get_uid(source),TRUE);g_subprocess_launcher_setenv(launcher,"CWC_TEST_AV_CACHE_URL",server.url,TRUE);g_autofree gchar *binary=g_file_read_link("/proc/self/exe",&error);g_assert_no_error(error);g_autoptr(GSubprocess) child=g_subprocess_launcher_spawn(launcher,&error,binary,"-p","/availability-remote/cache-child",NULL);g_assert_no_error(error);g_autofree gchar *out=NULL,*err=NULL;g_assert_true(g_subprocess_communicate_utf8(child,NULL,NULL,&out,&err,&error));g_assert_no_error(error);if(!g_subprocess_get_successful(child)) g_test_message("Cache child: %s\n%s",out,err);g_assert_true(g_subprocess_get_successful(child));
  g_free(remote->text);remote->text=g_strdup("Older snapshot");g_assert_true(cwc_availability_cache_store(registry,source,remote,rows,100,NULL,&error));g_assert_no_error(error);g_autoptr(CwcAvailabilityCopy) latest=cwc_availability_cache_read(registry,source,NULL,NULL,&error);g_assert_no_error(error);g_assert_cmpstr(latest->remote->text,==,"broken\xffproperty");
  g_autofree gchar *good=NULL;g_assert_true(g_file_get_contents(filename,&good,NULL,&error));g_assert_no_error(error);
  for(guint i=0;i<3;i++) {
    g_autoptr(GKeyFile) envelope=g_key_file_new(),file=g_key_file_new();g_assert_true(g_key_file_load_from_data(envelope,good,-1,G_KEY_FILE_NONE,&error));g_assert_no_error(error);g_autofree gchar *payload=g_key_file_get_string(envelope,"Copy","payload",NULL);g_assert_true(g_key_file_load_from_data(file,payload,-1,G_KEY_FILE_NONE,&error));g_assert_no_error(error);
    if(i==0) g_key_file_remove_key(file,"Availability","saved-at",NULL);else if(i==1) g_key_file_set_string(file,"Resource 0","href","https://other.invalid/a.ics");else g_key_file_set_string(file,"Resource 0","original","invalid base64");g_free(payload);payload=g_key_file_to_data(file,NULL,NULL);g_autofree gchar *sum=g_compute_checksum_for_string(G_CHECKSUM_SHA256,payload,-1);g_key_file_set_string(envelope,"Copy","payload",payload);g_key_file_set_string(envelope,"Copy","sha256",sum);g_autofree gchar *bad=g_key_file_to_data(envelope,NULL,NULL);g_assert_true(g_file_set_contents(filename,bad,-1,&error));g_assert_no_error(error);g_assert_null(cwc_availability_cache_read(registry,source,NULL,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA);g_clear_error(&error);
  }
  g_assert_true(g_file_set_contents(filename,good,-1,&error));g_assert_no_error(error);ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);e_source_authentication_set_user(auth,"other-user");g_assert_null(cwc_availability_cache_read(registry,source,NULL,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG);g_clear_error(&error);e_source_authentication_set_user(auth,"");e_source_set_enabled(source,FALSE);g_assert_null(cwc_availability_cache_read(registry,source,NULL,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED);g_clear_error(&error);e_source_set_enabled(source,TRUE);
  remote->present=FALSE;g_clear_pointer(&remote->text,g_free);g_ptr_array_set_size(rows,0);g_assert_true(cwc_availability_cache_store(registry,source,remote,rows,300,NULL,&error));g_assert_no_error(error);g_autoptr(CwcAvailabilityCopy) empty=cwc_availability_cache_read(registry,source,NULL,NULL,&error);g_assert_no_error(error);g_assert_false(empty->remote->present);g_assert_cmpuint(empty->resources->len,==,0);
  g_assert_true(cwc_availability_cache_forget(e_source_get_uid(source),NULL,&error));g_assert_no_error(error);g_assert_false(g_file_test(filename,G_FILE_TEST_EXISTS));g_assert_false(cwc_availability_cache_store(registry,source,remote,rows,400,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND);g_clear_error(&error);remove_source(registry,source);g_assert_null(cwc_availability_cache_read(registry,source,NULL,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND);g_clear_error(&error);stop_server(&server);
}
static void target_child(void) {
  const gchar *uid=g_getenv("CWC_TEST_TARGET_UID"),*expected=g_getenv("CWC_TEST_TARGET_URL");if(!uid) {g_test_skip("Target subprocess entry");return;}
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=e_source_registry_ref_source(registry,uid);g_assert_nonnull(source);
  g_autofree gchar *url=cwc_availability_target_read(registry,source,NULL,&error);g_assert_no_error(error);g_assert_cmpstr(url,==,expected);
}
static void target_roundtrip(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=fixture_source(registry,"Target identity","http://127.0.0.1:9/home/");
  g_autoptr(CwcAvailabilityRemote) target=cwc_availability_connection_context(registry,source,"http://127.0.0.1:9/home/availability/",&error);g_assert_no_error(error);
  g_assert_null(cwc_availability_target_read(registry,source,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND);g_clear_error(&error);
  g_assert_true(cwc_availability_target_store(registry,source,target,NULL,&error));g_assert_no_error(error);
  g_autofree gchar *loaded=cwc_availability_target_read(registry,source,NULL,&error);g_assert_no_error(error);g_assert_cmpstr(loaded,==,target->collection);
  g_autoptr(GSubprocessLauncher) launcher=g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE|G_SUBPROCESS_FLAGS_STDERR_PIPE);g_subprocess_launcher_setenv(launcher,"CWC_TEST_TARGET_UID",e_source_get_uid(source),TRUE);g_subprocess_launcher_setenv(launcher,"CWC_TEST_TARGET_URL",target->collection,TRUE);g_autofree gchar *binary=g_file_read_link("/proc/self/exe",&error);g_assert_no_error(error);g_autoptr(GSubprocess) child=g_subprocess_launcher_spawn(launcher,&error,binary,"-p","/availability-remote/target-child",NULL);g_assert_no_error(error);g_autofree gchar *out=NULL,*err=NULL;g_assert_true(g_subprocess_communicate_utf8(child,NULL,NULL,&out,&err,&error));g_assert_no_error(error);if(!g_subprocess_get_successful(child)) g_test_message("Target child: %s %s",out,err);g_assert_true(g_subprocess_get_successful(child));
  g_autoptr(CwcAvailabilityRemote) base=cwc_availability_connection_context(registry,source,NULL,&error);g_assert_no_error(error);
  g_autofree gchar *hash=g_compute_checksum_for_string(G_CHECKSUM_SHA256,e_source_get_uid(source),-1),*name=g_strconcat(base->binding,".ini.target",NULL),*path=g_build_filename(g_get_user_cache_dir(),"clock-with-caldav","availability-v1",hash,name,NULL);GStatBuf st;g_assert_cmpint(g_stat(path,&st),==,0);g_assert_cmpuint(st.st_mode & 0777,==,0600);
  g_autofree gchar *good=NULL;g_assert_true(g_file_get_contents(path,&good,NULL,&error));g_assert_no_error(error);
  g_autoptr(GKeyFile) file=g_key_file_new();g_assert_true(g_key_file_load_from_data(file,good,-1,G_KEY_FILE_NONE,&error));g_assert_no_error(error);g_key_file_set_string(file,"Target","url","https://foreign.invalid/availability/");g_autofree gchar *bad=g_key_file_to_data(file,NULL,NULL);g_assert_true(g_file_set_contents(path,bad,-1,&error));g_assert_no_error(error);g_assert_null(cwc_availability_target_read(registry,source,NULL,&error));g_assert_nonnull(error);g_clear_error(&error);g_assert_true(g_file_set_contents(path,good,-1,&error));g_assert_no_error(error);
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);e_source_authentication_set_user(auth,"different-user");g_assert_null(cwc_availability_target_read(registry,source,NULL,&error));g_assert_nonnull(error);g_clear_error(&error);e_source_authentication_set_user(auth,NULL);
  g_autoptr(GCancellable) cancel=g_cancellable_new();g_cancellable_cancel(cancel);g_assert_false(cwc_availability_target_store(registry,source,target,cancel,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_clear_error(&error);
  g_assert_true(cwc_availability_cache_forget(e_source_get_uid(source),NULL,&error));g_assert_no_error(error);g_assert_false(g_file_test(path,G_FILE_TEST_EXISTS));g_assert_null(cwc_availability_target_read(registry,source,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND);g_clear_error(&error);remove_source(registry,source);
}
void availability_resources_register(void) {g_test_add_func("/availability-remote/target-child",target_child);g_test_add_func("/availability-remote/target-roundtrip",target_roundtrip);g_test_add_func("/availability-remote/cache-child",cache_child);g_test_add_func("/availability-remote/cache-roundtrip",cache_roundtrip);g_test_add_func("/availability-remote/resources",resources);g_test_add_func("/availability-remote/property-locking",property_protocol);g_test_add_func("/availability-remote/pending-child",queue_child);g_test_add_func("/availability-remote/pending-roundtrip",queue_roundtrip);g_test_add_func("/availability-remote/pending-replay",queue_replay);g_test_add_func("/availability-remote/pending-property",queue_property);}
#ifdef CWC_AVAIL_UI
#include "screenshot.h"
#include "scheduling-server.h"
#include <gio/gunixsocketaddress.h>
#include "app/pending.h"
#include "app/availability-review.h"
#include "app/editor.h"
#include "app/availability.h"
#include "app/accounts.h"
static GtkWidget *find_widget(GtkWidget *root,const gchar *name) {
  if(!g_strcmp0(gtk_widget_get_name(root),name)) return root;
  if(!GTK_IS_CONTAINER(root)) return NULL;
  GList *children=gtk_container_get_children(GTK_CONTAINER(root));GtkWidget *found=NULL;
  for(GList *i=children;i && !found;i=i->next) found=find_widget(i->data,name);
  g_list_free(children);return found;
}
static GtkWidget *find_window(const gchar *name) {
  GList *windows=gtk_window_list_toplevels();GtkWidget *found=NULL;
  for(GList *i=windows;i;i=i->next) if(!g_strcmp0(gtk_widget_get_name(i->data),name)) found=i->data;
  g_list_free(windows);return found;
}
static void pump(void) {for(guint i=0;i<64 && g_main_context_iteration(NULL,FALSE);i++);}
static void wait_ready(GtkWidget *dialog) {
  gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(!gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY))) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}pump();
}
static gchar *view_text(GtkWidget *view) {GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));GtkTextIter a,b;gtk_text_buffer_get_bounds(buffer,&a,&b);return gtk_text_buffer_get_text(buffer,&a,&b,FALSE);}
typedef struct {Server *server;gchar *path,*wire;gboolean changed;} Confirmation;
static gboolean confirm(gpointer data) {
  Confirmation *c=data;GList *windows=gtk_window_list_toplevels();gboolean found=FALSE;
  for(GList *i=windows;i;i=i->next) if(GTK_IS_MESSAGE_DIALOG(i->data)) {
    if(c && c->wire && !c->changed) {external(c->server,c->path,c->wire);c->changed=TRUE;}
    gtk_dialog_response(GTK_DIALOG(i->data),GTK_RESPONSE_OK);found=TRUE;break;
  }
  g_list_free(windows);return found ? G_SOURCE_REMOVE:G_SOURCE_CONTINUE;
}
static void queue_ui(void) {
  Server server={0};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Availability UI",server.url);g_autoptr(CwcAvailabilityRemote) remote=property_load(registry,source);g_autoptr(ICalComponent) calendar=queue_calendar();title(calendar,"Original availability");g_autofree gchar *target=cwc_availability_resource_target(remote,&error);g_assert_no_error(error);g_autoptr(CwcAvailabilityWrite) created=cwc_availability_resource_write(registry,source,remote,target,NULL,calendar,NULL,&error);g_assert_no_error(error);g_assert_true(created->verified);
  title(calendar,"Pending availability ✓");g_autoptr(CwcPending) p=cwc_availability_pending_new(registry,source,remote,created->current,FALSE,calendar,&error);g_assert_no_error(error);p->blocked=TRUE;g_assert_true(cwc_outbox_store(NULL,p,&error));g_assert_no_error(error);
  g_autoptr(ICalComponent) changed=cwc_component_clone(calendar);title(changed,"External availability");g_autofree gchar *wire=cwc_component_serialize(changed);const gchar *path=strstr(target,"/calendar/");external(&server,path,wire);
  GtkWidget *global=cwc_pending_open(NULL,NULL,NULL,NULL);gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;GtkWidget *list=find_widget(global,"pending-list");GtkListBoxRow *row=NULL;
  while(!(row=gtk_list_box_get_row_at_index(GTK_LIST_BOX(list),0))) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}gtk_list_box_select_row(GTK_LIST_BOX(list),row);gtk_dialog_response(GTK_DIALOG(global),1002);
  GtkWidget *dialog=NULL;while(!(dialog=find_window("availability-review"))) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}wait_ready(dialog);
  g_autofree gchar *original=view_text(find_widget(dialog,"availability-review-original")),*draft=view_text(find_widget(dialog,"availability-review-draft")),*current=view_text(find_widget(dialog,"availability-review-current"));g_assert_nonnull(strstr(original,"Original availability"));g_assert_nonnull(strstr(draft,"Pending availability"));g_assert_nonnull(strstr(current,"External availability"));
  const gchar *artifacts=g_getenv("CWC_TEST_ARTIFACT_DIR");if(artifacts) {
    for(guint i=0;i<20;i++) {pump();g_usleep(10000);}GdkWindow *surface=gtk_widget_get_window(dialog);g_autoptr(GdkPixbuf) image=cwc_test_pixbuf_from_window(surface,0,0,gtk_widget_get_allocated_width(dialog),gtk_widget_get_allocated_height(dialog));g_assert_nonnull(image);g_autofree gchar *filename=g_build_filename(artifacts,g_getenv("CWC_TEST_LOCALEDIR") ? "availability-review-zh.png":"availability-review.png",NULL);g_assert_true(gdk_pixbuf_save(image,filename,"png",&error,NULL));g_assert_no_error(error);
  }
  title(changed,"Changed during confirmation");g_autofree gchar *raced_wire=cwc_component_serialize(changed);Confirmation race={&server,(gchar *)path,raced_wire,FALSE};guint before=writes(&server);g_timeout_add(10,confirm,&race);gtk_button_clicked(GTK_BUTTON(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY)));wait_ready(dialog);g_assert_true(race.changed);g_assert_cmpuint(writes(&server),==,before);g_autoptr(CwcPending) pending=read_pending(NULL,p->id);g_assert_true(pending->blocked);
  g_timeout_add(10,confirm,NULL);gtk_button_clicked(GTK_BUTTON(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY)));
  g_autofree gchar *outbox_path=g_build_filename(g_get_user_data_dir(),"clock-with-caldav","outbox",NULL),*file=g_strdup_printf("%s/%s.ini",outbox_path,p->id);until=g_get_monotonic_time()+10*G_USEC_PER_SEC;while(g_file_test(file,G_FILE_TEST_EXISTS)) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}pump();g_autoptr(CwcAvailabilityResource) saved=read_resource(registry,source,remote,target);g_assert_true(cwc_component_content_equal(saved->calendar,calendar));gtk_widget_destroy(dialog);gtk_widget_destroy(global);pump();
  title(calendar,"Retained while closing");g_autoptr(CwcPending) closing=cwc_availability_pending_new(registry,source,remote,saved,FALSE,calendar,&error);g_assert_no_error(error);closing->blocked=TRUE;g_assert_true(cwc_outbox_store(NULL,closing,&error));g_assert_no_error(error);GtkWidget *parent=gtk_window_new(GTK_WINDOW_TOPLEVEL);g_assert_nonnull(cwc_editor_open_pending(GTK_WINDOW(parent),NULL,closing->id,NULL,NULL));gtk_widget_destroy(parent);until=g_get_monotonic_time()+5*G_USEC_PER_SEC;
  for(;;) {pump();g_autoptr(CwcOutboxLease) lease=cwc_outbox_claim(NULL,closing->id,&error);if(lease) break;g_assert_error(error,G_IO_ERROR,G_IO_ERROR_BUSY);g_clear_error(&error);g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}
  g_autoptr(CwcPending) retained=read_pending(NULL,closing->id);g_assert_true(cwc_component_content_equal(retained->resource,calendar));g_assert_true(cwc_outbox_remove(NULL,closing->id,retained->generation,&error));g_assert_no_error(error);remove_source(registry,source);stop_server(&server);
}
static void queue_ui_wrong_type(void) {
  g_autoptr(CwcPending) p=g_new0(CwcPending,1);p->calendar_uid=g_strdup("event-source");p->create=TRUE;p->scope=E_CAL_OBJ_MOD_ALL;
  p->draft=i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:event-not-availability\r\nDTSTART:20300101T090000Z\r\nDTEND:20300101T100000Z\r\nSUMMARY:Event\r\nEND:VEVENT\r\n");
  g_autoptr(GError) error=NULL;g_assert_true(cwc_outbox_store(NULL,p,&error));g_assert_no_error(error);
  GtkWidget *dialog=cwc_availability_review_open(NULL,p->id,p->generation);gint64 until=g_get_monotonic_time()+5*G_USEC_PER_SEC;
  while(!gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),1001))) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}
  g_assert_false(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY)));gtk_widget_destroy(dialog);pump();
  g_assert_true(cwc_outbox_remove(NULL,p->id,p->generation,&error));g_assert_no_error(error);
}

static void manager_ready(GtkWidget *dialog) {
  GtkWidget *load=find_widget(dialog,"availability-load");g_assert_nonnull(load);gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(!gtk_widget_get_sensitive(load)) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}pump();
}
static void fill_entry(GtkWidget *dialog,const gchar *name,const gchar *value) {GtkWidget *entry=find_widget(dialog,name);g_assert_nonnull(entry);gtk_entry_set_text(GTK_ENTRY(entry),value);}
static void click(GtkWidget *dialog,const gchar *name) {GtkWidget *button=find_widget(dialog,name);g_assert_nonnull(button);g_assert_true(gtk_widget_is_sensitive(button));gtk_button_clicked(GTK_BUTTON(button));}
static void edit_text(GtkWidget *dialog,ICalComponent *calendar) {g_autofree gchar *wire=cwc_component_serialize(calendar);gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(find_widget(dialog,"availability-editor"))),wire,-1);}
static gboolean cancel_confirm(gpointer unused G_GNUC_UNUSED) {
  GList *windows=gtk_window_list_toplevels();gboolean found=FALSE;
  for(GList *i=windows;i;i=i->next) if(GTK_IS_MESSAGE_DIALOG(i->data)) {gtk_dialog_response(GTK_DIALOG(i->data),GTK_RESPONSE_CANCEL);found=TRUE;break;}
  g_list_free(windows);return found ? G_SOURCE_REMOVE:G_SOURCE_CONTINUE;
}
static void manager_screenshot(GtkWidget *dialog,const gchar *name) {
  const gchar *artifacts=g_getenv("CWC_TEST_ARTIFACT_DIR");if(!artifacts) return;
  for(guint i=0;i<20;i++) {pump();g_usleep(10000);}
  g_autoptr(GError) error=NULL;g_autoptr(GdkPixbuf) image=cwc_test_pixbuf_from_window(gtk_widget_get_window(dialog),0,0,gtk_widget_get_allocated_width(dialog),gtk_widget_get_allocated_height(dialog));g_assert_nonnull(image);
  g_autofree gchar *file=g_strdup_printf("%s/%s%s.png",artifacts,name,g_getenv("CWC_TEST_LOCALEDIR") ? "-zh":"");g_assert_true(gdk_pixbuf_save(image,file,"png",&error,NULL));g_assert_no_error(error);
}
static void manager_template(GtkWidget *dialog) {
  fill_entry(dialog,"availability-zone","America/New_York");fill_entry(dialog,"availability-date","2030-01-01");fill_entry(dialog,"availability-summary","Working availability ✓");click(dialog,"availability-template");
}
static void manager_workflow(void) {
  Server server={.scheduling=TRUE};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Availability account UI",server.url);
  GtkWidget *accounts=cwc_accounts_open(NULL,NULL,NULL);gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(!gtk_widget_get_sensitive(accounts)) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}
  GtkWidget *list=find_widget(accounts,"accounts-list");GList *rows=gtk_container_get_children(GTK_CONTAINER(list));GtkListBoxRow *selected_row=NULL;
  for(GList *i=rows;i;i=i->next) {ESource *candidate=g_object_get_data(G_OBJECT(i->data),"source");if(candidate && e_source_equal(candidate,source)) selected_row=i->data;}g_list_free(rows);g_assert_nonnull(selected_row);gtk_list_box_select_row(GTK_LIST_BOX(list),selected_row);click(accounts,"accounts-availability");
  GtkWidget *dialog=find_window("availability-manager");g_assert_nonnull(dialog);manager_ready(dialog);g_assert_false(gtk_widget_get_sensitive(accounts));g_assert_true(gtk_text_view_get_editable(GTK_TEXT_VIEW(find_widget(dialog,"availability-editor"))));
  fill_entry(dialog,"availability-from","27:00");click(dialog,"availability-template");g_assert_false(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY)));fill_entry(dialog,"availability-from","09:00");manager_template(dialog);
  GtkWidget *book=gtk_widget_get_parent(gtk_widget_get_parent(find_widget(dialog,"availability-editor")));g_assert_true(GTK_IS_NOTEBOOK(book));gtk_notebook_set_current_page(GTK_NOTEBOOK(book),1);manager_screenshot(dialog,"availability-template");
  fill_entry(dialog,"availability-preview-date","invalid");click(dialog,"availability-preview-button");manager_ready(dialog);g_assert_true(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY)));g_autofree gchar *invalid_preview=view_text(find_widget(dialog,"availability-preview"));g_assert_cmpstr(invalid_preview,==,"");
  fill_entry(dialog,"availability-preview-date","2030-01-07");gtk_notebook_set_current_page(GTK_NOTEBOOK(book),2);click(dialog,"availability-preview-button");manager_ready(dialog);g_autofree gchar *periods=view_text(find_widget(dialog,"availability-preview"));g_assert_nonnull(strstr(periods,"2030-01-07 14:00"));g_assert_nonnull(strstr(periods,"2030-01-07 22:00"));manager_screenshot(dialog,"availability-preview");
  gtk_notebook_set_current_page(GTK_NOTEBOOK(book),0);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);manager_ready(dialog);g_autoptr(CwcAvailabilityRemote) stored=property_load(registry,source);g_assert_nonnull(stored->calendar);g_assert_false(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY)));
  g_autoptr(ICalComponent) updated=cwc_component_clone(stored->calendar);title(updated,"Offline availability draft");g_autoptr(ICalProperty) x=i_cal_property_new_from_string("X-CWC-MANAGER;X-PARAM=keep:opaque");i_cal_component_add_property(updated,x);edit_text(dialog,updated);
  guint before=writes(&server);g_timeout_add(10,cancel_confirm,NULL);gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice")),1);g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice"))),==,0);g_assert_true(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY)));
  fill_entry(dialog,"availability-collection","https://other.invalid/cal/");g_assert_false(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY)));fill_entry(dialog,"availability-collection",server.url);
  mode(&server,UNAVAILABLE);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);manager_ready(dialog);g_assert_cmpuint(writes(&server),==,before);g_assert_true(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),1003)));g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(find_widget(dialog,"availability-editor"))));manager_screenshot(dialog,"availability-pending");
  g_autoptr(GPtrArray) pending=cwc_outbox_list(NULL,&error);g_assert_no_error(error);g_assert_cmpuint(pending->len,==,1);CwcPending *queued=pending->pdata[0];g_assert_nonnull(queued->availability);g_assert_true(cwc_component_content_equal(queued->resource,updated));gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);pump();g_assert_true(gtk_widget_get_sensitive(accounts));
  mode(&server,NORMAL);queued->retry_at=0;g_assert_true(cwc_outbox_store(NULL,queued,&error));g_assert_no_error(error);CwcReplayResult result=batch(registry,NULL);g_assert_cmpuint(result.completed,==,1);g_autoptr(CwcAvailabilityRemote) synced=property_load(registry,source);g_assert_true(cwc_component_content_equal(synced->calendar,updated));
  click(accounts,"accounts-availability");dialog=find_window("availability-manager");manager_ready(dialog);before=writes(&server);g_timeout_add(10,cancel_confirm,NULL);gtk_dialog_response(GTK_DIALOG(dialog),1002);g_assert_cmpuint(writes(&server),==,before);g_timeout_add(10,confirm,NULL);gtk_dialog_response(GTK_DIALOG(dialog),1002);manager_ready(dialog);g_autoptr(CwcAvailabilityRemote) deleted=property_load(registry,source);g_assert_false(deleted->present);
  permissions(&server,FALSE,TRUE,TRUE);click(dialog,"availability-load");manager_ready(dialog);g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(find_widget(dialog,"availability-editor"))));g_assert_false(gtk_widget_is_sensitive(find_widget(dialog,"availability-template")));gtk_widget_destroy(dialog);gtk_widget_destroy(accounts);pump();remove_source(registry,source);stop_server(&server);
}
static void manager_resources(void) {
  Server server={0};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Resource manager UI",server.url);
  GtkWidget *dialog=cwc_availability_open(NULL,e_source_get_uid(source),server.url);manager_ready(dialog);g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(find_widget(dialog,"availability-editor"))));gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice")),1);manager_template(dialog);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);manager_ready(dialog);g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice"))),==,2);
  g_autoptr(CwcAvailabilityRemote) remote=property_load(registry,source);g_autoptr(GPtrArray) resources=cwc_availability_resources(registry,source,remote,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(resources->len,==,1);CwcAvailabilityResource *original=resources->pdata[0];g_autofree gchar *uid=g_strdup(original->uid);
  g_autoptr(ICalComponent) draft=cwc_component_clone(original->calendar);title(draft,"Conflicting resource draft");edit_text(dialog,draft);g_autoptr(ICalComponent) external_calendar=cwc_component_clone(original->calendar);title(external_calendar,"External version");g_autofree gchar *wire=cwc_component_serialize(external_calendar);external(&server,strstr(original->href,"/calendar/"),wire);guint before=writes(&server);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);manager_ready(dialog);g_assert_cmpuint(writes(&server),==,before);g_assert_true(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),1003)));
  g_autoptr(GPtrArray) pending=cwc_outbox_list(NULL,&error);g_assert_no_error(error);g_assert_cmpuint(pending->len,==,1);CwcPending *queued=pending->pdata[0];g_assert_true(queued->blocked);g_assert_true(cwc_component_content_equal(queued->resource,draft));g_assert_true(cwc_outbox_remove(NULL,queued->id,queued->generation,&error));g_assert_no_error(error);click(dialog,"availability-load");manager_ready(dialog);gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice")),2);
  g_timeout_add(10,confirm,NULL);manager_template(dialog);g_autofree gchar *prepared=view_text(find_widget(dialog,"availability-editor"));g_assert_nonnull(strstr(prepared,uid));gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);manager_ready(dialog);g_autoptr(CwcAvailabilityResource) replaced=read_resource(registry,source,remote,original->href);g_assert_cmpstr(replaced->uid,==,uid);
  g_timeout_add(10,confirm,NULL);gtk_dialog_response(GTK_DIALOG(dialog),1002);manager_ready(dialog);g_autoptr(GPtrArray) empty=cwc_availability_resources(registry,source,remote,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(empty->len,==,0);
  fill_entry(dialog,"availability-from","22:00");fill_entry(dialog,"availability-to","06:00");gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(find_widget(dialog,"availability-overnight")),TRUE);manager_template(dialog);g_autofree gchar *overnight=view_text(find_widget(dialog,"availability-editor"));g_assert_nonnull(strstr(overnight,"20300101T220000"));g_assert_nonnull(strstr(overnight,"20300102T060000"));g_timeout_add(10,cancel_confirm,NULL);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);g_assert_true(gtk_widget_get_visible(dialog));g_timeout_add(10,confirm,NULL);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);pump();remove_source(registry,source);stop_server(&server);
}

typedef struct {guint phase;gboolean cancel,saw_invalid;GtkWidget *retained;} DetailsProbe;
static gboolean details_probe(gpointer data) {
  DetailsProbe *probe=data;GtkWidget *dialog=find_window("availability-details");if(!dialog) return G_SOURCE_CONTINUE;
  if(probe->phase==0) {
    fill_entry(dialog,"availability-details-title","Edited profile ✓");fill_entry(dialog,"availability-details-location","Office <&>");gtk_spin_button_set_value(GTK_SPIN_BUTTON(find_widget(dialog,"availability-details-priority")),2);fill_entry(dialog,"availability-details-busy","BUSY-TENTATIVE");
    if(probe->cancel) {probe->retained=g_object_ref(find_widget(dialog,"availability-details-component"));gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);return G_SOURCE_REMOVE;}
    click(dialog,"availability-details-add");g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(find_widget(dialog,"availability-details-component"))),==,2);g_timeout_add(10,confirm,NULL);click(dialog,"availability-details-remove");g_assert_cmpint(gtk_tree_model_iter_n_children(gtk_combo_box_get_model(GTK_COMBO_BOX(find_widget(dialog,"availability-details-component"))),NULL),==,2);
    gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-details-component")),1);fill_entry(dialog,"availability-details-title","Edited available period");fill_entry(dialog,"availability-details-start","2030-02-30 10:00:00");
    gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-details-component")),0);g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(find_widget(dialog,"availability-details-component"))),==,1);g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(find_widget(dialog,"availability-details-status"))),!=,"");
    probe->phase=1;gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);return G_SOURCE_CONTINUE;
  }
  probe->saw_invalid=TRUE;g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(find_widget(dialog,"availability-details-status"))),!=,"");fill_entry(dialog,"availability-details-start","2030-01-07 10:00:00");fill_entry(dialog,"availability-details-end","2030-01-07 12:00:00");fill_entry(dialog,"availability-details-rule","FREQ=DAILY;COUNT=2");manager_screenshot(dialog,"availability-details");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);return G_SOURCE_REMOVE;
}
static void manager_details(void) {
  Server server={.scheduling=TRUE};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Availability details",server.url);
  GtkWidget *dialog=cwc_availability_open(NULL,e_source_get_uid(source),server.url);manager_ready(dialog);g_autoptr(ICalComponent) calendar=queue_calendar(),top=i_cal_component_get_first_component(calendar,I_CAL_VAVAILABILITY_COMPONENT);g_autoptr(ICalProperty) keep=i_cal_property_new_from_string("X-DETAILS;X-KEEP=opaque:roundtrip");i_cal_component_add_property(top,keep);edit_text(dialog,calendar);g_autofree gchar *before=view_text(find_widget(dialog,"availability-editor"));guint before_writes=writes(&server);
  DetailsProbe cancel={.cancel=TRUE};g_timeout_add(10,details_probe,&cancel);click(dialog,"availability-details-open");g_autofree gchar *unchanged=view_text(find_widget(dialog,"availability-editor"));g_assert_cmpstr(unchanged,==,before);g_assert_cmpuint(writes(&server),==,before_writes);g_signal_emit_by_name(cancel.retained,"changed");g_clear_object(&cancel.retained);
  DetailsProbe apply={0};g_timeout_add(10,details_probe,&apply);click(dialog,"availability-details-open");g_assert_true(apply.saw_invalid);g_autofree gchar *updated=view_text(find_widget(dialog,"availability-editor"));g_assert_nonnull(strstr(updated,"Edited profile"));g_assert_nonnull(strstr(updated,"Edited available period"));g_assert_nonnull(strstr(updated,"X-DETAILS;X-KEEP=opaque:roundtrip"));g_assert_nonnull(strstr(updated,"FREQ=DAILY;COUNT=2"));g_assert_nonnull(strstr(updated,"20300107T100000Z"));g_assert_cmpuint(writes(&server),==,before_writes);
  gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);manager_ready(dialog);g_autoptr(CwcAvailabilityRemote) current=property_load(registry,source);g_assert_true(current->present);g_assert_nonnull(strstr(current->text,"Edited available period"));g_autoptr(ICalComponent) saved=i_cal_component_get_first_component(current->calendar,I_CAL_VAVAILABILITY_COMPONENT);g_assert_cmpstr(i_cal_component_get_uid(saved),==,i_cal_component_get_uid(top));gtk_widget_destroy(dialog);pump();remove_source(registry,source);stop_server(&server);
}
typedef struct {guint phase;gboolean cancel,saw_pending;} DatesProbe;
static gboolean dates_probe(gpointer data) {
  DatesProbe *probe=data;GtkWidget *dialog=find_window("availability-dates");if(!dialog) return G_SOURCE_CONTINUE;
  if(probe->cancel) {fill_entry(dialog,"availability-dates-start","2030-01-11 09:00:00");click(dialog,"availability-dates-replace");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);return G_SOURCE_REMOVE;}
  if(!probe->phase) {fill_entry(dialog,"availability-dates-start","2030-02-30 09:00:00");click(dialog,"availability-dates-add");g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(find_widget(dialog,"availability-dates-status"))),!=,"");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);probe->phase++;return G_SOURCE_CONTINUE;}
  probe->saw_pending=TRUE;g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(find_widget(dialog,"availability-dates-status"))),==,g_dgettext(GETTEXT_PACKAGE,"Add or replace the edited date before applying the list"));fill_entry(dialog,"availability-dates-start","2030-01-11 09:00:00");click(dialog,"availability-dates-replace");
  gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-dates-kind")),1);fill_entry(dialog,"availability-dates-start","2030-01-14 09:00:00");click(dialog,"availability-dates-add");gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-dates-kind")),3);fill_entry(dialog,"availability-dates-start","2030-01-08 09:00:00");fill_entry(dialog,"availability-dates-duration","PT2H");click(dialog,"availability-dates-add");gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-dates-kind")),2);fill_entry(dialog,"availability-dates-start","2030-01-09 09:00:00");fill_entry(dialog,"availability-dates-end","2030-01-09 10:30:00");click(dialog,"availability-dates-add");
  gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-dates-kind")),0);fill_entry(dialog,"availability-dates-start","2030-01-12 09:00:00");click(dialog,"availability-dates-add");click(dialog,"availability-dates-remove");g_assert_cmpint(gtk_tree_model_iter_n_children(gtk_combo_box_get_model(GTK_COMBO_BOX(find_widget(dialog,"availability-dates-rows"))),NULL),==,4);manager_screenshot(dialog,"availability-dates");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);return G_SOURCE_REMOVE;
}
static gboolean exception_probe(gpointer data G_GNUC_UNUSED) {GtkWidget *dialog=find_window("availability-exception");if(!dialog) return G_SOURCE_CONTINUE;fill_entry(dialog,"availability-exception-date","2030-01-14 09:00:00");manager_screenshot(dialog,"availability-exception");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);return G_SOURCE_REMOVE;}
static gboolean dates_details_probe(gpointer data G_GNUC_UNUSED) {
  GtkWidget *dialog=find_window("availability-details");if(!dialog) return G_SOURCE_CONTINUE;gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-details-component")),1);DatesProbe cancel={.cancel=TRUE};g_timeout_add(10,dates_probe,&cancel);click(dialog,"availability-details-dates");DatesProbe apply={0};g_timeout_add(10,dates_probe,&apply);click(dialog,"availability-details-dates");g_assert_true(apply.saw_pending);g_timeout_add(10,exception_probe,NULL);click(dialog,"availability-details-exception");g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(find_widget(dialog,"availability-details-component"))),==,2);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(find_widget(dialog,"availability-details-recurrence"))),==,"2030-01-14 09:00:00");fill_entry(dialog,"availability-details-start","2030-01-16 10:00:00");fill_entry(dialog,"availability-details-end","2030-01-16 11:00:00");fill_entry(dialog,"availability-details-recurrence-range","THISANDFUTURE");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);return G_SOURCE_REMOVE;
}
static void manager_dates(void) {
  Server server={.scheduling=TRUE};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);const gchar *real=g_getenv("CWC_TEST_AVAIL_URL");g_autoptr(ESource) source=real ? cwc_calendar_create_dav(registry,"Availability recurrence dates",real,g_getenv("CWC_TEST_AVAIL_USER"),g_getenv("CWC_TEST_AVAIL_PASSWORD"),NULL,&error):fixture_source(registry,"Availability recurrence dates",server.url);g_assert_no_error(error);g_autoptr(CwcAvailabilityRemote) original=property_load(registry,source);GtkWidget *dialog=cwc_availability_open(NULL,e_source_get_uid(source),real ?: server.url);manager_ready(dialog);g_autoptr(ICalComponent) calendar=queue_calendar(),profile=i_cal_component_get_first_component(calendar,I_CAL_VAVAILABILITY_COMPONENT),child=i_cal_component_get_first_component(profile,I_CAL_XAVAILABLE_COMPONENT);g_autoptr(ICalProperty) extra=i_cal_property_new_from_string("RDATE;X-KEEP=opaque:20300110T090000Z");i_cal_component_add_property(child,extra);edit_text(dialog,calendar);guint before=writes(&server);g_timeout_add(10,dates_details_probe,NULL);click(dialog,"availability-details-open");g_autofree gchar *updated=view_text(find_widget(dialog,"availability-editor"));g_assert_nonnull(strstr(updated,"X-KEEP=opaque:20300111T090000Z"));g_assert_nonnull(strstr(updated,"EXDATE:20300114T090000Z"));g_assert_nonnull(strstr(updated,"20300108T090000Z/PT2H"));g_assert_nonnull(strstr(updated,"20300109T090000Z/20300109T103000Z"));g_assert_nonnull(strstr(updated,"RECURRENCE-ID;RANGE=THISANDFUTURE:20300114T090000Z"));g_assert_cmpuint(writes(&server),==,before);g_autoptr(CwcAvailabilityRemote) unchanged=property_load(registry,source);g_assert_cmpstr(unchanged->text,==,original->text);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);manager_ready(dialog);g_autoptr(CwcAvailabilityRemote) stored=property_load(registry,source);g_assert_true(stored->present);g_assert_nonnull(strstr(stored->text,"20300108T090000Z/PT2H"));g_assert_nonnull(strstr(stored->text,"RECURRENCE-ID;RANGE=THISANDFUTURE"));gtk_widget_destroy(dialog);pump();remove_source(registry,source);stop_server(&server);
}
typedef struct {GtkWidget *manager,*retained;gboolean exception;} NestedDates;
static gboolean destroy_nested_dates(gpointer data) {NestedDates *probe=data;GtkWidget *dialog=find_window(probe->exception ? "availability-exception":"availability-dates");if(!dialog) return G_SOURCE_CONTINUE;probe->retained=g_object_ref(find_widget(dialog,probe->exception ? "availability-exception-date":"availability-dates-rows"));gtk_widget_destroy(probe->manager);return G_SOURCE_REMOVE;}
static gboolean open_nested_dates(gpointer data) {NestedDates *probe=data;GtkWidget *dialog=find_window("availability-details");if(!dialog) return G_SOURCE_CONTINUE;gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-details-component")),1);g_timeout_add(10,destroy_nested_dates,probe);click(dialog,probe->exception ? "availability-details-exception":"availability-details-dates");return G_SOURCE_REMOVE;}
static void manager_dates_destroy(void) {
  Server server={.scheduling=TRUE};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Nested recurrence lifetime",server.url);
  for(guint i=0;i<2;i++) {GtkWidget *dialog=cwc_availability_open(NULL,e_source_get_uid(source),server.url);manager_ready(dialog);g_autoptr(ICalComponent) calendar=queue_calendar();edit_text(dialog,calendar);NestedDates probe={.manager=dialog,.exception=i!=0};g_timeout_add(10,open_nested_dates,&probe);click(dialog,"availability-details-open");g_assert_nonnull(probe.retained);g_signal_emit_by_name(probe.retained,"changed");g_object_unref(probe.retained);pump();}remove_source(registry,source);stop_server(&server);
}
typedef struct {GtkWidget *parent,*retained;} DestroyDetails;
static gboolean destroy_details(gpointer data) {
  DestroyDetails *probe=data;GtkWidget *dialog=find_window("availability-details");if(!dialog) return G_SOURCE_CONTINUE;probe->retained=g_object_ref(find_widget(dialog,"availability-details-component"));gtk_widget_destroy(probe->parent);return G_SOURCE_REMOVE;
}
static void manager_details_parent_destroy(void) {
  Server server={.scheduling=TRUE};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Modal lifetime",server.url);GtkWidget *dialog=cwc_availability_open(NULL,e_source_get_uid(source),server.url);manager_ready(dialog);g_autoptr(ICalComponent) calendar=queue_calendar();edit_text(dialog,calendar);DestroyDetails probe={.parent=dialog};g_timeout_add(10,destroy_details,&probe);click(dialog,"availability-details-open");g_assert_nonnull(probe.retained);g_signal_emit_by_name(probe.retained,"changed");g_object_unref(probe.retained);pump();remove_source(registry,source);stop_server(&server);
}
static void manager_buffer_lifetime(void) {
  Server server={.scheduling=TRUE};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Editor lifetime",server.url);
  GtkWidget *dialog=cwc_availability_open(NULL,e_source_get_uid(source),server.url);manager_ready(dialog);g_autoptr(GtkTextBuffer) buffer=g_object_ref(gtk_text_view_get_buffer(GTK_TEXT_VIEW(find_widget(dialog,"availability-editor"))));gtk_widget_destroy(dialog);pump();gtk_text_buffer_set_text(buffer,"Independent retained buffer",-1);pump();remove_source(registry,source);stop_server(&server);
}
static void manager_account_parent_destroy(void) {
  Server server={.scheduling=TRUE};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Account hierarchy lifetime",server.url);
  for(guint phase=0;phase<3;phase++) {
    GtkWidget *parent=gtk_window_new(GTK_WINDOW_TOPLEVEL),*accounts=cwc_accounts_open(GTK_WINDOW(parent),NULL,NULL);gtk_widget_show(parent);
    gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
    while(!gtk_widget_get_sensitive(accounts)) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(1000);}
    GtkWidget *list=find_widget(accounts,"accounts-list");GList *rows=gtk_container_get_children(GTK_CONTAINER(list));GtkListBoxRow *selected_row=NULL;
    for(GList *it=rows;it;it=it->next) {ESource *candidate=g_object_get_data(G_OBJECT(it->data),"source");if(candidate && e_source_equal(candidate,source)) selected_row=it->data;}
    g_list_free(rows);g_assert_nonnull(selected_row);gtk_list_box_select_row(GTK_LIST_BOX(list),selected_row);click(accounts,"accounts-availability");
    GtkWidget *dialog=find_window("availability-manager");g_assert_nonnull(dialog);g_assert_false(gtk_widget_get_sensitive(accounts));
    if(phase) manager_ready(dialog);
    if(phase==2) cwc_availability_check(dialog);
    gpointer live_manager=dialog,live_accounts=accounts;g_object_add_weak_pointer(G_OBJECT(dialog),&live_manager);g_object_add_weak_pointer(G_OBJECT(accounts),&live_accounts);
    gtk_widget_destroy(parent);until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
    while(live_manager || live_accounts) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(1000);}
    g_autoptr(ESource) current=e_source_registry_ref_source(registry,e_source_get_uid(source));g_assert_nonnull(current);g_assert_cmpuint(writes(&server),==,0);
  }
  remove_source(registry,source);stop_server(&server);
}
static void manager_retained_controls(void) {
  Server server={.scheduling=TRUE};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Retained manager controls",server.url);
  GtkWidget *dialog=cwc_availability_open(NULL,e_source_get_uid(source),server.url);manager_ready(dialog);
  const gchar *names[]={"availability-choice","availability-targets","availability-collection","availability-preview-date","availability-preview-button","availability-load","availability-discover","availability-details-open","availability-template","availability-preview-combined","availability-preview-cancel"};
  GPtrArray *widgets=g_ptr_array_new_with_free_func(g_object_unref);
  for(guint i=0;i<G_N_ELEMENTS(names);i++) {GtkWidget *widget=find_widget(dialog,names[i]);g_assert_nonnull(widget);g_ptr_array_add(widgets,g_object_ref(widget));}
  gpointer live=dialog;g_object_add_weak_pointer(G_OBJECT(dialog),&live);gtk_widget_destroy(dialog);
  gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;while(live) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(1000);}
  for(guint i=0;i<widgets->len;i++) {GtkWidget *widget=widgets->pdata[i];g_signal_emit_by_name(widget,GTK_IS_BUTTON(widget) ? "clicked":"changed");pump();}
  g_ptr_array_unref(widgets);remove_source(registry,source);stop_server(&server);
}
static void manager_remembered_target(void) {
  Server server={.scheduling=TRUE};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autofree gchar *home=g_strndup(server.url,strlen(server.url)-strlen("calendar/"));g_autoptr(ESource) source=fixture_source(registry,"Availability target",home);
  GtkWidget *dialog=cwc_availability_open(NULL,e_source_get_uid(source),server.url);manager_ready(dialog);g_assert_true(gtk_text_view_get_editable(GTK_TEXT_VIEW(find_widget(dialog,"availability-editor"))));gtk_widget_destroy(dialog);pump();
  pause_server(&server);dialog=cwc_availability_open(NULL,e_source_get_uid(source),home);manager_ready(dialog);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(find_widget(dialog,"availability-collection"))),==,server.url);g_assert_true(gtk_text_view_get_editable(GTK_TEXT_VIEW(find_widget(dialog,"availability-editor"))));manager_screenshot(dialog,"availability-remembered-offline.png");gtk_widget_destroy(dialog);pump();resume_server(&server);remove_source(registry,source);stop_server(&server);
}
static void manager_sabre(void) {
  const gchar *url=g_getenv("CWC_TEST_AVAIL_URL");if(!url) {g_test_skip("Run with the locked SabreDAV SDK");return;}
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_dav(registry,"SabreDAV availability UI",url,g_getenv("CWC_TEST_AVAIL_USER"),g_getenv("CWC_TEST_AVAIL_PASSWORD"),NULL,&error);g_assert_no_error(error);
  GtkWidget *dialog=cwc_availability_open(NULL,e_source_get_uid(source),url);manager_ready(dialog);g_assert_true(gtk_text_view_get_editable(GTK_TEXT_VIEW(find_widget(dialog,"availability-editor"))));manager_template(dialog);
  g_autofree gchar *draft=view_text(find_widget(dialog,"availability-editor"));click(dialog,"availability-discover");manager_ready(dialog);g_autofree gchar *retained=view_text(find_widget(dialog,"availability-editor"));g_assert_cmpstr(retained,==,draft);
  GtkWidget *targets=find_widget(dialog,"availability-targets");GtkTreeModel *targets_model=gtk_combo_box_get_model(GTK_COMBO_BOX(targets));g_assert_cmpint(gtk_tree_model_iter_n_children(targets_model,NULL),>,0);
  g_timeout_add(10,cancel_confirm,NULL);gtk_combo_box_set_active(GTK_COMBO_BOX(targets),0);g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(targets)),==,-1);g_clear_pointer(&retained,g_free);retained=view_text(find_widget(dialog,"availability-editor"));g_assert_cmpstr(retained,==,draft);
  g_timeout_add(10,confirm,NULL);gtk_combo_box_set_active(GTK_COMBO_BOX(targets),0);manager_ready(dialog);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(find_widget(dialog,"availability-collection"))),==,url);manager_template(dialog);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);manager_ready(dialog);
  g_autoptr(CwcAvailabilityRemote) saved=cwc_availability_remote_load(registry,source,NULL,NULL,&error);g_assert_no_error(error);g_assert_true(saved->present);g_assert_nonnull(saved->calendar);g_assert_false(saved->resource_storage);
  g_autoptr(ICalComponent) updated=cwc_component_clone(saved->calendar);title(updated,"Real provider update ✓");g_autoptr(ICalProperty) custom=i_cal_property_new_from_string("X-CWC-UI;X-KEEP=opaque:roundtrip");i_cal_component_add_property(updated,custom);edit_text(dialog,updated);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);manager_ready(dialog);
  g_autoptr(CwcAvailabilityRemote) current=cwc_availability_remote_load(registry,source,NULL,NULL,&error);g_assert_no_error(error);g_assert_true(cwc_component_content_equal(updated,current->calendar));
  DetailsProbe details={0};g_timeout_add(10,details_probe,&details);click(dialog,"availability-details-open");g_assert_true(details.saw_invalid);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);manager_ready(dialog);g_autoptr(CwcAvailabilityRemote) form_saved=cwc_availability_remote_load(registry,source,NULL,NULL,&error);g_assert_no_error(error);g_assert_true(form_saved->present);g_assert_nonnull(strstr(form_saved->text,"Edited available period"));g_assert_nonnull(strstr(form_saved->text,"X-CWC-UI;X-KEEP=opaque:roundtrip"));
  gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice")),1);g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(find_widget(dialog,"availability-editor"))));g_assert_false(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY)));gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice")),0);
  g_timeout_add(10,confirm,NULL);gtk_dialog_response(GTK_DIALOG(dialog),1002);manager_ready(dialog);g_autoptr(CwcAvailabilityRemote) deleted=cwc_availability_remote_load(registry,source,NULL,NULL,&error);g_assert_no_error(error);g_assert_false(deleted->present);gtk_widget_destroy(dialog);pump();remove_source(registry,source);
}
static void manager_cancel_load(void) {
  GtkWidget *parent=gtk_window_new(GTK_WINDOW_TOPLEVEL),*dialog=cwc_availability_open(GTK_WINDOW(parent),"missing-availability-source","http://127.0.0.1:9/calendar/");
  gpointer live=dialog;g_object_add_weak_pointer(G_OBJECT(dialog),&live);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);gtk_widget_destroy(parent);
  gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;while(live) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}
}

static void wait_editor(GtkWidget *dialog,const gchar *part) {
  gint64 until=g_get_monotonic_time()+15*G_USEC_PER_SEC;
  for(;;) {pump();g_autofree gchar *value=view_text(find_widget(dialog,"availability-editor"));if(strstr(value,part)) break;g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}
}
static void manager_offline_live(void) {
  Server server={.scheduling=TRUE};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Saved availability UI",server.url);g_autoptr(CwcAvailabilityRemote) remote=property_load(registry,source);g_autoptr(ICalComponent) calendar=queue_calendar();title(calendar,"Initial saved resource");g_autofree gchar *target=cwc_availability_resource_target(remote,&error);g_assert_no_error(error);g_autoptr(CwcAvailabilityWrite) created=cwc_availability_resource_write(registry,source,remote,target,NULL,calendar,NULL,&error);g_assert_no_error(error);g_assert_true(created->verified);
  GtkWidget *dialog=cwc_availability_open(NULL,e_source_get_uid(source),server.url);manager_ready(dialog);gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice")),2);wait_editor(dialog,"Initial saved resource");gtk_widget_destroy(dialog);pump();
  pause_server(&server);
  g_autofree gchar *outbox=g_build_filename(g_get_user_data_dir(),"clock-with-caldav","outbox",NULL),*backup=g_strconcat(outbox,"-monitor-backup",NULL);g_assert_cmpint(g_rename(outbox,backup),==,0);g_assert_true(g_file_set_contents(outbox,"blocked monitor",-1,&error));g_assert_no_error(error);
  dialog=cwc_availability_open(NULL,e_source_get_uid(source),server.url);g_assert_cmpint(g_unlink(outbox),==,0);g_assert_cmpint(g_rename(backup,outbox),==,0);manager_ready(dialog);gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice")),2);wait_editor(dialog,"Initial saved resource");g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(find_widget(dialog,"availability-status"))),!=,g_dgettext(GETTEXT_PACKAGE,"Ready"));manager_screenshot(dialog,"availability-offline-copy");
  title(calendar,"Edited from an offline copy");edit_text(dialog,calendar);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);manager_ready(dialog);g_assert_true(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),1003)));g_autoptr(GPtrArray) pending=cwc_outbox_list(NULL,&error);g_assert_no_error(error);g_assert_cmpuint(pending->len,==,1);CwcPending *queued=pending->pdata[0];g_assert_cmpstr(queued->revision,==,created->current->etag);
  resume_server(&server);queued->retry_at=0;g_assert_true(cwc_outbox_store(NULL,queued,&error));g_assert_no_error(error);CwcReplayResult replayed=batch(registry,NULL);g_assert_cmpuint(replayed.completed,==,1);
  gint64 until=g_get_monotonic_time()+15*G_USEC_PER_SEC;while(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),1003))) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}wait_editor(dialog,"Edited from an offline copy");while(!gtk_text_view_get_editable(GTK_TEXT_VIEW(find_widget(dialog,"availability-editor")))) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}
  title(calendar,"External availability update");g_autofree gchar *wire=cwc_component_serialize(calendar);external(&server,strstr(target,"/calendar/"),wire);cwc_availability_check(dialog);wait_editor(dialog,"External availability update");
  g_autoptr(ICalComponent) draft=cwc_component_clone(calendar);title(draft,"Preserved local availability draft");edit_text(dialog,draft);title(calendar,"Concurrent server availability");g_clear_pointer(&wire,g_free);wire=cwc_component_serialize(calendar);external(&server,strstr(target,"/calendar/"),wire);cwc_availability_check(dialog);
  const gchar *message=g_dgettext(GETTEXT_PACKAGE,"Server availability changed. Your draft and original version are preserved.");until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(g_strcmp0(gtk_label_get_text(GTK_LABEL(find_widget(dialog,"availability-status"))),message)) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}wait_editor(dialog,"Preserved local availability draft");guint before=writes(&server);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);manager_ready(dialog);g_assert_cmpuint(writes(&server),==,before);g_clear_pointer(&pending,g_ptr_array_unref);pending=cwc_outbox_list(NULL,&error);g_assert_no_error(error);g_assert_cmpuint(pending->len,==,1);g_assert_true(((CwcPending *)pending->pdata[0])->blocked);gtk_widget_destroy(dialog);pump();CwcPending *conflict=pending->pdata[0];g_assert_true(cwc_outbox_remove(NULL,conflict->id,conflict->generation,&error));g_assert_no_error(error);
  dialog=cwc_availability_open(NULL,e_source_get_uid(source),server.url);manager_ready(dialog);gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice")),2);wait_editor(dialog,"Concurrent server availability");g_mutex_lock(&server.mutex);g_hash_table_remove_all(server.entries);g_mutex_unlock(&server.mutex);cwc_availability_check(dialog);until=g_get_monotonic_time()+10*G_USEC_PER_SEC;while(gtk_combo_box_get_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice")))!=1) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}g_autofree gchar *empty=view_text(find_widget(dialog,"availability-editor"));g_assert_cmpstr(empty,==,"");gpointer live=dialog;g_object_add_weak_pointer(G_OBJECT(dialog),&live);cwc_availability_check(dialog);gtk_widget_destroy(dialog);until=g_get_monotonic_time()+10*G_USEC_PER_SEC;while(live) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}remove_source(registry,source);stop_server(&server);
}

static void wait_editable(GtkWidget *dialog,gboolean editable) {
  gint64 until=g_get_monotonic_time()+15*G_USEC_PER_SEC;
  while(gtk_text_view_get_editable(GTK_TEXT_VIEW(find_widget(dialog,"availability-editor")))!=editable) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}
}
static void manager_source_changes(void) {
  Server server={.scheduling=TRUE};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Availability identity changes",server.url);
  GtkWidget *dialog=cwc_availability_open(NULL,e_source_get_uid(source),server.url);manager_ready(dialog);manager_template(dialog);g_autofree gchar *draft=view_text(find_widget(dialog,"availability-editor"));guint before=writes(&server);
  g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(source));ESourceAuthentication *auth=e_source_get_extension(registered,E_SOURCE_EXTENSION_AUTHENTICATION);e_source_authentication_set_user(auth,"changed-availability-user");g_assert_true(e_source_write_sync(registered,NULL,&error));g_assert_no_error(error);wait_editable(dialog,FALSE);g_autofree gchar *kept=view_text(find_widget(dialog,"availability-editor"));g_assert_cmpstr(kept,==,draft);g_assert_cmpuint(writes(&server),==,before);
  e_source_authentication_set_user(auth,"");g_assert_true(e_source_write_sync(registered,NULL,&error));g_assert_no_error(error);wait_editable(dialog,TRUE);e_source_set_enabled(registered,FALSE);g_assert_true(e_source_write_sync(registered,NULL,&error));g_assert_no_error(error);wait_editable(dialog,FALSE);e_source_set_enabled(registered,TRUE);g_assert_true(e_source_write_sync(registered,NULL,&error));g_assert_no_error(error);wait_editable(dialog,TRUE);
  permissions(&server,FALSE,TRUE,TRUE);cwc_availability_check(dialog);wait_editable(dialog,FALSE);g_clear_pointer(&kept,g_free);kept=view_text(find_widget(dialog,"availability-editor"));g_assert_cmpstr(kept,==,draft);permissions(&server,TRUE,TRUE,TRUE);cwc_availability_check(dialog);wait_editable(dialog,TRUE);g_assert_cmpuint(writes(&server),==,before);
  g_assert_true(e_source_remove_sync(registered,NULL,&error));g_assert_no_error(error);wait_editable(dialog,FALSE);g_clear_pointer(&kept,g_free);kept=view_text(find_widget(dialog,"availability-editor"));g_assert_cmpstr(kept,==,draft);gtk_widget_destroy(dialog);pump();stop_server(&server);
}

static gint choice_index(GtkWidget *dialog,const gchar *part) {
  GtkTreeModel *model=gtk_combo_box_get_model(GTK_COMBO_BOX(find_widget(dialog,"availability-choice")));GtkTreeIter iter;gint index=0;
  if(gtk_tree_model_get_iter_first(model,&iter)) do {g_autofree gchar *label=NULL;gtk_tree_model_get(model,&iter,0,&label,-1);if(label && strstr(label,part)) return index;index++;}while(gtk_tree_model_iter_next(model,&iter));
  return -1;
}
static void manager_resource_selection(void) {
  Server server={.scheduling=TRUE};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Availability selection",server.url);g_autoptr(CwcAvailabilityRemote) remote=property_load(registry,source);g_autoptr(ICalComponent) calendar=queue_calendar();g_autofree gchar *target=cwc_availability_resource_target(remote,&error);g_assert_no_error(error);g_autoptr(CwcAvailabilityWrite) created=cwc_availability_resource_write(registry,source,remote,target,NULL,calendar,NULL,&error);g_assert_no_error(error);g_assert_true(created->verified);g_autoptr(CwcAvailabilityPropertyWrite) property=cwc_availability_property_write(registry,source,remote,calendar,NULL,&error);g_assert_no_error(error);g_assert_true(property->verified);
  GtkWidget *dialog=cwc_availability_open(NULL,e_source_get_uid(source),server.url);manager_ready(dialog);title(calendar,"Property with a mirrored UID");edit_text(dialog,calendar);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);manager_ready(dialog);g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice"))),==,0);
  external(&server,"/calendar/broken.ics","Broken availability data");click(dialog,"availability-load");manager_ready(dialog);gint broken=choice_index(dialog,"broken.ics");g_assert_cmpint(broken,>=,2);gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice")),broken);wait_editor(dialog,"Broken availability data");click(dialog,"availability-load");manager_ready(dialog);g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice"))),==,choice_index(dialog,"broken.ics"));
  title(calendar,"Changed healthy resource");g_autofree gchar *wire=cwc_component_serialize(calendar);external(&server,strstr(target,"/calendar/"),wire);cwc_availability_check(dialog);gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;while(choice_index(dialog,"Changed healthy resource")<2) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice"))),==,choice_index(dialog,"broken.ics"));wait_editor(dialog,"Broken availability data");
  g_autoptr(ICalComponent) repaired=queue_calendar();title(repaired,"Repaired selected resource");edit_text(dialog,repaired);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);manager_ready(dialog);g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice"))),==,choice_index(dialog,"broken.ics"));wait_editor(dialog,"Repaired selected resource");gtk_widget_destroy(dialog);pump();remove_source(registry,source);stop_server(&server);
}
static void multi_control(const gchar *command) {
  g_autoptr(GError) error=NULL;g_autoptr(GSocketClient) client=g_socket_client_new();g_socket_client_set_timeout(client,15);g_autoptr(GSocketAddress) address=g_unix_socket_address_new(g_getenv("CWC_TEST_DAV_CONTROL"));g_autoptr(GSocketConnection) connection=g_socket_client_connect(client,G_SOCKET_CONNECTABLE(address),NULL,&error);g_assert_no_error(error);g_autofree gchar *request=g_strconcat(command,"\n",NULL);gsize written;g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)),request,strlen(request),&written,NULL,&error));g_assert_no_error(error);g_autoptr(GDataInputStream) input=g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));g_autofree gchar *response=g_data_input_stream_read_line(input,NULL,NULL,&error);g_assert_no_error(error);g_assert_cmpstr(response,==,"OK");
}
typedef struct {const gchar *calendar;guint phase;gboolean saw_error;} MultiProbe;
static gboolean multi_probe(gpointer data) {
  MultiProbe *probe=data;GtkWidget *dialog=find_window("availability-preview-selection");if(!dialog) return G_SOURCE_CONTINUE;
  if(!probe->phase) {gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(find_widget(dialog,"availability-preview-include-events")),TRUE);g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(find_widget(dialog,"availability-preview-calendar")),probe->calendar));probe->phase=1;gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);return G_SOURCE_CONTINUE;}
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(find_widget(dialog,"availability-preview-selection-status"))),!=,"");probe->saw_error=TRUE;GtkWidget *box=find_widget(dialog,"availability-preview-sources");GList *rows=gtk_container_get_children(GTK_CONTAINER(box));gboolean found=FALSE;for(GList *it=rows;it;it=it->next) if(strstr(gtk_button_get_label(GTK_BUTTON(it->data)),"broken.ics")) {gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(it->data),FALSE);found=TRUE;}g_list_free(rows);g_assert_true(found);manager_screenshot(dialog,"availability-multi-selection");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);return G_SOURCE_REMOVE;
}
static void manager_multi_preview(void) {
  Server server={0};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Availability profiles",server.url);
  const gchar *dav=g_getenv("CWC_TEST_DAV_URL");g_autoptr(ESource) events=dav ? cwc_calendar_create_dav(registry,"Overlay calendar",dav,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error):cwc_calendar_create_local(registry,"Overlay calendar",NULL,&error);g_assert_no_error(error);g_autoptr(ECalClient) client=cwc_calendar_connect(events,NULL,&error);g_assert_no_error(error);
  g_autoptr(ICalComponent) event=i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:overlay-appointment\r\nDTSTAMP:20300101T000000Z\r\nDTSTART:20300107T100000Z\r\nDTEND:20300107T110000Z\r\nSUMMARY:Appointment overlay\r\nEND:VEVENT\r\n");g_assert_true(cwc_calendar_save(client,event,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  g_autoptr(ICalComponent) base=queue_calendar(),override=i_cal_component_new_from_string("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//CWC Test//EN\r\nBEGIN:VAVAILABILITY\r\nUID:override-profile\r\nDTSTAMP:20300101T000000Z\r\nDTSTART:20300107T120000Z\r\nDTEND:20300107T140000Z\r\nPRIORITY:1\r\nBUSYTYPE:BUSY-TENTATIVE\r\nEND:VAVAILABILITY\r\nEND:VCALENDAR\r\n");g_autofree gchar *base_wire=cwc_component_serialize(base),*override_wire=cwc_component_serialize(override);external(&server,"/calendar/one.ics",base_wire);external(&server,"/calendar/two.ics",override_wire);external(&server,"/calendar/broken.ics","Broken availability data");
  GtkWidget *dialog=cwc_availability_open(NULL,e_source_get_uid(source),server.url);manager_ready(dialog);gint original=choice_index(dialog,"one.ics");g_assert_cmpint(original,>=,2);gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice")),original);
  g_autoptr(ICalComponent) draft=cwc_component_clone(base),profile=i_cal_component_get_first_component(draft,I_CAL_VAVAILABILITY_COMPONENT),period=i_cal_component_get_first_component(profile,I_CAL_XAVAILABLE_COMPONENT);g_autoptr(ICalTime) end=i_cal_time_new_from_string("20300101T180000Z");i_cal_component_set_dtend(period,end);title(draft,"Extended draft hours");edit_text(dialog,draft);fill_entry(dialog,"availability-preview-date","2030-01-07");GtkWidget *book=gtk_widget_get_parent(gtk_widget_get_parent(find_widget(dialog,"availability-editor")));g_assert_true(GTK_IS_NOTEBOOK(book));gtk_notebook_set_current_page(GTK_NOTEBOOK(book),2);g_autofree gchar *before=view_text(find_widget(dialog,"availability-editor"));guint before_writes=writes(&server);
  MultiProbe probe={.calendar=e_source_get_uid(events)};g_timeout_add(10,multi_probe,&probe);click(dialog,"availability-preview-combined");manager_ready(dialog);g_assert_true(probe.saw_error);g_autofree gchar *preview=view_text(find_widget(dialog,"availability-preview"));g_autofree gchar *busy=g_strdup_printf("2030-01-07 10:00 — 2030-01-07 11:00  %s",g_dgettext(GETTEXT_PACKAGE,"Busy")),*tentative=g_strdup_printf("2030-01-07 12:00 — 2030-01-07 14:00  %s",g_dgettext(GETTEXT_PACKAGE,"Tentative"));g_assert_nonnull(strstr(preview,busy));g_assert_nonnull(strstr(preview,tentative));g_assert_nonnull(strstr(preview,"2030-01-07 14:00 — 2030-01-07 18:00"));g_assert_nonnull(strstr(preview,"Overlay calendar"));g_autofree gchar *after=view_text(find_widget(dialog,"availability-editor"));g_assert_cmpstr(before,==,after);g_assert_cmpuint(writes(&server),==,before_writes);manager_screenshot(dialog,"availability-multi-preview");
  if(g_getenv("CWC_TEST_DAV_CONTROL")) {
    multi_control("stop");MultiProbe offline={.calendar=e_source_get_uid(events)};g_timeout_add(10,multi_probe,&offline);click(dialog,"availability-preview-combined");g_autofree gchar *loading=view_text(find_widget(dialog,"availability-preview"));g_assert_cmpstr(loading,==,"");manager_ready(dialog);g_autofree gchar *failed=view_text(find_widget(dialog,"availability-preview"));g_assert_cmpstr(failed,==,"");g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(find_widget(dialog,"availability-status"))),!=,"");
    multi_control("start");MultiProbe recovered={.calendar=e_source_get_uid(events)};g_timeout_add(10,multi_probe,&recovered);click(dialog,"availability-preview-combined");manager_ready(dialog);g_autofree gchar *restored=view_text(find_widget(dialog,"availability-preview"));g_assert_nonnull(strstr(restored,busy));
  }
  fill_entry(dialog,"availability-preview-date","2030-01-08");g_clear_pointer(&preview,g_free);preview=view_text(find_widget(dialog,"availability-preview"));g_assert_cmpstr(preview,==,"");fill_entry(dialog,"availability-preview-date","9999-12-31");click(dialog,"availability-preview-button");manager_ready(dialog);g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(find_widget(dialog,"availability-status"))),!=,"");gtk_widget_destroy(dialog);pump();remove_source(registry,source);remove_source(registry,events);stop_server(&server);
}
typedef struct {const gchar *calendar,*identity;guint phase;gboolean validate,remembered,include_events;} ParticipantProbe;
static const gchar *preview_addresses="mailto:first@example.test\nsecond@example.test\nthird@example.test\nMAILTO:FIRST@EXAMPLE.TEST";
static void participant_text(GtkWidget *dialog,const gchar *name,const gchar *value) {gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(find_widget(dialog,name))),value,-1);}
static gboolean participant_probe(gpointer data) {
  ParticipantProbe *probe=data;GtkWidget *dialog=find_window("availability-preview-selection");if(!dialog) return G_SOURCE_CONTINUE;
  GtkWidget *people=find_widget(dialog,"availability-preview-people");
  if(!probe->phase && probe->remembered) {g_autofree gchar *saved=view_text(people);g_assert_cmpstr(saved,==,preview_addresses);g_assert_true(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(find_widget(dialog,"availability-preview-include-people"))));}
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(find_widget(dialog,"availability-preview-include-people")),TRUE);gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(find_widget(dialog,"availability-preview-include-events")),probe->include_events);g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(find_widget(dialog,"availability-preview-calendar")),probe->calendar));fill_entry(dialog,"availability-preview-identity",probe->identity ?: "");
  if(probe->validate && probe->phase<4) {
    if(probe->phase) g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(find_widget(dialog,"availability-preview-selection-status"))),!=,"");
    participant_text(dialog,"availability-preview-people",probe->phase==0 ? "":probe->phase==1 ? "not an address":preview_addresses);
    if(probe->phase==2) {fill_entry(dialog,"availability-preview-identity","invalid identity");}
    if(probe->phase==3) {g_autoptr(GString) many=g_string_new(NULL);for(guint i=0;i<65;i++) g_string_append_printf(many,"participant%u@example.test\n",i);participant_text(dialog,"availability-preview-people",many->str);}
    probe->phase++;gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);return G_SOURCE_CONTINUE;
  }
  if(probe->validate) {g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(find_widget(dialog,"availability-preview-selection-status"))),!=,"");}
  participant_text(dialog,"availability-preview-people",preview_addresses);manager_screenshot(dialog,"availability-participants-selection");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);return G_SOURCE_REMOVE;
}
static void begin_participants(GtkWidget *dialog,ParticipantProbe *probe) {g_timeout_add(10,participant_probe,probe);click(dialog,"availability-preview-combined");}
static void wait_participant_post(CwcTestScheduling *server) {gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;while(!g_atomic_int_get(&server->posts)) {pump();g_assert_cmpint(g_get_monotonic_time(),<,until);g_usleep(10000);}}
static void manager_participants(void) {
  Server availability={0};start_server(&availability);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Participant profiles",availability.url);g_autoptr(ICalComponent) base=cwc_availability_weekly("UTC","2026-03-01",127,8*60,18*60,&error);g_assert_no_error(error);g_autofree gchar *wire=cwc_component_serialize(base);external(&availability,"/calendar/participants.ics",wire);guint initial_writes=writes(&availability);
  const guint scenarios[]={0,1,8,27,99};
  for(guint k=0;k<G_N_ELEMENTS(scenarios);k++) {
    guint scenario=scenarios[k];g_autoptr(CwcTestScheduling) scheduling=scenario==99 ? NULL:cwc_test_scheduling_start_range(scenario,1772323200,1772928000);g_autoptr(ESource) account=scheduling ? cwc_calendar_create_dav(registry,"Participant query account",scheduling->url,NULL,NULL,NULL,&error):cwc_calendar_create_local(registry,"Unknown participant calendar",NULL,&error);g_assert_no_error(error);
    GtkWidget *dialog=cwc_availability_open(NULL,e_source_get_uid(source),availability.url);manager_ready(dialog);gint index=choice_index(dialog,"participants.ics");g_assert_cmpint(index,>=,2);gtk_combo_box_set_active(GTK_COMBO_BOX(find_widget(dialog,"availability-choice")),index);fill_entry(dialog,"availability-preview-date","2026-03-01");GtkWidget *book=gtk_widget_get_parent(gtk_widget_get_parent(find_widget(dialog,"availability-editor")));gtk_notebook_set_current_page(GTK_NOTEBOOK(book),2);g_autofree gchar *before=view_text(find_widget(dialog,"availability-editor"));
    ParticipantProbe probe={.calendar=e_source_get_uid(account),.validate=scenario==0,.include_events=scenario==0};begin_participants(dialog,&probe);g_autofree gchar *loading=view_text(find_widget(dialog,"availability-preview"));g_assert_cmpstr(loading,==,"");
    if(scenario==27) {wait_participant_post(scheduling);g_assert_true(gtk_widget_get_sensitive(find_widget(dialog,"availability-preview-cancel")));click(dialog,"availability-preview-cancel");}
    manager_ready(dialog);g_assert_false(gtk_widget_get_sensitive(find_widget(dialog,"availability-preview-cancel")));
    if(scenario==8) {g_assert_cmpint(g_atomic_int_get(&scheduling->posts),==,0);g_assert_nonnull(strstr(gtk_label_get_text(GTK_LABEL(find_widget(dialog,"availability-status"))),"alias@example.test"));probe=(ParticipantProbe){.calendar=e_source_get_uid(account),.identity="alias@example.test",.remembered=TRUE};begin_participants(dialog,&probe);manager_ready(dialog);}
    if(scenario==27) {
      g_autoptr(CwcTestScheduling) recovered=cwc_test_scheduling_start_range(0,1772323200,1772928000);g_autoptr(ESource) recovery=cwc_calendar_create_dav(registry,"Recovered participant account",recovered->url,NULL,NULL,NULL,&error);g_assert_no_error(error);g_autofree gchar *cancelled=view_text(find_widget(dialog,"availability-preview"));g_assert_cmpstr(cancelled,==,"");probe=(ParticipantProbe){.calendar=e_source_get_uid(recovery),.remembered=TRUE};begin_participants(dialog,&probe);manager_ready(dialog);g_autofree gchar *ready=view_text(find_widget(dialog,"availability-preview"));g_assert_nonnull(strstr(ready,"2026-03-01 12:00 — 2026-03-01 18:00"));g_assert_cmpint(g_atomic_int_get(&recovered->posts),==,1);remove_source(registry,recovery);
    } else if(scenario==1 || scenario==99) {g_autofree gchar *partial=view_text(find_widget(dialog,"availability-preview"));g_assert_cmpstr(partial,==,"");const gchar *status=gtk_label_get_text(GTK_LABEL(find_widget(dialog,"availability-status")));g_assert_nonnull(strstr(status,"third@example.test"));g_assert_nonnull(strstr(status,g_dgettext(GETTEXT_PACKAGE,"Complete participant availability is required for the combined preview")));if(scenario==1) g_assert_nonnull(strstr(status,"3.7;Invalid Calendar User"));manager_screenshot(dialog,"availability-participants-incomplete");}
    else {g_autofree gchar *merged=view_text(find_widget(dialog,"availability-preview"));g_autofree gchar *busy=g_strdup_printf("2026-03-01 09:00 — 2026-03-01 10:00  %s",g_dgettext(GETTEXT_PACKAGE,"Busy")),*tentative=g_strdup_printf("2026-03-01 11:00 — 2026-03-01 12:00  %s",g_dgettext(GETTEXT_PACKAGE,"Tentative"));g_assert_nonnull(strstr(merged,busy));g_assert_nonnull(strstr(merged,tentative));g_assert_nonnull(strstr(merged,"2026-03-01 12:00 — 2026-03-01 18:00"));g_assert_nonnull(strstr(merged,"third@example.test"));g_assert_cmpint(g_atomic_int_get(&scheduling->posts),==,1);if(scenario==8) g_assert_nonnull(strstr(merged,"alias@example.test"));manager_screenshot(dialog,"availability-participants-preview");}
    g_autofree gchar *after=view_text(find_widget(dialog,"availability-editor"));g_assert_cmpstr(before,==,after);g_assert_cmpuint(writes(&availability),==,initial_writes);gtk_widget_destroy(dialog);pump();remove_source(registry,account);
  }
  remove_source(registry,source);stop_server(&availability);
}
static void manager_participants_destroy(void) {
  Server availability={.scheduling=TRUE};start_server(&availability);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Participant lifetime",availability.url);g_autoptr(CwcTestScheduling) scheduling=cwc_test_scheduling_start_range(27,1772323200,1772928000);g_autoptr(ESource) account=cwc_calendar_create_dav(registry,"Participant lifetime account",scheduling->url,NULL,NULL,NULL,&error);g_assert_no_error(error);GtkWidget *dialog=cwc_availability_open(NULL,e_source_get_uid(source),availability.url);manager_ready(dialog);manager_template(dialog);fill_entry(dialog,"availability-preview-date","2026-03-01");ParticipantProbe probe={.calendar=e_source_get_uid(account)};begin_participants(dialog,&probe);wait_participant_post(scheduling);g_object_ref(dialog);gtk_widget_destroy(dialog);g_assert_false(gtk_widget_get_visible(dialog));for(guint i=0;i<100;i++) {pump();g_usleep(1000);}g_object_unref(dialog);remove_source(registry,account);remove_source(registry,source);stop_server(&availability);
}
static gboolean destroy_multi(gpointer data) {GtkWidget *dialog=find_window("availability-preview-selection");if(!dialog) return G_SOURCE_CONTINUE;gtk_widget_destroy(data);return G_SOURCE_REMOVE;}
static void manager_multi_destroy(void) {
  Server server={.scheduling=TRUE};start_server(&server);g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=fixture_source(registry,"Preview lifetime",server.url);GtkWidget *dialog=cwc_availability_open(NULL,e_source_get_uid(source),server.url);manager_ready(dialog);g_timeout_add(10,destroy_multi,dialog);click(dialog,"availability-preview-combined");pump();remove_source(registry,source);stop_server(&server);
}
void availability_ui_register(void) {g_test_add_func("/availability-ui/dates-parent-destroy",manager_dates_destroy);g_test_add_func("/availability-ui/recurrence-dates",manager_dates);g_test_add_func("/availability-ui/participants-preview",manager_participants);g_test_add_func("/availability-ui/participants-destroy",manager_participants_destroy);g_test_add_func("/availability-ui/multi-preview",manager_multi_preview);g_test_add_func("/availability-ui/multi-destroy",manager_multi_destroy);g_test_add_func("/availability-ui/details-parent-destroy",manager_details_parent_destroy);g_test_add_func("/availability-ui/buffer-lifetime",manager_buffer_lifetime);g_test_add_func("/availability-ui/retained-controls",manager_retained_controls);g_test_add_func("/availability-ui/account-parent-destroy",manager_account_parent_destroy);g_test_add_func("/availability-ui/details",manager_details);g_test_add_func("/availability-ui/remembered-target",manager_remembered_target);g_test_add_func("/availability-ui/resource-selection",manager_resource_selection);g_test_add_func("/availability-ui/source-changes",manager_source_changes);g_test_add_func("/availability-ui/offline-live",manager_offline_live);g_test_add_func("/availability-remote/cache-child",cache_child);g_test_add_func("/availability-ui/manager-cancel-load",manager_cancel_load);g_test_add_func("/availability-ui/sabre-property",manager_sabre);g_test_add_func("/availability-ui/manager-property",manager_workflow);g_test_add_func("/availability-ui/manager-resources",manager_resources);g_test_add_func("/availability-ui/changed-operation-type",queue_ui_wrong_type);g_test_add_func("/availability-ui/global-pending-review",queue_ui);}
#endif
