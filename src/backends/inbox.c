/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/inbox.h"
#include "backends/scheduling.h"
#include "backends/dav-collections.h"
#include "calendar/meeting.h"
#include "calendar/people.h"
#include <libxml/uri.h>
#include <glib/gi18n-lib.h>
#include <string.h>
CwcInboxMessage *cwc_inbox_message_ref(CwcInboxMessage *m) { g_atomic_int_inc(&m->refs); return m; }
void cwc_inbox_message_unref(CwcInboxMessage *m) {
  if(!m || !g_atomic_int_dec_and_test(&m->refs)) return;
  g_free(m->source); g_free(m->principal); g_free(m->inbox); g_free(m->href); g_free(m->etag); g_free(m->text); g_free(m->uid); g_free(m->summary); g_free(m->method); g_clear_object(&m->calendar); g_clear_object(&m->identity); g_clear_error(&m->error); g_free(m);
}
static void parse_message(CwcInboxMessage *m) {
  g_autoptr(ICalProperty) version=NULL,method=NULL;
  g_autoptr(GHashTable) identities=NULL;
  if(!m->text || !g_utf8_validate(m->text,-1,NULL)) goto invalid;
  m->calendar=i_cal_component_new_from_string(m->text);
  if(!m->calendar || i_cal_component_isa(m->calendar)!=I_CAL_VCALENDAR_COMPONENT || i_cal_component_count_errors(m->calendar) ||
    i_cal_component_count_properties(m->calendar,I_CAL_METHOD_PROPERTY)!=1 || i_cal_component_count_properties(m->calendar,I_CAL_VERSION_PROPERTY)!=1) goto invalid;
  cwc_people_restore_resource(m->calendar,m->text);
  version=i_cal_component_get_first_property(m->calendar,I_CAL_VERSION_PROPERTY); method=i_cal_component_get_first_property(m->calendar,I_CAL_METHOD_PROPERTY);
  if(g_strcmp0(i_cal_property_get_version(version),"2.0")) goto invalid;
  m->method=i_cal_property_get_value_as_string(method); if(!m->method || !*m->method) goto invalid;
  ICalComponentKind kind=I_CAL_NO_COMPONENT; guint count=0;
  identities=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  ICalComponent *comp=i_cal_component_get_first_component(m->calendar,I_CAL_ANY_COMPONENT);
  while(comp) {
    ICalComponentKind current=i_cal_component_isa(comp); gboolean valid=TRUE;
    if(current!=I_CAL_VTIMEZONE_COMPONENT) {
      valid=current==I_CAL_VEVENT_COMPONENT || current==I_CAL_VTODO_COMPONENT || current==I_CAL_VJOURNAL_COMPONENT || current==I_CAL_VFREEBUSY_COMPONENT;
      const gchar *uid=i_cal_component_get_uid(comp);
      if(!uid || !*uid || (kind!=I_CAL_NO_COMPONENT && kind!=current) || (m->uid && g_strcmp0(uid,m->uid))) valid=FALSE;
      g_autofree gchar *rid=cwc_component_rid(comp);
      if(g_hash_table_contains(identities,rid ?: "")) valid=FALSE;
      if(valid) { g_hash_table_add(identities,g_strdup(rid ?: "")); kind=current; count++; if(!m->uid) m->uid=g_strdup(uid); if(!m->identity || !e_cal_util_component_is_instance(comp)) { g_set_object(&m->identity,comp); g_free(m->summary); m->summary=g_strdup(i_cal_component_get_summary(comp)); } }
    }
    g_object_unref(comp); if(!valid) goto invalid;
    comp=i_cal_component_get_next_component(m->calendar,I_CAL_ANY_COMPONENT);
  }
  if(count) return;
invalid:
  g_set_error_literal(&m->error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The inbox message contains invalid scheduling data"));
}
CwcInboxMessage *cwc_inbox_message_new(const gchar *source,const gchar *inbox,const gchar *href,const gchar *etag,const gchar *text) {
  CwcInboxMessage *m=g_new0(CwcInboxMessage,1); m->refs=1; m->source=g_strdup(source); m->inbox=g_strdup(inbox); m->href=g_strdup(href); m->etag=g_strdup(etag); m->text=g_strdup(text); parse_message(m); return m;
}
static guint port(xmlURIPtr uri) { return uri->port>0 ? uri->port:!g_ascii_strcasecmp(uri->scheme ?: "","https") ? 443:80; }
gchar *cwc_inbox_resource_uri(const gchar *inbox,const gchar *href,GError **error) {
  xmlChar *full=inbox && href ? xmlBuildURI(BAD_CAST href,BAD_CAST inbox):NULL;
  xmlURIPtr base=inbox ? xmlParseURI(inbox):NULL,target=full ? xmlParseURI((const gchar *)full):NULL; gchar *result=NULL;
  if(base && target && base->scheme && target->scheme && base->server && target->server && base->path && target->path &&
    !target->user && !target->fragment && (!g_ascii_strcasecmp(target->scheme,"http") || !g_ascii_strcasecmp(target->scheme,"https")) &&
    !g_ascii_strcasecmp(base->scheme,target->scheme) && !g_ascii_strcasecmp(base->server,target->server) && port(base)==port(target) && !g_strcmp0(base->query_raw,target->query_raw)) {
    g_autofree gchar *prefix=g_str_has_suffix(base->path,"/") ? g_strdup(base->path):g_strconcat(base->path,"/",NULL);
    if(g_str_has_prefix(target->path,prefix)) {
      const gchar *name=target->path+strlen(prefix); g_autofree gchar *decoded=g_uri_unescape_string(name,NULL);
      if(*name && decoded && *decoded && !strpbrk(decoded,"/\\\r\n") && strcmp(decoded,".") && strcmp(decoded,"..")) result=g_strdup((const gchar *)full);
    }
  }
  if(base) xmlFreeURI(base);
  if(target) xmlFreeURI(target);
  xmlFree(full);
  if(!result) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned a resource outside the scheduling inbox"));
  return result;
}
#if EDS_CHECK_VERSION(3,46,0)
static gchar *message_uri(SoupMessage *message) { return g_uri_to_string(soup_message_get_uri(message)); }
#else
static gchar *message_uri(SoupMessage *message) { return soup_uri_to_string(soup_message_get_uri(message),FALSE); }
#endif
typedef struct { gchar *uri; GCancellable *cancel; gboolean redirected; } Request;
static void restarted(SoupMessage *message,Request *r) { g_autofree gchar *uri=message_uri(message); if(g_strcmp0(uri,r->uri)) { r->redirected=TRUE; g_cancellable_cancel(r->cancel); } }
static void cancelled(GCancellable *parent G_GNUC_UNUSED,gpointer child) { g_cancellable_cancel(child); }
static GByteArray *request(EWebDAVSession *session,const gchar *verb,const gchar *uri,const gchar *etag,const gchar *body,GCancellable *cancel,GError **error) {
  g_autoptr(CwcHttpMessage) message=e_webdav_session_new_message(session,verb,uri,error); if(!message) return NULL;
#if EDS_CHECK_VERSION(3,46,0)
  SoupMessageHeaders *headers=soup_message_get_request_headers(message);
#else
  SoupMessageHeaders *headers=message->request_headers;
#endif
  if(etag) soup_message_headers_replace(headers,"If-Match",etag);
  if(body) {
    soup_message_headers_replace(headers,"Depth","1");
#if EDS_CHECK_VERSION(3,46,0)
    e_soup_session_util_set_message_request_body_from_data(message,TRUE,"application/xml; charset=utf-8",body,strlen(body),NULL);
#else
    soup_message_set_request(message,"application/xml; charset=utf-8",SOUP_MEMORY_COPY,body,strlen(body));
#endif
  }
  g_autoptr(GCancellable) child=g_cancellable_new(); gulong connected=cancel ? g_cancellable_connect(cancel,G_CALLBACK(cancelled),child,NULL):0;
  Request r={message_uri(message),child,FALSE}; gulong restart_id=g_signal_connect(message,"restarted",G_CALLBACK(restarted),&r);
  GByteArray *bytes=e_soup_session_send_message_simple_sync(E_SOUP_SESSION(session),message,child,error);
  g_signal_handler_disconnect(message,restart_id);
  if(connected) g_cancellable_disconnect(cancel,connected);
  g_free(r.uri);
  if(r.redirected) { g_clear_pointer(&bytes,g_byte_array_unref); g_clear_error(error); g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The inbox endpoint changed; refresh its discovery before continuing")); }
  if(bytes) {
#if EDS_CHECK_VERSION(3,46,0)
    guint status=soup_message_get_status(message);
#else
    guint status=message->status_code;
#endif
    if(body ? status!=207:(status!=200 && status!=204)) { g_byte_array_unref(bytes); bytes=NULL; g_set_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Unexpected inbox response: HTTP %u"),status); }
  }
  return bytes;
}
static EWebDAVSession *session_open(ECalClient *client,CwcScheduling **scheduling,GCancellable *cancel,GError **error) {
  *scheduling=NULL;
  ESource *source=e_client_get_source(E_CLIENT(client));
  if(g_strcmp0(e_source_backend_get_backend_name(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR)),"caldav")) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("This account does not advertise an automatic scheduling inbox")); return NULL; }
  *scheduling=cwc_scheduling_discover(client,cancel,error); if(!*scheduling) return NULL;
  if(!(*scheduling)->automatic || !(*scheduling)->inbox) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("This account does not advertise an automatic scheduling inbox")); return NULL; }
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,error); return registry ? cwc_dav_session_open(registry,e_client_get_source(E_CLIENT(client)),cancel,error):NULL;
}
static xmlNode *unique(xmlNode *parent,const gchar *ns,const gchar *name,gboolean *valid) {
  xmlNode *found=NULL; for(xmlNode *n=parent ? parent->children:NULL;n;n=n->next) if(e_xml_is_element_name(n,ns,name)) { if(found) *valid=FALSE; found=n; } return found;
}
static gchar *plain(xmlNode *node,gboolean *valid) {
  if(!node) return NULL;
  GString *text=g_string_new(NULL);
  for(xmlNode *part=node->children;part;part=part->next) {
    if(part->type==XML_TEXT_NODE || part->type==XML_CDATA_SECTION_NODE) g_string_append(text,(const gchar *)part->content);
    else if(part->type!=XML_COMMENT_NODE) *valid=FALSE;
  }
  return g_string_free(text,FALSE);
}
GPtrArray *cwc_inbox_read(ECalClient *client,GCancellable *cancel,GError **error) {
  g_autoptr(GHashTable) seen=NULL;
  g_autoptr(CwcScheduling) scheduling=NULL; g_autoptr(EWebDAVSession) session=session_open(client,&scheduling,cancel,error); if(!session) return NULL;
  const gchar *body="<C:calendar-query xmlns:C=\"urn:ietf:params:xml:ns:caldav\" xmlns:D=\"DAV:\"><D:prop><D:getetag/><C:calendar-data/></D:prop><C:filter><C:comp-filter name=\"VCALENDAR\"/></C:filter></C:calendar-query>";
  g_autoptr(GByteArray) bytes=request(session,"REPORT",scheduling->inbox,NULL,body,cancel,error); if(!bytes) return NULL;
  xmlDoc *doc=e_xml_parse_data(bytes->data,bytes->len); if(!doc) goto invalid;
  xmlNode *root=xmlDocGetRootElement(doc); if(doc->intSubset || doc->extSubset || !e_xml_is_element_name(root,E_WEBDAV_NS_DAV,"multistatus")) { xmlFreeDoc(doc); goto invalid; }
  GPtrArray *messages=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_inbox_message_unref);
  seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  for(xmlNode *response=root->children;response;response=response->next) {
    if(!e_xml_is_element_name(response,E_WEBDAV_NS_DAV,"response")) continue;
    gboolean valid=TRUE; xmlNode *href_node=unique(response,E_WEBDAV_NS_DAV,"href",&valid); g_autofree gchar *href=plain(href_node,&valid);
    g_autofree gchar *uri=href && valid ? cwc_inbox_resource_uri(scheduling->inbox,href,error):NULL;
    if(!uri || g_hash_table_contains(seen,uri)) { if(!error || !*error) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned ambiguous inbox resources")); g_ptr_array_unref(messages); xmlFreeDoc(doc); return NULL; }
    g_hash_table_add(seen,g_strdup(uri));
    g_autofree gchar *etag=NULL,*text=NULL;
    for(xmlNode *block=response->children;block;block=block->next) {
      if(!e_xml_is_element_name(block,E_WEBDAV_NS_DAV,"propstat")) continue;
      xmlNode *status=unique(block,E_WEBDAV_NS_DAV,"status",&valid),*prop=unique(block,E_WEBDAV_NS_DAV,"prop",&valid); guint code=0;
      g_autofree gchar *status_text=plain(status,&valid);
      if(!status_text || !soup_headers_parse_status_line(status_text,NULL,&code,NULL)) valid=FALSE;
      if(code!=200) continue;
      xmlNode *tag=unique(prop,E_WEBDAV_NS_DAV,"getetag",&valid),*data=unique(prop,E_WEBDAV_NS_CALDAV,"calendar-data",&valid);
      if(tag) { if(etag) valid=FALSE; g_free(etag); etag=plain(tag,&valid); }
      if(data) { if(text) valid=FALSE; g_free(text); text=plain(data,&valid); }
    }
    CwcInboxMessage *message=cwc_inbox_message_new(e_source_get_uid(e_client_get_source(E_CLIENT(client))),scheduling->inbox,uri,etag,text); message->principal=g_strdup(scheduling->principal);
    if(!valid || !cwc_meeting_tag_valid(etag)) { g_clear_error(&message->error); g_set_error_literal(&message->error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,valid ? _("The inbox message has no valid strong ETag"):_("The server returned ambiguous inbox resources")); g_clear_pointer(&message->etag,g_free); }
    g_ptr_array_add(messages,message);
  }
  xmlFreeDoc(doc); return messages;
invalid:
  g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned an invalid inbox response")); return NULL;
}
static gboolean acknowledge(ECalClient *client,const CwcInboxMessage *message,gboolean missing_ok,GCancellable *cancel,GError **error) {
  if(!message || g_strcmp0(message->source,e_source_get_uid(e_client_get_source(E_CLIENT(client)))) || !cwc_meeting_tag_valid(message->etag) || !message->text || (missing_ok && !message->principal)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Reload this inbox message before acknowledging it")); return FALSE; }
  g_autoptr(CwcScheduling) scheduling=NULL; g_autoptr(EWebDAVSession) session=session_open(client,&scheduling,cancel,error); if(!session) return FALSE;
  if(message->principal && g_strcmp0(message->principal,scheduling->principal)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("The calendar connection changed; review this acknowledgement")); return FALSE; }
  g_autofree gchar *uri=cwc_inbox_resource_uri(scheduling->inbox,message->href,error); if(!uri) return FALSE;
  if(g_strcmp0(scheduling->inbox,message->inbox)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The inbox endpoint changed; refresh its discovery before continuing")); return FALSE; }
  g_autoptr(GByteArray) result=request(session,"DELETE",uri,message->etag,NULL,cancel,error);
  if(!result && missing_ok && error && *error && (*error)->domain==E_SOUP_SESSION_ERROR && ((*error)->code==404 || (*error)->code==410)) { g_clear_error(error); return TRUE; }
  return result!=NULL;
}

gboolean cwc_inbox_acknowledge(ECalClient *client,const CwcInboxMessage *message,GCancellable *cancel,GError **error) { return acknowledge(client,message,FALSE,cancel,error); }
gboolean cwc_inbox_acknowledge_if_present(ECalClient *client,const CwcInboxMessage *message,GCancellable *cancel,GError **error) { return acknowledge(client,message,TRUE,cancel,error); }
