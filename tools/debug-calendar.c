/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/dav-collections.h"
#include "backends/source-settings.h"
#include "backends/dav-sync-source.h"
#include <stdio.h>

static void structure(xmlNode *node, guint depth) {
  for(xmlNode *n=node;n;n=n->next) {
    if(n->type!=XML_ELEMENT_NODE) continue;
    g_print("%*s%s",depth*2,"",n->name);
    if(!xmlStrcmp(n->name,BAD_CAST "status")) {xmlChar *value=xmlNodeGetContent(n);g_print("=%s",value);xmlFree(value);}
    if(!xmlStrcmp(n->name,BAD_CAST "sync-token")) {xmlChar *value=xmlNodeGetContent(n);g_print(" bytes=%zu uri=%d",value?strlen((const gchar *)value):0,value?strchr((const gchar *)value,':')!=NULL:0);xmlFree(value);}
    g_print("\n");
    if(xmlStrcmp(n->name,BAD_CAST "calendar-data")) structure(n->children,depth+1);
  }
}
int main(int argc,char **argv) {
  g_autoptr(GError) error=NULL;
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);
  if(!registry) {g_printerr("Registry: %s\n",error->message);return 1;}
  GList *sources=e_source_registry_list_sources(registry,E_SOURCE_EXTENSION_CALENDAR);
  for(GList *it=sources;it;it=it->next) {
    ESource *source=it->data;if(!e_source_registry_check_enabled(registry,source)) continue;
    if(argc>2 && strcmp(argv[2],e_source_get_uid(source))) continue;
    g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);if(!settings->remote) continue;
    g_print("Calendar: %s [%s]\n",e_source_get_display_name(source),e_source_get_uid(source));
    g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,NULL,&error);
    if(!session) {g_print("Session: %s\n",error->message);g_clear_error(&error);continue;}
    const gchar *body="<D:propfind xmlns:D='DAV:' xmlns:C='urn:ietf:params:xml:ns:caldav'><D:prop><D:resourcetype/><C:supported-calendar-component-set/></D:prop></D:propfind>";
    g_autoptr(CwcHttpMessage) message=e_webdav_session_new_message(session,"PROPFIND",settings->url,&error);
    if(!message) {g_clear_error(&error);continue;}
#if EDS_CHECK_VERSION(3,46,0)
    soup_message_headers_replace(soup_message_get_request_headers(message),"Depth","0");
    e_soup_session_util_set_message_request_body_from_data(message,TRUE,"application/xml",body,strlen(body),NULL);
#else
    soup_message_headers_replace(message->request_headers,"Depth","0");
    soup_message_set_request(message,"application/xml",SOUP_MEMORY_COPY,body,strlen(body));
#endif
    g_autoptr(GByteArray) bytes=e_soup_session_send_message_simple_sync(E_SOUP_SESSION(session),message,NULL,&error);
    if(bytes) {xmlDoc *doc=e_xml_parse_data(bytes->data,bytes->len);if(doc) {structure(xmlDocGetRootElement(doc),0);xmlFreeDoc(doc);}}
    else {g_print("Properties: %s\n",error->message);g_clear_error(&error);}
    CwcDavComponents components={0};gboolean ok=cwc_dav_components_read(session,settings->url,&components,NULL,&error);
    g_print("Components: %s %s\n",ok?"OK":"FAIL",error?error->message:"");g_clear_error(&error);
    if(argc>1) {
      g_autoptr(EXmlDocument) full=e_xml_document_new(E_WEBDAV_NS_CALDAV,"calendar-query");
      e_xml_document_add_namespaces(full,"D",E_WEBDAV_NS_DAV,NULL);
      e_xml_document_start_element(full,E_WEBDAV_NS_DAV,"prop");e_xml_document_add_empty_element(full,E_WEBDAV_NS_DAV,"getetag");e_xml_document_end_element(full);
      e_xml_document_start_element(full,NULL,"filter");e_xml_document_start_element(full,NULL,"comp-filter");e_xml_document_add_attribute(full,NULL,"name","VCALENDAR");e_xml_document_start_element(full,NULL,"comp-filter");e_xml_document_add_attribute(full,NULL,"name","VEVENT");e_xml_document_end_element(full);e_xml_document_end_element(full);e_xml_document_end_element(full);
      GByteArray *listing=NULL;
      e_webdav_session_report_sync(session,settings->url,E_WEBDAV_DEPTH_THIS_AND_CHILDREN,full,NULL,NULL,NULL,&listing,NULL,&error);
      if(listing) {xmlDoc *doc=e_xml_parse_data(listing->data,listing->len);guint count=0;if(doc) {for(xmlNode *n=xmlDocGetRootElement(doc)->children;n;n=n->next) if(e_xml_is_element_name(n,E_WEBDAV_NS_DAV,"response")) count++;xmlFreeDoc(doc);}g_print("Full event inventory: %u\n",count);g_byte_array_unref(listing);}g_clear_error(&error);
      if(!strcmp(argv[1],"--inspect")) continue;
      g_autoptr(EXmlDocument) request=e_xml_document_new(E_WEBDAV_NS_DAV,"sync-collection");
      e_xml_document_add_empty_element(request,NULL,"sync-token");
      e_xml_document_start_element(request,NULL,"sync-level");e_xml_document_write_string(request,"1");e_xml_document_end_element(request);
      e_xml_document_start_element(request,NULL,"prop");e_xml_document_add_empty_element(request,NULL,"getetag");e_xml_document_end_element(request);
      g_autoptr(GByteArray) report=cwc_dav_sync_report(session,settings->url,request,NULL,&error);
      if(report) {xmlDoc *doc=e_xml_parse_data(report->data,report->len);if(doc) {structure(xmlDocGetRootElement(doc),0);xmlFreeDoc(doc);}}
      g_clear_error(&error);
      CwcDavSyncResult *result=cwc_dav_sync_source(registry,source,NULL,&error);
      g_print("Sync: %s resources=%u %s\n",result?"OK":"FAIL",result?result->resources:0,error?error->message:"");g_clear_error(&error);
      g_free(result);
    }
    g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);
    if(!client) {g_print("Connect: %s\n",error->message);g_clear_error(&error);continue;}
    g_autoptr(GDateTime) now=g_date_time_new_now_local(),end=g_date_time_add_months(now,2),start=g_date_time_add_months(now,-1);
    CwcQueryInfo info={0};g_autoptr(GPtrArray) events=cwc_calendar_query_pending_full(client,g_date_time_to_unix(start),g_date_time_to_unix(end),NULL,&info,NULL,&error);
    g_print("Query: %s events=%u saved=%d %s %s\n",events?"OK":"FAIL",events?events->len:0,info.saved_copy,info.message?:"",error?error->message:"");g_free(info.message);g_clear_error(&error);
  }
  g_list_free_full(sources,g_object_unref);return 0;
}
