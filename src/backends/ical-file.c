/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/ical-file.h"
#include "backends/edit.h"
#include "backends/dav-collections.h"
#include "backends/source-settings.h"
#include "calendar/bundle.h"
#include "calendar/people.h"
#include <glib/gi18n-lib.h>
#include <string.h>
#include <stdio.h>
gboolean cwc_calendar_export_series(ECalClient *client, const gchar *uid, GFile *file, GCancellable *cancel, GError **error) {
  if (!uid || !*uid) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Select a saved event to export")); return FALSE; }
  g_autoptr(CwcFamily) family = cwc_calendar_family_read(client, uid, cancel, error); if (!family) return FALSE;
  if (!family->family->len) { g_set_error_literal(error, E_CAL_CLIENT_ERROR, E_CAL_CLIENT_ERROR_OBJECT_NOT_FOUND, _("The saved event is no longer available")); return FALSE; }
  g_autoptr(ICalComponent) calendar = cwc_calendar_family_calendar(client, family->calendar, family->family);
  g_autofree gchar *text = cwc_component_serialize(calendar);
  /* Replacement commits a complete file; failed reads leave the destination intact. */
  return g_file_replace_contents(file, text, strlen(text), NULL, FALSE, G_FILE_CREATE_PRIVATE, NULL, cancel, error);
}

typedef struct { GPtrArray *resources; } Collection;
static guint response_status(xmlNode *parent) {
  const gchar *text=(const gchar *)e_xml_find_child_and_get_text(parent,E_WEBDAV_NS_DAV,"status"); guint code=0;
  if(text) sscanf(text,"%*s %u",&code);
  return code;
}
static gboolean collect_document(xmlDoc *document,Collection *collection,GError **error) {
  g_autoptr(GHashTable) hrefs=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  xmlNode *root=xmlDocGetRootElement(document);
  if(!root || !root->ns || !xmlStrEqual(root->ns->href,BAD_CAST E_WEBDAV_NS_DAV) || !xmlStrEqual(root->name,BAD_CAST "multistatus")) goto invalid;
  if(e_xml_find_child(root,E_WEBDAV_NS_DAV,"error")) goto invalid;
  for(xmlNode *response=root->children;response;response=response->next) {
    if(response->type!=XML_ELEMENT_NODE || !response->ns || !xmlStrEqual(response->ns->href,BAD_CAST E_WEBDAV_NS_DAV) || !xmlStrEqual(response->name,BAD_CAST "response")) continue;
    const gchar *href=(const gchar *)e_xml_find_child_and_get_text(response,E_WEBDAV_NS_DAV,"href"); if(!href || !*href || g_hash_table_contains(hrefs,href) || e_xml_find_child(response,E_WEBDAV_NS_DAV,"error")) goto invalid;
    g_hash_table_add(hrefs,g_strdup(href));
    guint status=response_status(response); if(status && status!=200) { g_set_error(error,G_IO_ERROR,G_IO_ERROR_FAILED,_("Reading calendar resource %s failed (HTTP %u)"),href,status); return FALSE; }
    gboolean found=FALSE;
    for(xmlNode *part=response->children;part;part=part->next) {
      if(part->type!=XML_ELEMENT_NODE || !part->ns || !xmlStrEqual(part->ns->href,BAD_CAST E_WEBDAV_NS_DAV) || !xmlStrEqual(part->name,BAD_CAST "propstat")) continue;
      status=response_status(part); if(status!=200) { g_set_error(error,G_IO_ERROR,G_IO_ERROR_FAILED,_("Reading calendar resource %s failed (HTTP %u)"),href,status); return FALSE; }
      xmlNode *prop=e_xml_find_child(part,E_WEBDAV_NS_DAV,"prop");
      const gchar *text=prop ? (const gchar *)e_xml_find_child_and_get_text(prop,E_WEBDAV_NS_CALDAV,"calendar-data") : NULL;
      ICalComponent *resource=text ? i_cal_component_new_from_string(text) : NULL;
      if(found || !resource || i_cal_component_isa(resource)!=I_CAL_VCALENDAR_COMPONENT || i_cal_component_count_errors(resource)) { g_clear_object(&resource); g_set_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Calendar resource %s contains invalid data"),href); return FALSE; }
      cwc_people_restore_resource(resource,text);
      g_ptr_array_add(collection->resources,resource); found=TRUE;
    }
    if(!found) goto invalid;
  }
  return TRUE;
invalid:
  g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned an incomplete calendar report")); return FALSE;
}
GPtrArray *cwc_dav_read_components(ECalClient *client,const gchar *kind,GCancellable *cancel,GError **error) {
  ESource *source=e_client_get_source(E_CLIENT(client));
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,error); if(!registry) return NULL;
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,cancel,error); if(!session) return NULL;
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);
  g_autoptr(EXmlDocument) xml=e_xml_document_new(E_WEBDAV_NS_CALDAV,"calendar-query"); e_xml_document_add_namespaces(xml,"D",E_WEBDAV_NS_DAV,NULL);
  e_xml_document_start_element(xml,E_WEBDAV_NS_DAV,"prop"); e_xml_document_add_empty_element(xml,E_WEBDAV_NS_CALDAV,"calendar-data"); e_xml_document_end_element(xml);
  e_xml_document_start_element(xml,NULL,"filter"); e_xml_document_start_element(xml,NULL,"comp-filter"); e_xml_document_add_attribute(xml,NULL,"name","VCALENDAR");
  e_xml_document_start_element(xml,NULL,"comp-filter"); e_xml_document_add_attribute(xml,NULL,"name",kind); for(guint k=0;k<3;k++) e_xml_document_end_element(xml);
  g_autoptr(GByteArray) bytes=NULL;
  if(!e_webdav_session_report_sync(session,settings->url,E_WEBDAV_DEPTH_THIS_AND_CHILDREN,xml,NULL,NULL,NULL,&bytes,cancel,error)) return NULL;
  xmlDoc *document=bytes ? e_xml_parse_data(bytes->data,bytes->len) : NULL;
  if(!document) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned an incomplete calendar report")); return NULL; }
  Collection result={.resources=g_ptr_array_new_with_free_func(g_object_unref)}; gboolean ok=collect_document(document,&result,error); xmlFreeDoc(document);
  if(!ok) { g_ptr_array_unref(result.resources); return NULL; } return result.resources;
}
GPtrArray *cwc_calendar_read_resources(ECalClient *client,GCancellable *cancel,GError **error) {
  ESource *source=e_client_get_source(E_CLIENT(client));
  if(!g_strcmp0(e_source_backend_get_backend_name(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR)),"caldav")) {
    return cwc_dav_read_components(client,"VEVENT",cancel,error);
  }
  GSList *list=NULL; if(!e_cal_client_get_object_list_sync(client,"#t",&list,cancel,error)) return NULL;
  g_autoptr(GPtrArray) objects=g_ptr_array_new_with_free_func(g_object_unref); for(GSList *it=list;it;it=it->next) g_ptr_array_add(objects,it->data); g_slist_free(list);
  if(cwc_calendar_is_local(client)) for(guint k=0;k<objects->len;k++) cwc_people_restore_local(objects->pdata[k]);
  g_autoptr(GHashTable) groups=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,(GDestroyNotify)g_ptr_array_unref);
  for(guint k=0;k<objects->len;k++) {
    ICalComponent *component=objects->pdata[k]; const gchar *uid=i_cal_component_get_uid(component);
    if(!uid || !*uid) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("A stored event requires a UID")); return NULL; }
    GPtrArray *family=g_hash_table_lookup(groups,uid); if(!family) { family=g_ptr_array_new(); g_hash_table_insert(groups,g_strdup(uid),family); } g_ptr_array_add(family,component);
  }
  GPtrArray *resources=g_ptr_array_new_with_free_func(g_object_unref); GHashTableIter iter; gpointer value; g_hash_table_iter_init(&iter,groups);
  while(g_hash_table_iter_next(&iter,NULL,&value)) { if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) { g_ptr_array_unref(resources); return NULL; } g_ptr_array_add(resources,cwc_calendar_family_calendar(client,NULL,value)); }
  return resources;
}
gboolean cwc_calendar_export_all(ECalClient *client,GFile *file,guint *count,GCancellable *cancel,GError **error) {
  if(count) *count=0;
  g_autoptr(GPtrArray) resources=cwc_calendar_read_resources(client,cancel,error); if(!resources) return FALSE;
  g_autoptr(ICalComponent) calendar=cwc_ical_bundle(resources,error); if(!calendar) return FALSE;
  if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) return FALSE;
  g_autofree gchar *text=cwc_component_serialize(calendar);
  gboolean ok=g_file_replace_contents(file,text,strlen(text),NULL,FALSE,G_FILE_CREATE_PRIVATE,NULL,cancel,error); if(ok && count) *count=resources->len; return ok;
}
