/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/availability.h"
#include "backends/attachment.h"
#include "backends/dav-collections.h"
#include "backends/dav-lock.h"
#include "backends/source-settings.h"
#include "backends/inbox.h"
#include "backends/records-pending.h"
#include "calendar/revision.h"
#include <glib/gi18n-lib.h>
#include <libxml/uri.h>
#include <string.h>

void cwc_availability_remote_free(CwcAvailabilityRemote *r) {
  if(!r) return;
  g_free(r->source);g_free(r->collection);g_free(r->inbox);g_free(r->text);g_free(r->binding);
  g_clear_object(&r->calendar);g_clear_error(&r->property_error);g_free(r);
}
static gboolean valid_target(const gchar *origin,const gchar *target) {
  xmlURIPtr uri=target ? xmlParseURI(target):NULL;
  gboolean valid=uri && !uri->user && !uri->fragment && uri->path && *uri->path && cwc_attachment_same_origin(origin,target);
  if(uri) xmlFreeURI(uri);
  return valid;
}
static GByteArray *request(EWebDAVSession *session,const gchar *method,const gchar *url,const gchar *body,const gchar *type,const gchar *depth,const gchar *condition,gboolean creating,const gchar *token,guint *status,gchar **etag,GCancellable *cancel,GError **error) {
  *status=0;if(etag) *etag=NULL;
  g_autoptr(CwcHttpMessage) message=e_webdav_session_new_message(session,method,url,error);if(!message) return NULL;
  cwc_attachment_http_single_request(message);
#if EDS_CHECK_VERSION(3,46,0)
  SoupMessageHeaders *headers=soup_message_get_request_headers(message);
  if(body) e_soup_session_util_set_message_request_body_from_data(message,TRUE,type,body,strlen(body),NULL);
#else
  SoupMessageHeaders *headers=message->request_headers;
  if(body) soup_message_set_request(message,type,SOUP_MEMORY_COPY,body,strlen(body));
#endif
  if(depth) soup_message_headers_replace(headers,"Depth",depth);
  if(condition) soup_message_headers_replace(headers,creating ? "If-None-Match":"If-Match",condition);
  if(token) {g_autofree gchar *value=g_strdup_printf("(%s)",token);soup_message_headers_replace(headers,"If",value);}
  g_autoptr(GInputStream) stream=e_soup_session_send_message_sync(E_SOUP_SESSION(session),message,cancel,error);
#if EDS_CHECK_VERSION(3,46,0)
  *status=soup_message_get_status(message);SoupMessageHeaders *reply=soup_message_get_response_headers(message);
#else
  *status=message->status_code;SoupMessageHeaders *reply=message->response_headers;
#endif
  if(etag) *etag=g_strdup(soup_message_headers_get_one(reply,"ETag"));
  if(!stream) return *status>=200 && *status<300 && (!error || !*error) ? g_byte_array_new():NULL;
  g_autoptr(GByteArray) bytes=g_byte_array_new();guint8 block[8192];gssize size;
  while((size=g_input_stream_read(stream,block,sizeof block,cancel,error))>0) {
    if(bytes->len+size>16*1024*1024) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NO_SPACE,_("The availability response exceeds the supported size"));return NULL;}
    g_byte_array_append(bytes,block,size);
  }
  if(size<0) return NULL;
  return g_steal_pointer(&bytes);
}
static gboolean http_error(guint,GError **);
static xmlDoc *query(EWebDAVSession *session,const gchar *url,const gchar *names,GCancellable *cancel,GError **error) {
  g_autofree gchar *body=g_strdup_printf("<D:propfind xmlns:D=\"DAV:\" xmlns:C=\"urn:ietf:params:xml:ns:caldav\"><D:prop>%s</D:prop></D:propfind>",names);
  guint status=0;g_autoptr(GByteArray) bytes=request(session,"PROPFIND",url,body,"application/xml; charset=utf-8","0",NULL,FALSE,NULL,&status,NULL,cancel,error);if(!bytes) return NULL;
  if(status!=207) {http_error(status,error);return NULL;}
  xmlDoc *doc=bytes->len ? e_xml_parse_data(bytes->data,bytes->len):NULL;
  if(!doc || doc->intSubset || doc->extSubset || !e_xml_is_element_name(xmlDocGetRootElement(doc),E_WEBDAV_NS_DAV,"multistatus")) {
    if(doc) xmlFreeDoc(doc);
    g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned invalid availability properties"));return NULL;
  }
  return doc;
}
static xmlNode *unique(xmlNode *parent,const gchar *ns,const gchar *name,gboolean *valid) {
  xmlNode *found=NULL;
  for(xmlNode *n=parent ? parent->children:NULL;n;n=n->next) if(e_xml_is_element_name(n,ns,name)) {if(found) *valid=FALSE;found=n;}
  return found;
}
static gchar *plain(xmlNode *node,gboolean *valid) {
  if(!node) return NULL;
  GString *text=g_string_new(NULL);
  for(xmlNode *n=node->children;n;n=n->next) {
    if(n->type==XML_TEXT_NODE || n->type==XML_CDATA_SECTION_NODE) g_string_append(text,(const gchar *)n->content);
    else if(n->type!=XML_COMMENT_NODE) *valid=FALSE;
  }
  return g_string_free(text,FALSE);
}
/* Every returned propstat belongs to exactly the requested resource. This also
 * rejects duplicate properties split across successful and failed propstats. */
static xmlNode *property(xmlDoc *doc,const gchar *url,const gchar *ns,const gchar *name,guint *status,GError **error) {
  gboolean valid=TRUE;xmlNode *root=xmlDocGetRootElement(doc),*response=unique(root,E_WEBDAV_NS_DAV,"response",&valid);
  xmlNode *href=unique(response,E_WEBDAV_NS_DAV,"href",&valid);
  g_autofree gchar *text=plain(href,&valid);xmlChar *resolved=text ? xmlBuildURI(BAD_CAST text,BAD_CAST url):NULL;
  gsize length=strlen(url);
  gboolean matches=resolved && (!strcmp((const gchar *)resolved,url) || (length>1 && url[length-1]=='/' && strlen((const gchar *)resolved)==length-1 && !strncmp((const gchar *)resolved,url,length-1)));
  valid=valid && response && matches;xmlFree(resolved);
  xmlNode *found=NULL;*status=0;
  for(xmlNode *stat=response ? response->children:NULL;stat;stat=stat->next) {
    if(!e_xml_is_element_name(stat,E_WEBDAV_NS_DAV,"propstat")) continue;
    xmlNode *props=unique(stat,E_WEBDAV_NS_DAV,"prop",&valid),*value=unique(props,ns,name,&valid);
    if(!value) continue;
    if(found) valid=FALSE;
    found=value;xmlNode *code=unique(stat,E_WEBDAV_NS_DAV,"status",&valid);
    g_autofree gchar *line=plain(code,&valid);
    if(!line || !(g_str_has_prefix(line,"HTTP/1.1 ") || g_str_has_prefix(line,"HTTP/1.0 ")) || strlen(line)<12 || !g_ascii_isdigit(line[9]) || !g_ascii_isdigit(line[10]) || !g_ascii_isdigit(line[11]) || (line[12] && line[12]!=' ')) valid=FALSE;
    else *status=(line[9]-'0')*100+(line[10]-'0')*10+line[11]-'0';
  }
  if(!found || !valid) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned ambiguous availability properties"));return NULL;}
  return found;
}
static gboolean rights(xmlDoc *doc,const gchar *url,gboolean *known,gboolean *bind,gboolean *unbind,gboolean *write,gboolean *content,GError **error) {
  guint status;xmlNode *set=property(doc,url,E_WEBDAV_NS_DAV,"current-user-privilege-set",&status,error);if(!set) return FALSE;
  if(status==404 || status==403) return TRUE;
  if(status!=200) {g_set_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Unexpected availability response: HTTP %u"),status);return FALSE;}
  *known=TRUE;
  for(xmlNode *p=set->children;p;p=p->next) {
    if(!e_xml_is_element_name(p,E_WEBDAV_NS_DAV,"privilege")) continue;
    gboolean all=e_xml_find_child(p,E_WEBDAV_NS_DAV,"all") || e_xml_find_child(p,E_WEBDAV_NS_DAV,"write");
    if(bind) *bind|=all || e_xml_find_child(p,E_WEBDAV_NS_DAV,"bind")!=NULL;
    if(unbind) *unbind|=all || e_xml_find_child(p,E_WEBDAV_NS_DAV,"unbind")!=NULL;
    if(write) *write|=all || e_xml_find_child(p,E_WEBDAV_NS_DAV,"write-properties")!=NULL;
    if(content) *content|=all || e_xml_find_child(p,E_WEBDAV_NS_DAV,"write-content")!=NULL;
  }
  return TRUE;
}
static gboolean http_error(guint,GError **);
static gboolean load_property(EWebDAVSession *session,CwcAvailabilityRemote *r,GCancellable *cancel,GError **error) {
  guint status=0;xmlDoc *doc=query(session,r->inbox,"<C:calendar-availability/><D:current-user-privilege-set/><D:supportedlock/>",cancel,error);if(!doc) return FALSE;
  gboolean ok=rights(doc,r->inbox,&r->inbox_privileges_known,NULL,NULL,&r->inbox_write_properties,&r->inbox_write_content,error);
  xmlNode *locks=ok ? property(doc,r->inbox,E_WEBDAV_NS_DAV,"supportedlock",&status,error):NULL;
  if(ok && !locks) ok=FALSE;
  if(ok && status==200) for(xmlNode *entry=locks->children;entry;entry=entry->next) {
    if(!e_xml_is_element_name(entry,E_WEBDAV_NS_DAV,"lockentry")) continue;
    xmlNode *scope=e_xml_find_child(entry,E_WEBDAV_NS_DAV,"lockscope"),*type=e_xml_find_child(entry,E_WEBDAV_NS_DAV,"locktype");
    if(scope && type && e_xml_find_child(scope,E_WEBDAV_NS_DAV,"exclusive") && e_xml_find_child(type,E_WEBDAV_NS_DAV,"write")) r->locking=TRUE;
  } else if(ok && status!=404 && status!=403) {http_error(status,error);ok=FALSE;}
  xmlNode *value=ok ? property(doc,r->inbox,E_WEBDAV_NS_CALDAV,"calendar-availability",&status,error):NULL;
  if(ok && !value) ok=FALSE;
  if(ok && status==200) {
    r->present=TRUE;r->property_known=TRUE;gboolean valid=TRUE;r->text=plain(value,&valid);
    if(valid && r->text && g_utf8_validate(r->text,-1,NULL)) r->calendar=i_cal_component_new_from_string(r->text);
    if(!r->calendar) g_set_error_literal(&r->property_error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server's availability property contains invalid calendar data"));
    else if(!cwc_availability_validate(r->calendar,CWC_AVAILABILITY_SINGLE | (r->timezone_references ? CWC_AVAILABILITY_ZONE_REFERENCES:0),&r->property_error)) g_clear_object(&r->calendar);
  } else if(ok && status==404) r->property_known=TRUE;
  else if(ok && status==403) g_set_error(&r->property_error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("Cannot read availability: HTTP %u"),status);
  else if(ok) {g_set_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Cannot read availability: HTTP %u"),status);ok=FALSE;}
  xmlFreeDoc(doc);return ok;
}
static gchar *connection_binding(ESourceRegistry *registry,ESource *source,const gchar *collection) {
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);
  const gchar *extension=e_source_has_extension(source,E_SOURCE_EXTENSION_COLLECTION) ? E_SOURCE_EXTENSION_COLLECTION:cwc_source_selectable_extension(source);
  g_autofree gchar *backend=extension ? e_source_backend_dup_backend_name(e_source_get_extension(source,extension)):NULL,*parent=e_source_dup_parent(source);
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);
  g_autofree gchar *method=e_source_authentication_dup_method(auth);
  /* Empty-user password sources and explicit anonymous sources share an identity. */
  gboolean anonymous=!g_strcmp0(method,"none") || (!g_strcmp0(method,"plain/password") && (!settings->user || !*settings->user));
  const gchar *fields[]={e_source_get_uid(source),settings->url,settings->user,parent,extension,backend,anonymous ? "none":method,collection};
  g_autoptr(GChecksum) sum=g_checksum_new(G_CHECKSUM_SHA256);
  for(guint i=0;i<G_N_ELEMENTS(fields);i++) {
    const gchar *value=fields[i] ?: "";gchar length[32];g_snprintf(length,sizeof length,"%zu:",strlen(value));
    g_checksum_update(sum,(const guchar *)length,strlen(length));g_checksum_update(sum,(const guchar *)value,strlen(value));
  }
  return g_strdup(g_checksum_get_string(sum));
}
CwcAvailabilityRemote *cwc_availability_remote_load(ESourceRegistry *registry,ESource *source,const gchar *target,GCancellable *cancel,GError **error) {
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);
  const gchar *url=target ?: settings->url;
  if(!settings->remote || !valid_target(settings->url,url)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Choose an availability collection from this account's server"));return NULL;}
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,cancel,error);if(!session) return NULL;
  g_autoptr(CwcAvailabilityRemote) r=g_new0(CwcAvailabilityRemote,1);r->source=g_strdup(e_source_get_uid(source));r->collection=g_strdup(url);r->binding=connection_binding(registry,source,url);
  g_autoptr(GHashTable) capabilities=NULL,allows=NULL;
  if(!e_webdav_session_options_sync(session,url,&capabilities,&allows,cancel,error)) return NULL;
  r->timezone_references=capabilities && g_hash_table_contains(capabilities,"calendar-no-timezone");
  xmlDoc *doc=query(session,url,"<D:resourcetype/><C:supported-calendar-component-set/><D:current-user-privilege-set/>",cancel,error);if(!doc) return NULL;
  guint status=0;xmlNode *kind=property(doc,url,E_WEBDAV_NS_DAV,"resourcetype",&status,error);
  gboolean ok=kind && status==200 && e_xml_find_child(kind,E_WEBDAV_NS_CALDAV,"calendar");
  if(!ok && (!error || !*error)) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("The selected resource is not a calendar collection"));
  xmlNode *set=ok ? property(doc,url,E_WEBDAV_NS_CALDAV,"supported-calendar-component-set",&status,error):NULL;
  if(ok && !set) ok=FALSE;
  if(ok && status!=200 && status!=404) {g_set_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Unexpected availability response: HTTP %u"),status);ok=FALSE;}
  if(ok && status==200) for(xmlNode *n=set->children;n;n=n->next) {
    if(!e_xml_is_element_name(n,E_WEBDAV_NS_CALDAV,"comp")) continue;
    xmlChar *name=xmlGetProp(n,BAD_CAST "name");if(name && xmlStrEqual(name,BAD_CAST "VAVAILABILITY")) r->resource_storage=TRUE;xmlFree(name);
  }
  if(ok) ok=rights(doc,url,&r->privileges_known,&r->bind,&r->unbind,NULL,NULL,error);
  xmlFreeDoc(doc);if(!ok) return NULL;
  g_autoptr(CwcScheduling) scheduling=cwc_scheduling_discover_for_source(registry,source,cancel,error);if(!scheduling) return NULL;
  if(!scheduling->availability || !scheduling->inbox) return g_steal_pointer(&r);
  r->inbox=g_strdup(scheduling->inbox);
  return load_property(session,r,cancel,error) ? g_steal_pointer(&r):NULL;
}

void cwc_availability_resource_free(CwcAvailabilityResource *r) {
  if(!r) return;
  g_free(r->href);g_free(r->etag);g_free(r->text);g_free(r->uid);g_free(r->binding);
  g_clear_object(&r->calendar);g_clear_error(&r->error);g_free(r);
}
void cwc_availability_write_free(CwcAvailabilityWrite *r) {
  if(!r) return;
  cwc_availability_resource_free(r->current);g_clear_error(&r->problem);g_free(r->href);g_free(r);
}
static gboolean tag_valid(const gchar *tag) {
  gsize length=tag ? strlen(tag):0;if(length<2 || tag[0]!='"' || tag[length-1]!='"') return FALSE;
  for(gsize i=1;i+1<length;i++) if((guchar)tag[i]<0x21 || tag[i]=='"' || tag[i]==0x7f) return FALSE;
  return TRUE;
}
static gboolean bound(ESourceRegistry *registry,ESource *source,const CwcAvailabilityRemote *r,GError **error) {
  g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(source));
  if(!registered) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("The availability account was removed. Keep the draft for review."));return FALSE;}
  g_autofree gchar *current=r && r->collection ? connection_binding(registry,source,r->collection):NULL;
  g_autofree gchar *saved=r && r->collection ? connection_binding(registry,registered,r->collection):NULL;
  if(!r || !r->binding || g_strcmp0(r->source,e_source_get_uid(source)) || g_strcmp0(current,r->binding) || g_strcmp0(saved,r->binding)) {
    g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG,_("The availability connection changed. Reload and review your draft."));return FALSE;
  }
  if(!e_source_registry_check_enabled(registry,source) || !e_source_registry_check_enabled(registry,registered)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("Enable this account before managing availability"));return FALSE;}
  return TRUE;
}
gboolean cwc_availability_connection_check(ESourceRegistry *registry,ESource *source,const CwcAvailabilityRemote *context,GError **error) {return bound(registry,source,context,error);}
CwcAvailabilityRemote *cwc_availability_connection_context(ESourceRegistry *registry,ESource *source,const gchar *target,GError **error) {
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);const gchar *url=target ?: settings->url;
  if(!settings->remote || !valid_target(settings->url,url)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Choose an availability collection from this account's server"));return NULL;}
  g_autoptr(CwcAvailabilityRemote) r=g_new0(CwcAvailabilityRemote,1);r->source=e_source_dup_uid(source);r->collection=g_strdup(url);r->binding=connection_binding(registry,source,url);
  return bound(registry,source,r,error) ? g_steal_pointer(&r):NULL;
}
static EWebDAVSession *resource_session(ESourceRegistry *registry,ESource *source,const CwcAvailabilityRemote *r,GCancellable *cancel,GError **error) {
  if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
  if(!bound(registry,source,r,error)) return NULL;
  if(!r->resource_storage) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("This collection does not advertise VAVAILABILITY storage"));return NULL;}
  return cwc_dav_session_open(registry,source,cancel,error);
}
static CwcAvailabilityResource *resource_new(const CwcAvailabilityRemote *remote,const gchar *url,const gchar *etag,const gchar *text) {
  CwcAvailabilityResource *r=g_new0(CwcAvailabilityResource,1);r->href=g_strdup(url);r->etag=g_strdup(etag);r->text=g_strdup(text);r->binding=g_strdup(remote->binding);
  if(text && g_utf8_validate(text,-1,NULL)) r->calendar=i_cal_component_new_from_string(text);
  if(!r->calendar) g_set_error_literal(&r->error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The availability resource contains invalid calendar data"));
  else if(!cwc_availability_validate(r->calendar,CWC_AVAILABILITY_SINGLE | (remote->timezone_references ? CWC_AVAILABILITY_ZONE_REFERENCES:0),&r->error)) g_clear_object(&r->calendar);
  if(r->calendar) {g_autoptr(ICalComponent) top=i_cal_component_get_first_component(r->calendar,I_CAL_VAVAILABILITY_COMPONENT);r->uid=g_strdup(i_cal_component_get_uid(top));}
  if(!tag_valid(etag) && !r->error) g_set_error_literal(&r->error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Reload an availability resource with a strong entity tag before editing"));
  return r;
}
CwcAvailabilityResource *cwc_availability_resource_restore(const CwcAvailabilityRemote *remote,const gchar *href,const gchar *etag,const gchar *text,GError **error) {
  g_autofree gchar *url=cwc_inbox_resource_uri(remote->collection,href,error);if(!url) return NULL;
  if(g_strcmp0(url,href) || !text || strlen(text)>16*1024*1024 || !etag || strlen(etag)>16*1024*1024) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Invalid saved availability resource"));return NULL;}
  return resource_new(remote,url,etag,text);
}
static gboolean http_error(guint status,GError **error) {
  if(status==408 || status==429) {g_set_error(error,G_IO_ERROR,status==408 ? G_IO_ERROR_TIMED_OUT:G_IO_ERROR_WOULD_BLOCK,_("Availability request failed: HTTP %u"),status);return FALSE;}
  if(status>=500 && status<600) {g_set_error(error,E_SOUP_SESSION_ERROR,status,_("Availability request failed: HTTP %u"),status);return FALSE;}
  GIOErrorEnum code=status==404 || status==410 ? G_IO_ERROR_NOT_FOUND:status==412 ? G_IO_ERROR_WRONG_ETAG:status==401 || status==403 ? G_IO_ERROR_PERMISSION_DENIED:G_IO_ERROR_FAILED;
  g_set_error(error,G_IO_ERROR,code,_("Availability request failed: HTTP %u"),status);return FALSE;
}
static gchar *resource_uri(const gchar *collection,const gchar *href,GError **error) {
  g_autoptr(GError) local=NULL;gchar *url=cwc_inbox_resource_uri(collection,href,&local);
  if(!url) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Choose an availability resource directly inside this collection"));
  return url;
}
static CwcAvailabilityResource *read_session(EWebDAVSession *session,const CwcAvailabilityRemote *r,const gchar *href,GCancellable *cancel,GError **error) {
  g_autofree gchar *url=resource_uri(r->collection,href,error);if(!url) return NULL;
  guint status=0;g_autofree gchar *etag=NULL;
  g_autoptr(GByteArray) bytes=request(session,"GET",url,NULL,NULL,NULL,NULL,FALSE,NULL,&status,&etag,cancel,error);
  if(status && status!=200) {if(!error || !g_error_matches(*error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) {g_clear_error(error);http_error(status,error);}return NULL;}
  if(!bytes) return NULL;
  if(bytes->len && memchr(bytes->data,0,bytes->len)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The availability resource contains invalid calendar data"));return NULL;}
  g_autofree gchar *text=g_strndup(bytes->len ? (const gchar *)bytes->data:"",bytes->len);return resource_new(r,url,etag,text);
}
CwcAvailabilityResource *cwc_availability_resource_read(ESourceRegistry *registry,ESource *source,const CwcAvailabilityRemote *r,const gchar *href,GCancellable *cancel,GError **error) {
  g_autoptr(EWebDAVSession) session=resource_session(registry,source,r,cancel,error);return session ? read_session(session,r,href,cancel,error):NULL;
}
GPtrArray *cwc_availability_resources(ESourceRegistry *registry,ESource *source,const CwcAvailabilityRemote *r,GCancellable *cancel,GError **error) {
  g_autoptr(EWebDAVSession) session=resource_session(registry,source,r,cancel,error);if(!session) return NULL;
  const gchar *body="<C:calendar-query xmlns:D='DAV:' xmlns:C='urn:ietf:params:xml:ns:caldav'><D:prop><D:getetag/><C:calendar-data/></D:prop><C:filter><C:comp-filter name='VCALENDAR'><C:comp-filter name='VAVAILABILITY'/></C:comp-filter></C:filter></C:calendar-query>";
  guint status=0;g_autoptr(GByteArray) bytes=request(session,"REPORT",r->collection,body,"application/xml; charset=utf-8","1",NULL,FALSE,NULL,&status,NULL,cancel,error);
  if(status && status!=207) {if(!error || !g_error_matches(*error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) {g_clear_error(error);http_error(status,error);}return NULL;}if(!bytes) return NULL;
  xmlDoc *doc=bytes->len ? e_xml_parse_data(bytes->data,bytes->len):NULL;
  if(!doc || doc->intSubset || doc->extSubset || !e_xml_is_element_name(xmlDocGetRootElement(doc),E_WEBDAV_NS_DAV,"multistatus")) {
    if(doc) xmlFreeDoc(doc);
    g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned invalid availability properties"));return NULL;
  }
  g_autoptr(GPtrArray) rows=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_availability_resource_free);
  g_autoptr(GHashTable) urls=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL),uids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  gboolean ok=TRUE;
  for(xmlNode *node=xmlDocGetRootElement(doc)->children;node && ok;node=node->next) {
    if(!e_xml_is_element_name(node,E_WEBDAV_NS_DAV,"response")) continue;
    if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) {ok=FALSE;break;}
    if(rows->len>=2000) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NO_SPACE,_("Query at most 2000 availability resources at a time"));ok=FALSE;break;}
    gboolean valid=TRUE;xmlNode *href=unique(node,E_WEBDAV_NS_DAV,"href",&valid);g_autofree gchar *text=plain(href,&valid),*url=valid ? resource_uri(r->collection,text,error):NULL;
    if(!url) {ok=FALSE;break;}
    g_autofree gchar *key=g_uri_unescape_string(url,NULL);
    if(!key || g_hash_table_contains(urls,key)) {ok=FALSE;break;}g_hash_table_add(urls,g_steal_pointer(&key));
    /* Reuse the exact-resource parser for each complete multistatus response. */
    xmlDoc *one=xmlNewDoc(BAD_CAST "1.0");xmlNode *root=xmlNewNode(NULL,BAD_CAST "multistatus");xmlNs *ns=xmlNewNs(root,BAD_CAST E_WEBDAV_NS_DAV,BAD_CAST "D");xmlSetNs(root,ns);xmlDocSetRootElement(one,root);xmlAddChild(root,xmlDocCopyNode(node,one,1));xmlReconciliateNs(one,root);
    guint tag_status=0,data_status=0;xmlNode *tag=property(one,url,E_WEBDAV_NS_DAV,"getetag",&tag_status,error);
    xmlNode *data=tag ? property(one,url,E_WEBDAV_NS_CALDAV,"calendar-data",&data_status,error):NULL;
    g_autofree gchar *etag=plain(tag,&valid),*payload=plain(data,&valid);
    if(!tag || !data || !valid || tag_status!=200 || data_status!=200) ok=FALSE;
    else {
      CwcAvailabilityResource *record=resource_new(r,url,etag,payload);
      if(record->uid && g_hash_table_contains(uids,record->uid)) {cwc_availability_resource_free(record);ok=FALSE;}
      else {if(record->uid) g_hash_table_add(uids,g_strdup(record->uid));g_ptr_array_add(rows,record);}
    }
    xmlFreeDoc(one);
  }
  xmlFreeDoc(doc);
  if(!ok) {if(!error || !*error) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned ambiguous availability resources"));return NULL;}
  return g_steal_pointer(&rows);
}
gchar *cwc_availability_resource_target(const CwcAvailabilityRemote *r,GError **error) {
  g_autofree gchar *id=g_uuid_string_random(),*name=g_strconcat(id,".ics",NULL);
  if(!r || !r->collection) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Select an availability collection before creating a resource"));return NULL;}
  return resource_uri(r->collection,name,error);
}
CwcAvailabilityWrite *cwc_availability_resource_write(ESourceRegistry *registry,ESource *source,const CwcAvailabilityRemote *r,const gchar *create_href,const CwcAvailabilityResource *base,ICalComponent *calendar,GCancellable *cancel,GError **error) {
  if(!calendar && !base) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Select an availability resource to delete"));return NULL;}
  if(calendar && !cwc_availability_validate(calendar,CWC_AVAILABILITY_SINGLE | (r && r->timezone_references ? CWC_AVAILABILITY_ZONE_REFERENCES:0),error)) return NULL;
  if(base && (!r || g_strcmp0(base->binding,r->binding) || !tag_valid(base->etag))) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Reload an availability resource with a strong entity tag before editing"));return NULL;}
  if(calendar && base && base->uid) {
    g_autoptr(ICalComponent) top=i_cal_component_get_first_component(calendar,I_CAL_VAVAILABILITY_COMPONENT);
    if(g_strcmp0(base->uid,i_cal_component_get_uid(top))) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Keep the saved availability identifier when editing this resource"));return NULL;}
  }
  g_autoptr(EWebDAVSession) session=resource_session(registry,source,r,cancel,error);if(!session) return NULL;
  if(r->privileges_known && ((!base && !r->bind) || (!calendar && !r->unbind))) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("The server restricts this availability operation"));return NULL;}
  g_autofree gchar *url=resource_uri(r->collection,base ? base->href:create_href,error);
  if(!url) return NULL;
  g_autofree gchar *body=calendar ? cwc_component_serialize(calendar):NULL;
  if(body && strlen(body)>16*1024*1024) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NO_SPACE,_("The availability resource exceeds the supported size"));return NULL;}
  if(!bound(registry,source,r,error) || (cancel && g_cancellable_set_error_if_cancelled(cancel,error))) return NULL;
  CwcAvailabilityWrite *result=g_new0(CwcAvailabilityWrite,1);result->submitted=TRUE;result->href=g_strdup(url);guint status=0;
  g_autoptr(GByteArray) bytes=request(session,calendar ? "PUT":"DELETE",url,body,"text/calendar; charset=utf-8",NULL,base ? base->etag:"*",!base,NULL,&status,NULL,cancel,&result->problem);
  if(status>=300 && status<=599 && !g_error_matches(result->problem,G_IO_ERROR,G_IO_ERROR_CANCELLED)) {g_clear_error(&result->problem);http_error(status,&result->problem);}
  result->acknowledged=bytes && (calendar ? (base ? status==200 || status==204:status==201):status==200 || status==204);
  result->uncertain=!result->acknowledged && (status<300 || status>=500);
  if(!result->acknowledged && !result->problem) http_error(status,&result->problem);
  g_autoptr(GError) read_error=NULL;
  if(bound(registry,source,r,&read_error)) result->current=read_session(session,r,url,NULL,&read_error);
  result->verified=(calendar ? result->current && result->current->calendar && !result->current->error && cwc_records_resource_equal(calendar,result->current->calendar):!result->current && g_error_matches(read_error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND));
  if(!result->verified && !result->problem) {
    if(read_error) result->problem=g_steal_pointer(&read_error);
    else g_set_error_literal(&result->problem,G_IO_ERROR,G_IO_ERROR_PENDING,_("Review the complete availability resource before retrying this change"));
  }
  return result;
}

void cwc_availability_property_write_free(CwcAvailabilityPropertyWrite *r) {
  if(!r) return;
  cwc_availability_remote_free(r->current);g_clear_error(&r->problem);g_clear_error(&r->lock_problem);g_clear_error(&r->unlock_problem);g_free(r);
}
static CwcAvailabilityRemote *property_snapshot(EWebDAVSession *session,const CwcAvailabilityRemote *base,GCancellable *cancel,GError **error) {
  g_autoptr(CwcAvailabilityRemote) r=g_new0(CwcAvailabilityRemote,1);
  r->source=g_strdup(base->source);r->collection=g_strdup(base->collection);r->inbox=g_strdup(base->inbox);r->binding=g_strdup(base->binding);
  r->resource_storage=base->resource_storage;r->timezone_references=base->timezone_references;
  r->privileges_known=base->privileges_known;r->bind=base->bind;r->unbind=base->unbind;
  return load_property(session,r,cancel,error) ? g_steal_pointer(&r):NULL;
}
static gboolean property_equal(const CwcAvailabilityRemote *a,const CwcAvailabilityRemote *b) {
  if(!a || !b || !a->property_known || !b->property_known || a->present!=b->present) return FALSE;
  if(!a->present) return TRUE;
  if(a->calendar && b->calendar) return cwc_component_content_equal(a->calendar,b->calendar);
  return !g_strcmp0(a->text,b->text);
}
static gboolean property_applied(const CwcAvailabilityRemote *r,ICalComponent *calendar) {
  return r && r->property_known && r->present==(calendar!=NULL) && (!calendar || (r->calendar && cwc_records_resource_equal(calendar,r->calendar)));
}
static gboolean property_reply(const GByteArray *bytes,const gchar *inbox,GError **error) {
  xmlDoc *doc=bytes && bytes->len ? e_xml_parse_data(bytes->data,bytes->len):NULL;
  if(!doc || doc->intSubset || doc->extSubset || !e_xml_is_element_name(xmlDocGetRootElement(doc),E_WEBDAV_NS_DAV,"multistatus")) {
    if(doc) xmlFreeDoc(doc);
    g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned invalid availability properties"));return FALSE;
  }
  guint status=0;gboolean ok=property(doc,inbox,E_WEBDAV_NS_CALDAV,"calendar-availability",&status,error)!=NULL;
  xmlFreeDoc(doc);if(ok && (status<200 || status>=300)) return http_error(status,error);return ok;
}
CwcAvailabilityPropertyWrite *cwc_availability_property_write(ESourceRegistry *registry,ESource *source,const CwcAvailabilityRemote *base,ICalComponent *calendar,GCancellable *cancel,GError **error) {
  if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
  if(!bound(registry,source,base,error)) return NULL;
  if(!base->inbox || !base->property_known) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("Read the scheduling inbox's availability property before editing it"));return NULL;}
  if(calendar && !cwc_availability_validate(calendar,CWC_AVAILABILITY_SINGLE | (base->timezone_references ? CWC_AVAILABILITY_ZONE_REFERENCES:0),error)) return NULL;
  g_autofree gchar *text=calendar ? cwc_component_serialize(calendar):NULL;
  if(text && strlen(text)>16*1024*1024) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NO_SPACE,_("The availability resource exceeds the supported size"));return NULL;}
  CwcAvailabilityPropertyWrite *result=g_new0(CwcAvailabilityPropertyWrite,1);
  g_autoptr(CwcDavLock) lock=NULL;
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,cancel,&result->problem);if(!session) return result;
  result->current=cwc_availability_remote_load(registry,source,base->collection,cancel,&result->problem);if(!result->current) return result;
  if(g_strcmp0(base->inbox,result->current->inbox) || g_strcmp0(base->binding,result->current->binding)) {
    g_set_error_literal(&result->problem,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG,_("The availability inbox changed. Reload and review your draft."));return result;
  }
  if(cwc_dav_lock_saved(base->inbox)) {g_set_error_literal(&result->problem,G_IO_ERROR,G_IO_ERROR_PENDING,_("Release the saved server lock before changing availability"));return result;}
  if(!result->current->property_known) {result->problem=result->current->property_error ? g_error_copy(result->current->property_error):g_error_new_literal(G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("Read the scheduling inbox's availability property before editing it"));return result;}
  if(property_applied(result->current,calendar)) {result->verified=TRUE;return result;}
  if(!property_equal(base,result->current)) {g_set_error_literal(&result->problem,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG,_("Availability changed on the server. Compare your draft before saving."));return result;}
  if(result->current->inbox_privileges_known && !result->current->inbox_write_properties) {g_set_error_literal(&result->problem,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("The server restricts changes to this availability property"));return result;}
  if(result->current->locking && (!result->current->inbox_privileges_known || result->current->inbox_write_content)) {
    lock=cwc_dav_lock_acquire(registry,source,base->inbox,base->binding,cancel,&result->problem);
    if(!lock) {
      gboolean denied=g_error_matches(result->problem,E_SOUP_SESSION_ERROR,403) || g_error_matches(result->problem,E_SOUP_SESSION_ERROR,405) || g_error_matches(result->problem,E_SOUP_SESSION_ERROR,501);
      if(!denied) return result;
      g_autoptr(GError) recovery=NULL;
      if(!cwc_dav_lock_recover(registry,source,base->inbox,base->binding,cancel,&recovery)) return result;
      result->lock_problem=g_steal_pointer(&result->problem);
    }
    result->locked=lock!=NULL;cwc_availability_remote_free(result->current);result->current=property_snapshot(session,base,cancel,&result->problem);if(!result->current) goto done;
  }
  if(!property_equal(base,result->current)) {g_set_error_literal(&result->problem,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG,_("Availability changed on the server. Compare your draft before saving."));goto done;}
  if(!result->current->property_known || (result->current->inbox_privileges_known && !result->current->inbox_write_properties)) {g_set_error_literal(&result->problem,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("The server restricts changes to this availability property"));goto done;}
  if(!bound(registry,source,base,&result->problem) || (cancel && g_cancellable_set_error_if_cancelled(cancel,&result->problem))) goto done;
  {
    g_autoptr(EXmlDocument) xml=e_xml_document_new(E_WEBDAV_NS_DAV,"propertyupdate");e_xml_document_add_namespaces(xml,"C",E_WEBDAV_NS_CALDAV,NULL);
    e_xml_document_start_element(xml,NULL,calendar ? "set":"remove");e_xml_document_start_element(xml,NULL,"prop");e_xml_document_start_element(xml,E_WEBDAV_NS_CALDAV,"calendar-availability");if(text) e_xml_document_write_string(xml,text);
    e_xml_document_end_element(xml);e_xml_document_end_element(xml);e_xml_document_end_element(xml);
    g_autofree gchar *body=e_xml_document_get_content(xml,NULL);guint status=0;result->submitted=TRUE;
    g_autoptr(GByteArray) bytes=request(session,"PROPPATCH",base->inbox,body,"application/xml; charset=utf-8",NULL,NULL,FALSE,lock ? cwc_dav_lock_token(lock):NULL,&status,NULL,cancel,&result->problem);
    if(status>=300 && status<=599 && !g_error_matches(result->problem,G_IO_ERROR,G_IO_ERROR_CANCELLED)) {g_clear_error(&result->problem);http_error(status,&result->problem);}
    result->acknowledged=bytes && (status==204 || (status==207 && property_reply(bytes,base->inbox,&result->problem)));
    result->uncertain=!result->acknowledged && (status<300 || status>=500);
    if(!result->acknowledged && !result->problem) http_error(status,&result->problem);
    cwc_availability_remote_free(result->current);result->current=NULL;g_autoptr(GError) read_error=NULL;
    if(bound(registry,source,base,&read_error)) result->current=property_snapshot(session,base,NULL,&read_error);
    result->verified=property_applied(result->current,calendar);
    if(!result->verified && !result->problem) {
      if(read_error) result->problem=g_steal_pointer(&read_error);
      else g_set_error_literal(&result->problem,G_IO_ERROR,G_IO_ERROR_PENDING,_("Review the server's current availability before retrying this change"));
    }
  }
done:
  if(lock) cwc_dav_lock_release(lock,NULL,&result->unlock_problem);
  return result;
}
gboolean cwc_availability_property_unlock(ESourceRegistry *registry,ESource *source,const CwcAvailabilityRemote *base,GCancellable *cancel,GError **error) {
  if(!bound(registry,source,base,error)) return FALSE;
  if(!base->inbox) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Select the scheduling inbox for this saved server lock"));return FALSE;}
  return cwc_dav_lock_recover(registry,source,base->inbox,base->binding,cancel,error);
}
