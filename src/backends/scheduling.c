/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/scheduling.h"
#include "backends/free-busy.h"
#include "backends/dav-collections.h"
#include "backends/source-settings.h"
#include "calendar/people.h"
#include <libxml/uri.h>
#include <glib/gi18n-lib.h>
#include <string.h>
void cwc_scheduling_free(CwcScheduling *s) { if(!s) return; g_free(s->principal); g_free(s->inbox); g_free(s->outbox); g_ptr_array_unref(s->addresses); g_clear_pointer(&s->other_addresses,g_ptr_array_unref); g_free(s); }
static gboolean same_address(const gchar *left,const gchar *right) {
  g_autofree gchar *a=cwc_free_busy_email(left,NULL),*b=cwc_free_busy_email(right,NULL); return a && b ? !g_ascii_strcasecmp(a,b):!g_strcmp0(left,right);
}
static gchar *calendar_address(const gchar *text) {
  const gchar *fields[CWC_PERSON_FIELDS]={0}; fields[CWC_PERSON_ADDRESS]=text; g_autoptr(ICalProperty) person=cwc_person_build(NULL,FALSE,fields,NULL); return person ? g_strdup(i_cal_property_get_attendee(person)):NULL;
}
static guint port(xmlURIPtr uri) { return uri->port>0 ? (guint)uri->port:!g_ascii_strcasecmp(uri->scheme ?: "","https") ? 443:80; }
static gchar *endpoint(const gchar *base,const gchar *href,GError **error) {
  xmlChar *full=xmlBuildURI(BAD_CAST href,BAD_CAST base); xmlURIPtr origin=xmlParseURI(base),target=full ? xmlParseURI((const gchar *)full):NULL; gchar *result=NULL;
  if(origin && target && origin->scheme && target->scheme && origin->server && target->server && !target->user && !target->fragment && (!g_ascii_strcasecmp(target->scheme,"http") || !g_ascii_strcasecmp(target->scheme,"https")) && !g_ascii_strcasecmp(origin->scheme,target->scheme) && !g_ascii_strcasecmp(origin->server,target->server) && port(origin)==port(target)) result=g_strdup((const gchar *)full);
  if(origin) xmlFreeURI(origin);
  if(target) xmlFreeURI(target);
  xmlFree(full);
  if(!result) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server advertised an invalid or different-origin scheduling endpoint"));
  return result;
}
static xmlNode *child(xmlNode *parent,const gchar *space,const gchar *name,guint *count) {
  xmlNode *found=NULL; *count=0; for(xmlNode *node=parent ? parent->children:NULL;node;node=node->next) if(node->type==XML_ELEMENT_NODE && node->ns && xmlStrEqual(node->ns->href,BAD_CAST space) && xmlStrEqual(node->name,BAD_CAST name)) { (*count)++; found=node; } return found;
}
typedef struct { CwcScheduling *result; const gchar *origin; gboolean principal_query; GError *error; } Discovery;
static gboolean properties(EWebDAVSession *session G_GNUC_UNUSED,xmlNode *node,
#if EDS_CHECK_VERSION(3,46,0)
 const GUri *request,
#else
 const SoupURI *request,
#endif
 const gchar *href G_GNUC_UNUSED,guint status,gpointer data) {
  Discovery *d=data; if(status!=200 || d->error) return TRUE;
#if EDS_CHECK_VERSION(3,46,0)
  g_autofree gchar *base=g_uri_to_string_partial((GUri *)request,G_URI_HIDE_USERINFO);
#else
  g_autofree gchar *base=soup_uri_to_string((SoupURI *)request,FALSE);
#endif
  const gchar *names[]={"current-user-principal","schedule-inbox-URL","schedule-outbox-URL"}; gchar **slots[]={&d->result->principal,&d->result->inbox,&d->result->outbox};
  for(guint k=0;k<3;k++) {
    if((d->principal_query && k==0) || (!d->principal_query && k>0)) continue;
    guint count=0; xmlNode *property=child(node,k ? E_WEBDAV_NS_CALDAV:E_WEBDAV_NS_DAV,names[k],&count); if(!count) continue;
    guint href_count=0; xmlNode *value=child(property,E_WEBDAV_NS_DAV,"href",&href_count); const gchar *text=value ? (const gchar *)e_xml_get_node_text(value):NULL;
    if(count!=1 || href_count!=1 || !text || !*text || *slots[k]) { g_set_error_literal(&d->error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned ambiguous scheduling properties")); return TRUE; }
    g_autofree gchar *resolved=endpoint(base,text,&d->error); if(resolved) *slots[k]=endpoint(d->origin,resolved,&d->error); if(d->error) return TRUE;
  }
  if(!d->principal_query) return TRUE;
  guint count=0; xmlNode *set=child(node,E_WEBDAV_NS_CALDAV,"calendar-user-address-set",&count); if(count>1) { g_set_error_literal(&d->error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned ambiguous scheduling properties")); return TRUE; }
  for(xmlNode *value=set ? set->children:NULL;value;value=value->next) {
    if(value->type!=XML_ELEMENT_NODE || !value->ns || !xmlStrEqual(value->ns->href,BAD_CAST E_WEBDAV_NS_DAV) || !xmlStrEqual(value->name,BAD_CAST "href")) continue;
    const gchar *text=(const gchar *)e_xml_get_node_text(value); g_autofree gchar *address=text ? calendar_address(text):NULL;
    if(!address) {
      xmlChar *resolved=text ? xmlBuildURI(BAD_CAST text,BAD_CAST base):NULL;
      xmlURIPtr uri=resolved ? xmlParseURI((const gchar *)resolved):NULL;
      gboolean valid=uri && uri->scheme && *uri->scheme && g_ascii_strcasecmp(uri->scheme,"mailto") && !strpbrk(text," \t\r\n");
      if(uri) xmlFreeURI(uri);
      if(!valid) {xmlFree(resolved);g_set_error_literal(&d->error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned an invalid scheduling address"));return TRUE;}
      gboolean duplicate=FALSE;for(guint k=0;k<d->result->other_addresses->len;k++) if(!g_strcmp0((const gchar *)resolved,d->result->other_addresses->pdata[k])) duplicate=TRUE;
      if(!duplicate) g_ptr_array_add(d->result->other_addresses,g_strdup((const gchar *)resolved));
      xmlFree(resolved);
    } else {
      gboolean duplicate=FALSE; for(guint k=0;k<d->result->addresses->len;k++) if(same_address(address,d->result->addresses->pdata[k])) duplicate=TRUE;
      if(!duplicate) g_ptr_array_add(d->result->addresses,g_steal_pointer(&address));
    }
  }
  return TRUE;
}
static gboolean discover_properties(EWebDAVSession *session,const gchar *url,gboolean principal,Discovery *data,GCancellable *cancel,GError **error) {
  g_autoptr(EXmlDocument) xml=e_xml_document_new(E_WEBDAV_NS_DAV,"propfind"); e_xml_document_add_namespaces(xml,"C",E_WEBDAV_NS_CALDAV,NULL); e_xml_document_start_element(xml,NULL,"prop");
  if(principal) { e_xml_document_add_empty_element(xml,E_WEBDAV_NS_CALDAV,"calendar-user-address-set"); e_xml_document_add_empty_element(xml,E_WEBDAV_NS_CALDAV,"schedule-inbox-URL"); e_xml_document_add_empty_element(xml,E_WEBDAV_NS_CALDAV,"schedule-outbox-URL"); }
  else e_xml_document_add_empty_element(xml,NULL,"current-user-principal");
  e_xml_document_end_element(xml);
  data->principal_query=principal;
  if(!e_webdav_session_propfind_sync(session,url,E_WEBDAV_DEPTH_THIS,xml,properties,data,cancel,error)) { g_clear_error(&data->error); return FALSE; }
  if(data->error) { g_propagate_error(error,g_steal_pointer(&data->error)); return FALSE; } return TRUE;
}
CwcScheduling *cwc_scheduling_discover_for_source(ESourceRegistry *registry,ESource *source,GCancellable *cancel,GError **error) {
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,cancel,error); if(!session) return NULL;
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source); g_autoptr(GHashTable) capabilities=NULL,allows=NULL;
  if(!e_webdav_session_options_sync(session,settings->url,&capabilities,&allows,cancel,error)) return NULL;
  g_autoptr(CwcScheduling) result=g_new0(CwcScheduling,1); result->addresses=g_ptr_array_new_with_free_func(g_free); result->other_addresses=g_ptr_array_new_with_free_func(g_free);
  result->automatic=capabilities && g_hash_table_contains(capabilities,"calendar-auto-schedule"); result->legacy=capabilities && g_hash_table_contains(capabilities,"calendar-schedule"); result->availability=capabilities && g_hash_table_contains(capabilities,"calendar-availability"); if(!result->automatic && !result->legacy && !result->availability) return g_steal_pointer(&result);
  Discovery query={.result=result,.origin=settings->url}; if(!discover_properties(session,settings->url,FALSE,&query,cancel,error)) return NULL;
  if(!result->principal) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("The server did not advertise a scheduling principal")); return NULL; }
  if(!discover_properties(session,result->principal,TRUE,&query,cancel,error)) return NULL;
  return g_steal_pointer(&result);
}
CwcScheduling *cwc_scheduling_discover(ECalClient *client,GCancellable *cancel,GError **error) {
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,error); if(!registry) return NULL;
  return cwc_scheduling_discover_for_source(registry,e_client_get_source(E_CLIENT(client)),cancel,error);
}
static gchar *identity(const CwcScheduling *s,const gchar *requested,GError **error) {
  if(requested && *requested) { g_autofree gchar *address=calendar_address(requested); for(guint k=0;address && k<s->addresses->len;k++) if(same_address(address,s->addresses->pdata[k])) return g_strdup(s->addresses->pdata[k]); }
  else if(s->addresses->len==1) return g_strdup(s->addresses->pdata[0]);
  g_autoptr(GString) choices=g_string_new(NULL); for(guint k=0;k<s->addresses->len;k++) { if(k) g_string_append(choices,", "); g_string_append(choices,s->addresses->pdata[k]); }
  if(!choices->len) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("The server did not advertise a scheduling address"));
  else g_set_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Choose a scheduling address from this account: %s"),choices->str);
  return NULL;
}
static gboolean status_success(const gchar *status) {
  const gchar *semicolon=status ? strchr(status,';'):NULL; if(!semicolon || semicolon-status<3 || status[0]!='2' || status[1]!='.') return FALSE;
  for(const gchar *p=status+2;p<semicolon;p++) { if(!g_ascii_isdigit(*p) && *p!='.') return FALSE; if(*p=='.' && (p+1==semicolon || !g_ascii_isdigit(p[1]))) return FALSE; }
  return g_ascii_isdigit(status[2]);
}
static GPtrArray *responses(const GByteArray *bytes,const GPtrArray *addresses,const gchar *uid,const gchar *organizer,gint64 start,gint64 end,GError **error) {
  g_autoptr(GPtrArray) results=NULL; g_autoptr(GHashTable) seen=NULL;
  xmlDoc *doc=bytes ? e_xml_parse_data(bytes->data,bytes->len):NULL; if(!doc) goto invalid;
  xmlNode *root=xmlDocGetRootElement(doc); if(!root || !root->ns || !xmlStrEqual(root->ns->href,BAD_CAST E_WEBDAV_NS_CALDAV) || !xmlStrEqual(root->name,BAD_CAST "schedule-response")) { xmlFreeDoc(doc); goto invalid; }
  results=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_free_busy_free); seen=g_hash_table_new(g_direct_hash,g_direct_equal); gboolean valid=TRUE;
  for(guint k=0;k<addresses->len;k++) { CwcFreeBusy *fb=cwc_free_busy_new(addresses->pdata[k],start,end); fb->message=g_strdup(_("No scheduling response for this participant")); g_ptr_array_add(results,fb); }
  for(xmlNode *response=root->children;response && valid;response=response->next) {
    if(response->type!=XML_ELEMENT_NODE || !response->ns || !xmlStrEqual(response->ns->href,BAD_CAST E_WEBDAV_NS_CALDAV) || !xmlStrEqual(response->name,BAD_CAST "response")) continue;
    guint recipients=0,hrefs=0,statuses=0,datasets=0; xmlNode *recipient=child(response,E_WEBDAV_NS_CALDAV,"recipient",&recipients),*href=child(recipient,E_WEBDAV_NS_DAV,"href",&hrefs),*status_node=child(response,E_WEBDAV_NS_CALDAV,"request-status",&statuses),*dataset=child(response,E_WEBDAV_NS_CALDAV,"calendar-data",&datasets);
    const gchar *uri=href ? (const gchar *)e_xml_get_node_text(href):NULL,*status=status_node ? (const gchar *)e_xml_get_node_text(status_node):NULL; CwcFreeBusy *fb=NULL;
    for(guint k=0;uri && k<results->len;k++) { CwcFreeBusy *candidate=results->pdata[k]; if(same_address(uri,candidate->address)) fb=candidate; }
    if(recipients!=1 || hrefs!=1 || statuses!=1 || datasets>1 || !status || !*status || !fb || g_hash_table_contains(seen,fb)) { valid=FALSE; break; }
    g_hash_table_add(seen,fb); g_free(fb->message); fb->message=g_strdup(status);
    if(!status_success(status)) continue;
    const gchar *text=dataset ? (const gchar *)e_xml_get_node_text(dataset):NULL; g_autoptr(ICalComponent) calendar=text ? i_cal_component_new_from_string(text):NULL;
    g_autoptr(ICalComponent) component=calendar && i_cal_component_isa(calendar)==I_CAL_VCALENDAR_COMPONENT && i_cal_component_count_components(calendar,I_CAL_VFREEBUSY_COMPONENT)==1 ? i_cal_component_get_first_component(calendar,I_CAL_VFREEBUSY_COMPONENT):NULL;
    gboolean matches=component && i_cal_component_count_properties(component,I_CAL_UID_PROPERTY)==1 && !g_strcmp0(i_cal_component_get_uid(component),uid);
    if(calendar && (i_cal_component_count_properties(calendar,I_CAL_METHOD_PROPERTY)>1 || (i_cal_component_count_properties(calendar,I_CAL_METHOD_PROPERTY) && i_cal_component_get_method(calendar)!=I_CAL_METHOD_REPLY))) matches=FALSE;
    if(component && (i_cal_component_count_properties(component,I_CAL_ORGANIZER_PROPERTY)>1 || i_cal_component_count_properties(component,I_CAL_ATTENDEE_PROPERTY)>1)) matches=FALSE;
    g_autoptr(ICalProperty) sender=component ? i_cal_component_get_first_property(component,I_CAL_ORGANIZER_PROPERTY):NULL;
    if(sender && !same_address(i_cal_property_get_organizer(sender),organizer)) matches=FALSE;
    ICalProperty *person=component ? i_cal_component_get_first_property(component,I_CAL_ATTENDEE_PROPERTY):NULL;
    while(person) { if(!same_address(i_cal_property_get_attendee(person),fb->address)) matches=FALSE; g_object_unref(person); person=i_cal_component_get_next_property(component,I_CAL_ATTENDEE_PROPERTY); }
    g_autoptr(GError) failure=NULL;
    if(!matches || !cwc_free_busy_add(fb,calendar,&failure)) { g_free(fb->message); fb->message=g_strdup(failure ? failure->message : _("The scheduling response does not match this request")); continue; }
    if(!fb->coverage->len) fb->complete=TRUE;
    g_clear_pointer(&fb->message,g_free);
  }
  xmlFreeDoc(doc); if(valid) return g_steal_pointer(&results);
  g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned an invalid scheduling response")); return NULL;
invalid:
  g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned an invalid scheduling response")); return NULL;
}
GPtrArray *cwc_scheduling_free_busy(ECalClient *client,const CwcScheduling *s,const gchar *requested,const GPtrArray *addresses,gint64 start,gint64 end,GCancellable *cancel,GError **error) {
  if(!s->outbox) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("The server did not advertise a scheduling outbox")); return NULL; }
  g_autofree gchar *organizer=identity(s,requested,error); if(!organizer) return NULL;
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,error); if(!registry) return NULL; g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,e_client_get_source(E_CLIENT(client)),cancel,error); if(!session) return NULL;
  g_autoptr(ICalComponent) calendar=i_cal_component_new_vcalendar(),fb=i_cal_component_new_vfreebusy(); g_autoptr(ICalProperty) version=i_cal_property_new_version("2.0"),prodid=i_cal_property_new_prodid("-//Clock with CalDAV//EN"),org=i_cal_property_new_organizer(organizer); i_cal_component_add_property(calendar,version); i_cal_component_add_property(calendar,prodid); i_cal_component_set_method(calendar,I_CAL_METHOD_REQUEST);
  g_autofree gchar *uid=g_uuid_string_random(); i_cal_component_set_uid(fb,uid); i_cal_component_add_property(fb,org); ICalTimezone *utc=i_cal_timezone_get_utc_timezone(); g_autoptr(ICalTime) now=i_cal_time_new_current_with_zone(utc),from=i_cal_time_new_from_timet_with_zone(start,FALSE,utc),to=i_cal_time_new_from_timet_with_zone(end,FALSE,utc); i_cal_component_set_dtstamp(fb,now); i_cal_component_set_dtstart(fb,from); i_cal_component_set_dtend(fb,to);
  for(guint k=0;k<addresses->len;k++) { const gchar *fields[CWC_PERSON_FIELDS]={0}; fields[CWC_PERSON_ADDRESS]=addresses->pdata[k]; g_autoptr(ICalProperty) attendee=cwc_person_build(NULL,FALSE,fields,error); if(!attendee) return NULL; i_cal_component_add_property(fb,attendee); }
  i_cal_component_add_component(calendar,fb); g_autofree gchar *text=cwc_component_serialize(calendar); g_autoptr(GByteArray) bytes=NULL;
#if EDS_CHECK_VERSION(3,46,0)
  if(!e_webdav_session_post_sync(session,s->outbox,text,strlen(text),E_WEBDAV_CONTENT_TYPE_CALENDAR,NULL,NULL,NULL,&bytes,cancel,error)) return NULL;
#else
  if(!e_webdav_session_post_with_content_type_sync(session,s->outbox,text,strlen(text),E_WEBDAV_CONTENT_TYPE_CALENDAR,NULL,&bytes,cancel,error)) return NULL;
#endif
  return responses(bytes,addresses,uid,organizer,start,end,error);
}
