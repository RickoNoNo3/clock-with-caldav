/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/free-busy.h"
#include "backends/scheduling.h"
#include "backends/dav-collections.h"
#include "backends/source-settings.h"
#include "calendar/people.h"
#include "calendar/recurrence.h"
#include "calendar/bundle.h"
#include "backends/ical-file.h"
#include <glib/gi18n-lib.h>
#include <string.h>
static gboolean range(gint64 start,gint64 end,GError **error) {
  g_autoptr(GDateTime) from=g_date_time_new_from_unix_utc(start),to=g_date_time_new_from_unix_utc(end);
  if(from && to && end>start && (gint64)(time_t)start==start && (gint64)(time_t)end==end) return TRUE;
  g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Choose a valid free/busy time range")); return FALSE;
}
gchar *cwc_free_busy_email(const gchar *input,GError **error) {
  const gchar *fields[CWC_PERSON_FIELDS]={0}; fields[CWC_PERSON_ADDRESS]=input ?: "";
  g_autoptr(ICalProperty) person=cwc_person_build(NULL,FALSE,fields,error); if(!person) return NULL;
  const gchar *uri=i_cal_property_get_attendee(person);
  if(!uri || g_ascii_strncasecmp(uri,"mailto:",7) || strchr(uri+7,'?') || strchr(uri+7,',')) goto invalid;
  gchar *email=g_uri_unescape_string(uri+7,NULL); if(!email || !*email || !strchr(email,'@') || !g_utf8_validate(email,-1,NULL)) { g_free(email); goto invalid; }
  for(const gchar *p=email;*p;p=g_utf8_next_char(p)) if(g_unichar_iscntrl(g_utf8_get_char(p)) || g_unichar_isspace(g_utf8_get_char(p))) { g_free(email); goto invalid; }
  return email;
invalid:
  g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Participant availability requires an email address")); return NULL;
}
/* Current collection reads supply VEVENT and stored VFREEBUSY periods.
 * Completeness follows successful reads and shared validation of every resource. */
static CwcFreeBusy *from_server_events(ECalClient *client,gint64 start,gint64 end,gboolean fallback,GCancellable *cancel,GError **error) {
  g_autoptr(GPtrArray) resources=cwc_calendar_read_resources(client,cancel,error); if(!resources) return NULL;
  g_autoptr(ICalComponent) calendar=cwc_ical_bundle(resources,error); if(!calendar) return NULL;
  ICalComponent *component=i_cal_component_get_first_component(calendar,I_CAL_VTIMEZONE_COMPONENT);
  while(component) { ICalTimezone *zone=i_cal_timezone_new(); g_autoptr(ICalComponent) copy=cwc_component_clone(component); gboolean valid=i_cal_timezone_set_component(zone,copy); if(valid) e_timezone_cache_add_timezone(E_TIMEZONE_CACHE(client),zone); g_object_unref(zone); g_object_unref(component); if(!valid) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned an invalid time zone")); return NULL; } component=i_cal_component_get_next_component(calendar,I_CAL_VTIMEZONE_COMPONENT); }
  g_autoptr(GHashTable) families=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,(GDestroyNotify)g_ptr_array_unref);
  component=i_cal_component_get_first_component(calendar,I_CAL_VEVENT_COMPONENT);
  while(component) { const gchar *uid=i_cal_component_get_uid(component); GPtrArray *family=g_hash_table_lookup(families,uid); if(!family) { family=g_ptr_array_new_with_free_func(g_object_unref); g_hash_table_insert(families,g_strdup(uid),family); } g_ptr_array_add(family,component); component=i_cal_component_get_next_component(calendar,I_CAL_VEVENT_COMPONENT); }
  g_autoptr(GPtrArray) events=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_event_free); GHashTableIter iter; gpointer value; g_hash_table_iter_init(&iter,families);
  while(g_hash_table_iter_next(&iter,NULL,&value)) if(!cwc_recurrence_expand(client,value,start,end,events,cancel,error)) return NULL;
  if(g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
  g_autoptr(CwcFreeBusy) result=cwc_free_busy_from_events(events,start,end);
  g_autoptr(GPtrArray) stored=cwc_dav_read_components(client,"VFREEBUSY",cancel,error); if(!stored) return NULL;
  for(guint k=0;k<stored->len;k++) if(!cwc_free_busy_add(result,stored->pdata[k],error)) return NULL;
  result->complete=TRUE;
  if(fallback) result->message=g_strdup(_("Availability was computed from current server calendar data because the free/busy report was unusable.")); return g_steal_pointer(&result);
}
CwcFreeBusy *cwc_calendar_free_busy(ECalClient *client,gint64 start,gint64 end,GCancellable *cancel,GError **error) {
  if(!range(start,end,error) || g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
  ESource *source=e_client_get_source(E_CLIENT(client));
  if(cwc_calendar_is_local(client)) {
    g_autoptr(GPtrArray) events=cwc_calendar_query(client,start,end,cancel,error); if(!events) return NULL;
    return cwc_free_busy_from_events(events,start,end);
  }
  ESourceBackend *backend=e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR);
  if(g_strcmp0(e_source_backend_get_backend_name(backend),"caldav")) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("Select a local or CalDAV calendar for this query")); return NULL; }
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,error); if(!registry) return NULL;
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,cancel,error); if(!session) return NULL;
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);
  g_autoptr(EXmlDocument) xml=e_xml_document_new(E_WEBDAV_NS_CALDAV,"free-busy-query"); e_xml_document_start_element(xml,NULL,"time-range"); e_xml_document_add_attribute_time_ical(xml,NULL,"start",start); e_xml_document_add_attribute_time_ical(xml,NULL,"end",end); e_xml_document_end_element(xml);
  g_autoptr(GByteArray) bytes=NULL; g_autofree gchar *content_type=NULL;
  if(!e_webdav_session_report_sync(session,settings->url,E_WEBDAV_DEPTH_THIS_AND_CHILDREN,xml,NULL,NULL,&content_type,&bytes,cancel,error)) return NULL;
  g_autoptr(GError) failure=NULL; g_autoptr(CwcFreeBusy) result=NULL;
  if(bytes && bytes->len && !memchr(bytes->data,0,bytes->len) && g_utf8_validate((const gchar *)bytes->data,bytes->len,NULL)) {
    g_autofree gchar *text=g_strndup((const gchar *)bytes->data,bytes->len); g_autoptr(ICalComponent) root=i_cal_component_new_from_string(text);
    if(root && i_cal_component_isa(root)==I_CAL_VCALENDAR_COMPONENT && i_cal_component_count_components(root,I_CAL_VFREEBUSY_COMPONENT)==1) result=cwc_free_busy_parse(text,NULL,start,end,&failure);
  }
  if(!result) return from_server_events(client,start,end,TRUE,cancel,error);
  /* A successful RFC 4791 collection report covers the requested range even
   * when the returned VFREEBUSY omits its optional enclosing DTSTART/DTEND. */
  if(!result->coverage->len) result->complete=TRUE;
  return g_steal_pointer(&result);
}
CwcFreeBusy *cwc_calendar_scheduled_busy(ECalClient *client,gint64 start,gint64 end,GCancellable *cancel,GError **error) {
  if(!range(start,end,error) || g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
  if(cwc_calendar_is_local(client)) {g_autoptr(GPtrArray) events=cwc_calendar_query(client,start,end,cancel,error);return events ? cwc_free_busy_from_events(events,start,end):NULL;}
  ESource *source=e_client_get_source(E_CLIENT(client));const gchar *backend=e_source_backend_get_backend_name(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR));
  if(g_strcmp0(backend,"caldav")) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("Select a local or CalDAV calendar for this query"));return NULL;}
  return from_server_events(client,start,end,FALSE,cancel,error);
}
static gboolean subject(ICalComponent *component,const gchar *email) {
  ICalPropertyKind kind=i_cal_component_count_properties(component,I_CAL_ATTENDEE_PROPERTY) ? I_CAL_ATTENDEE_PROPERTY:I_CAL_ORGANIZER_PROPERTY;
  if(i_cal_component_count_properties(component,kind)!=1) return FALSE;
  g_autoptr(ICalProperty) person=i_cal_component_get_first_property(component,kind); if(!person) return FALSE;
  const gchar *uri=kind==I_CAL_ATTENDEE_PROPERTY ? i_cal_property_get_attendee(person):i_cal_property_get_organizer(person);
  g_autofree gchar *address=cwc_free_busy_email(uri,NULL); return address && !g_ascii_strcasecmp(email,address);
}
GPtrArray *cwc_participants_free_busy_as(ECalClient *client,const gchar *identity,const gchar *const *users,gint64 start,gint64 end,GCancellable *cancel,GError **error) {
  if(!range(start,end,error)) return NULL;
  g_autoptr(GPtrArray) addresses=g_ptr_array_new_with_free_func(g_free),results=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_free_busy_free);
  for(guint k=0;users && users[k];k++) {
    gchar *email=cwc_free_busy_email(users[k],error); if(!email) return NULL; gboolean duplicate=FALSE;
    for(guint j=0;j<addresses->len;j++) if(!g_ascii_strcasecmp(email,addresses->pdata[j])) duplicate=TRUE;
    if(duplicate) g_free(email); else g_ptr_array_add(addresses,email);
  }
  if(!addresses->len) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Add at least one participant to query")); return NULL; }
  ESource *source=e_client_get_source(E_CLIENT(client));
  if(!g_strcmp0(e_source_backend_get_backend_name(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR)),"caldav")) {
    g_autoptr(CwcScheduling) scheduling=cwc_scheduling_discover(client,cancel,error); if(!scheduling) return NULL;
    if(scheduling->automatic || scheduling->legacy) return cwc_scheduling_free_busy(client,scheduling,identity,addresses,start,end,cancel,error);
  }
  if(start<=0) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("The participant query interface requires dates after 1970")); return NULL; }
  for(guint k=0;k<addresses->len;k++) {
    if(g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
    const gchar *email=addresses->pdata[k]; CwcFreeBusy *result=cwc_free_busy_new(email,start,end); g_ptr_array_add(results,result);
    GSList user={(gpointer)email,NULL},*components=NULL; g_autoptr(GError) failure=NULL;
    gboolean success=e_cal_client_get_free_busy_sync(client,start,end,&user,&components,cancel,&failure);
    if(success) for(GSList *it=components;it;it=it->next) {
      ICalComponent *component=e_cal_component_get_icalcomponent(it->data);
      if(subject(component,email) && !cwc_free_busy_add(result,component,&failure)) break;
    }
    g_slist_free_full(components,g_object_unref);
    if(failure) { result->message=g_strdup(failure->message); result->complete=FALSE; }
    if(g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
  }
  return g_steal_pointer(&results);
}

GPtrArray *cwc_participants_free_busy(ECalClient *client,const gchar *const *users,gint64 start,gint64 end,GCancellable *cancel,GError **error) {
  return cwc_participants_free_busy_as(client,NULL,users,start,end,cancel,error);
}
