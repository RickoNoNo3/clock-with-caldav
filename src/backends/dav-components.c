/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/dav-components.h"
#include "backends/attachment.h"
#include <glib/gi18n-lib.h>
#include <libxml/uri.h>
#include <string.h>
static gboolean invalid(GError **error) {if(!error || !*error) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned ambiguous calendar component information"));return FALSE;}
static gboolean target(EWebDAVSession *session,const gchar *url,GError **error) {
  ESource *source=e_soup_session_get_source(E_SOUP_SESSION(session));
  g_autoptr(ESource) candidate=url ? cwc_dav_source("",url,NULL,error):NULL;if(!candidate) return FALSE;
  ESourceWebdav *dav=e_source_get_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND);
#if EDS_CHECK_VERSION(3,46,0)
  g_autoptr(GUri) uri=e_source_webdav_dup_uri(dav);g_autofree gchar *origin=uri ? g_uri_to_string_partial(uri,G_URI_HIDE_USERINFO):NULL;
#else
  SoupURI *uri=e_source_webdav_dup_uri(dav);if(uri) {soup_uri_set_user(uri,NULL);soup_uri_set_password(uri,NULL);}g_autofree gchar *origin=uri ? soup_uri_to_string(uri,FALSE):NULL;if(uri) soup_uri_free(uri);
#endif
  xmlURIPtr parsed=xmlParseURI(url);gboolean ok=parsed && !parsed->fragment && !parsed->user && parsed->path && *parsed->path && cwc_attachment_same_origin(origin,url);if(parsed) xmlFreeURI(parsed);
  if(!ok) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("Choose a calendar collection from this account's credential origin"));
  return ok;
}
static GByteArray *request(EWebDAVSession *session,const gchar *method,const gchar *url,const gchar *body,guint *status,GCancellable *cancel,GError **error) {
  *status=0;if(!target(session,url,error)) return NULL;
  g_autoptr(CwcHttpMessage) message=e_webdav_session_new_message(session,method,url,error);if(!message) return NULL;cwc_attachment_http_single_request(message);
#if EDS_CHECK_VERSION(3,46,0)
  SoupMessageHeaders *headers=soup_message_get_request_headers(message);e_soup_session_util_set_message_request_body_from_data(message,TRUE,"application/xml; charset=utf-8",body,strlen(body),NULL);
#else
  SoupMessageHeaders *headers=message->request_headers;soup_message_set_request(message,"application/xml; charset=utf-8",SOUP_MEMORY_COPY,body,strlen(body));
#endif
  if(!strcmp(method,"PROPFIND")) soup_message_headers_replace(headers,"Depth","0");
  if(!strcmp(method,"MKCALENDAR")) soup_message_headers_replace(headers,"If-None-Match","*");
  g_autoptr(GInputStream) stream=e_soup_session_send_message_sync(E_SOUP_SESSION(session),message,cancel,error);
#if EDS_CHECK_VERSION(3,46,0)
  *status=soup_message_get_status(message);
#else
  *status=message->status_code;
#endif
  if(!stream) return *status>=200 && *status<300 && (!error || !*error) ? g_byte_array_new():NULL;
  g_autoptr(GByteArray) data=g_byte_array_new();guint8 block[8192];gssize size;
  while((size=g_input_stream_read(stream,block,sizeof block,cancel,error))>0) {if(data->len+size>16*1024*1024) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NO_SPACE,_("The calendar component response exceeds the supported size"));return NULL;}g_byte_array_append(data,block,size);}
  return size<0 ? NULL:g_steal_pointer(&data);
}
static xmlNode *unique(xmlNode *parent,const gchar *ns,const gchar *name,gboolean *ok) {
  xmlNode *found=NULL;for(xmlNode *n=parent ? parent->children:NULL;n;n=n->next) if(e_xml_is_element_name(n,ns,name)) {if(found) *ok=FALSE;found=n;}return found;
}
static gchar *plain(xmlNode *node,gboolean *ok) {
  GString *s=g_string_new(NULL);for(xmlNode *n=node ? node->children:NULL;n;n=n->next) if(n->type==XML_TEXT_NODE || n->type==XML_CDATA_SECTION_NODE) g_string_append(s,(const gchar *)n->content);else if(n->type!=XML_COMMENT_NODE) *ok=FALSE;return g_string_free(s,FALSE);
}
/* A server may encode '@' or UTF-8 path bytes differently from the source.
 * Preserve encoded separators so distinct collection paths cannot alias. */
static gboolean collection_matches(const gchar *url,const gchar *response) {
  if(!response) return FALSE;
  if(!strcmp(url,response)) return TRUE;
  if(!cwc_attachment_same_origin(url,response)) return FALSE;
  g_autofree gchar *a=g_uri_unescape_string(url,"/?#"),*b=g_uri_unescape_string(response,"/?#");
  if(!a || !b) return FALSE;
  gsize n=strlen(a),m=strlen(b);
  return !strcmp(a,b) || (n>1 && a[n-1]=='/' && m==n-1 && !strncmp(a,b,m));
}
static xmlNode *property(xmlNode *response,const gchar *name,gboolean *ok,guint *status) {
  xmlNode *found=NULL;*status=0;
  for(xmlNode *n=response->children;n;n=n->next) if(e_xml_is_element_name(n,E_WEBDAV_NS_DAV,"propstat")) {
    xmlNode *prop=unique(n,E_WEBDAV_NS_DAV,"prop",ok),*value=unique(prop,E_WEBDAV_NS_CALDAV,name,ok);
    if(!value && !strcmp(name,"resourcetype")) value=unique(prop,E_WEBDAV_NS_DAV,name,ok);
    if(!value) continue;
    if(found) *ok=FALSE;
    found=value;g_autofree gchar *line=plain(unique(n,E_WEBDAV_NS_DAV,"status",ok),ok);
    if(!line || !(g_str_has_prefix(line,"HTTP/1.1 ") || g_str_has_prefix(line,"HTTP/1.0 ")) || strlen(line)<12 || !g_ascii_isdigit(line[9]) || !g_ascii_isdigit(line[10]) || !g_ascii_isdigit(line[11]) || (line[12] && line[12]!=' ')) *ok=FALSE;
    else *status=(line[9]-'0')*100+(line[10]-'0')*10+line[11]-'0';
  }
  return found;
}
gboolean cwc_dav_components_read(EWebDAVSession *session,const gchar *url,CwcDavComponents *out,GCancellable *cancel,GError **error) {
  *out=(CwcDavComponents){0};guint status=0;const gchar *body="<D:propfind xmlns:D='DAV:' xmlns:C='urn:ietf:params:xml:ns:caldav'><D:prop><D:resourcetype/><C:supported-calendar-component-set/></D:prop></D:propfind>";
  g_autoptr(GByteArray) data=request(session,"PROPFIND",url,body,&status,cancel,error);if(!data) return FALSE;
  if(status!=207) {g_set_error(error,E_SOUP_SESSION_ERROR,status,_("Calendar component query failed: HTTP %u"),status);return FALSE;}
  xmlDoc *doc=data->len ? e_xml_parse_data(data->data,data->len):NULL;if(!doc || doc->intSubset || doc->extSubset || !e_xml_is_element_name(xmlDocGetRootElement(doc),E_WEBDAV_NS_DAV,"multistatus")) {if(doc) xmlFreeDoc(doc);return invalid(error);}
  gboolean ok=TRUE;xmlNode *response=unique(xmlDocGetRootElement(doc),E_WEBDAV_NS_DAV,"response",&ok);g_autofree gchar *href=plain(unique(response,E_WEBDAV_NS_DAV,"href",&ok),&ok);xmlChar *resolved=xmlBuildURI(BAD_CAST href,BAD_CAST url);
  if(!response || !collection_matches(url,(const gchar *)resolved)) ok=FALSE;xmlFree(resolved);
  xmlNode *kind=ok ? property(response,"resourcetype",&ok,&status):NULL;if(!kind || status!=200) ok=FALSE;
  if(ok) out->calendar=e_xml_find_child(kind,E_WEBDAV_NS_CALDAV,"calendar")!=NULL;
  xmlNode *set=ok ? property(response,"supported-calendar-component-set",&ok,&status):NULL;
  if(ok && !set) ok=FALSE;
  if(ok && status==200) {
    out->known=TRUE;for(xmlNode *n=set->children;n;n=n->next) if(e_xml_is_element_name(n,E_WEBDAV_NS_CALDAV,"comp")) {
      xmlChar *name=xmlGetProp(n,BAD_CAST "name");if(!name) {ok=FALSE;break;}
      if(xmlStrEqual(name,BAD_CAST "VEVENT")) out->supports|=E_WEBDAV_RESOURCE_SUPPORTS_EVENTS;
      else if(xmlStrEqual(name,BAD_CAST "VTODO")) out->supports|=E_WEBDAV_RESOURCE_SUPPORTS_TASKS;
      else if(xmlStrEqual(name,BAD_CAST "VJOURNAL")) out->supports|=E_WEBDAV_RESOURCE_SUPPORTS_MEMOS;
      else if(xmlStrEqual(name,BAD_CAST "VAVAILABILITY")) out->supports|=CWC_DAV_SUPPORTS_AVAILABILITY;
      xmlFree(name);
    }
  } else if(ok && status!=404 && status!=403) ok=FALSE;
  xmlFreeDoc(doc);return ok || invalid(error);
}
static void value(EXmlDocument *xml,const gchar *ns,const gchar *name,const gchar *text) {e_xml_document_start_element(xml,ns,name);e_xml_document_write_string(xml,text ?: "");e_xml_document_end_element(xml);}
gboolean cwc_dav_components_create(EWebDAVSession *session,const gchar *url,const gchar *name,const gchar *description,const gchar *color,guint32 supports,GCancellable *cancel,GError **error) {
  const guint32 flags[]={E_WEBDAV_RESOURCE_SUPPORTS_EVENTS,E_WEBDAV_RESOURCE_SUPPORTS_TASKS,E_WEBDAV_RESOURCE_SUPPORTS_MEMOS,CWC_DAV_SUPPORTS_AVAILABILITY};const gchar *names[]={"VEVENT","VTODO","VJOURNAL","VAVAILABILITY"};guint32 allowed=0;for(guint i=0;i<G_N_ELEMENTS(flags);i++) allowed|=flags[i];
  if(!supports || (supports & ~allowed)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Select at least one supported calendar component"));return FALSE;}
  g_autoptr(EXmlDocument) xml=e_xml_document_new(E_WEBDAV_NS_CALDAV,"mkcalendar");e_xml_document_add_namespaces(xml,"D",E_WEBDAV_NS_DAV,"I",E_WEBDAV_NS_ICAL,NULL);e_xml_document_start_element(xml,E_WEBDAV_NS_DAV,"set");e_xml_document_start_element(xml,E_WEBDAV_NS_DAV,"prop");value(xml,E_WEBDAV_NS_DAV,"displayname",name);value(xml,E_WEBDAV_NS_CALDAV,"calendar-description",description);value(xml,E_WEBDAV_NS_ICAL,"calendar-color",color);e_xml_document_start_element(xml,E_WEBDAV_NS_CALDAV,"supported-calendar-component-set");
  for(guint i=0;i<G_N_ELEMENTS(flags);i++) if(supports & flags[i]) {e_xml_document_start_element(xml,E_WEBDAV_NS_CALDAV,"comp");e_xml_document_add_attribute(xml,NULL,"name",names[i]);e_xml_document_end_element(xml);}
  e_xml_document_end_element(xml);e_xml_document_end_element(xml);e_xml_document_end_element(xml);g_autofree gchar *body=e_xml_document_get_content(xml,NULL);guint status=0;
  g_autoptr(GError) problem=NULL;g_autoptr(GByteArray) reply=request(session,"MKCALENDAR",url,body,&status,cancel,&problem);
  if(reply && status==201) return TRUE;
  if(g_error_matches(problem,G_IO_ERROR,G_IO_ERROR_CANCELLED)) {g_propagate_error(error,g_steal_pointer(&problem));return FALSE;}
  /* A lost response can follow creation; confirm this fixed random target. */
  if(!status || status>=500) {CwcDavComponents current;if(cwc_dav_components_read(session,url,&current,cancel,NULL) && current.calendar && current.known && (current.supports & supports)==supports) return TRUE;}
  if(problem) g_propagate_error(error,g_steal_pointer(&problem));else g_set_error(error,E_SOUP_SESSION_ERROR,status,_("Calendar creation failed: HTTP %u"),status);return FALSE;
}
