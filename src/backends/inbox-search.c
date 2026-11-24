/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/inbox.h"
#include "backends/scheduling.h"
#include "backends/source-settings.h"
#include "calendar/meeting.h"
#include <libxml/uri.h>
#include <glib/gi18n-lib.h>
#include <string.h>
#if !HAVE_AUTOPTR_ICALTIMEZONE
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ICalTimezone,g_object_unref)
#endif
static void event_free(gpointer data) {
  CwcInboxEvent *event=data; g_free(event->calendar_uid); g_free(event->name); g_free(event->url); g_free(event->color); cwc_edit_version_free(event->version); g_clear_object(&event->start_zone); g_clear_object(&event->end_zone); g_free(event);
}
void cwc_inbox_search_free(CwcInboxSearch *search) { if(!search) return; g_ptr_array_unref(search->events); g_string_free(search->errors,TRUE); g_free(search); }
static guint port(xmlURIPtr uri) { return uri->port>0 ? (guint)uri->port:!g_ascii_strcasecmp(uri->scheme ?: "","https") ? 443:80; }
static gboolean same_uri(const gchar *left,const gchar *right,gboolean origin_only) {
  xmlURIPtr a=left ? xmlParseURIRaw(left,1):NULL,b=right ? xmlParseURIRaw(right,1):NULL;
  gboolean same=a && b && a->scheme && b->scheme && a->server && b->server && !g_ascii_strcasecmp(a->scheme,b->scheme) && !g_ascii_strcasecmp(a->server,b->server) && port(a)==port(b) &&
    (origin_only || (!g_strcmp0(a->path,b->path) && !g_strcmp0(a->query_raw,b->query_raw)));
  if(a) xmlFreeURI(a);
  if(b) xmlFreeURI(b);
  return same;
}
static ICalTimezone *zone_for(ECalClient *client,ICalComponent *component,ICalPropertyKind kind,GCancellable *cancel,GError **error) {
  g_autoptr(ICalProperty) property=i_cal_component_get_first_property(component,kind);
  if(!property && kind==I_CAL_DTEND_PROPERTY) return zone_for(client,component,I_CAL_DTSTART_PROPERTY,cancel,error);
  g_autoptr(ICalParameter) parameter=property ? i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER):NULL;
  if(parameter) return cwc_timezone_copy(e_cal_client_tzlookup_cb(i_cal_parameter_get_tzid(parameter),client,cancel,error));
  g_autoptr(ICalTime) time=kind==I_CAL_DTSTART_PROPERTY ? i_cal_component_get_dtstart(component):i_cal_component_get_dtend(component);
  return time && i_cal_time_is_utc(time) ? cwc_timezone_copy(i_cal_timezone_get_utc_timezone()):time ? cwc_timezone_copy(i_cal_time_get_timezone(time)):NULL;
}
static gboolean same_organizer(ICalComponent *message,ICalComponent *event) {
  if(i_cal_component_count_properties(message,I_CAL_ORGANIZER_PROPERTY)!=1 || i_cal_component_count_properties(event,I_CAL_ORGANIZER_PROPERTY)!=1) return FALSE;
  g_autoptr(ICalProperty) expected=i_cal_component_get_first_property(message,I_CAL_ORGANIZER_PROPERTY),actual=i_cal_component_get_first_property(event,I_CAL_ORGANIZER_PROPERTY);
  return cwc_meeting_address_equal(i_cal_property_get_organizer(expected),i_cal_property_get_organizer(actual));
}
CwcInboxSearch *cwc_inbox_find_events(ECalClient *origin,const CwcInboxMessage *message,GCancellable *cancel,GError **error) {
  ESource *origin_source=e_client_get_source(E_CLIENT(origin));
  if(g_strcmp0(e_source_backend_get_backend_name(e_source_get_extension(origin_source,E_SOURCE_EXTENSION_CALENDAR)),"caldav")) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("This account does not advertise an automatic scheduling inbox")); return NULL; }
  if(!message || message->error || !message->identity || i_cal_component_isa(message->identity)!=I_CAL_VEVENT_COMPONENT ||
    g_strcmp0(message->source,e_source_get_uid(e_client_get_source(E_CLIENT(origin))))) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Reload this inbox message before opening its event")); return NULL; }
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,error); if(!registry) return NULL;
  g_autoptr(ESource) active=e_source_registry_ref_source(registry,message->source);
  if(!active || !e_source_registry_check_enabled(registry,active)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("Enable the calendar account before saving changes")); return NULL; }
  g_autoptr(CwcScheduling) account=cwc_scheduling_discover(origin,cancel,error); if(!account) return NULL;
  if(message->principal && !same_uri(account->principal,message->principal,FALSE)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("Reload this inbox message before opening its event")); return NULL; }
  if(!account->automatic || !account->inbox || !same_uri(account->inbox,message->inbox,FALSE)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The inbox endpoint changed; refresh its discovery before continuing")); return NULL; }
  g_autofree gchar *resource=cwc_inbox_resource_uri(account->inbox,message->href,error); if(!resource) return NULL;
  g_autoptr(CwcSourceSettings) selected=cwc_source_settings_read(registry,e_client_get_source(E_CLIENT(origin)));
  g_autoptr(CwcInboxSearch) result=g_new0(CwcInboxSearch,1); result->events=g_ptr_array_new_with_free_func(event_free); result->errors=g_string_new(NULL);
  GList *sources=e_source_registry_list_sources(registry,E_SOURCE_EXTENSION_CALENDAR);
  for(GList *it=sources;it;it=it->next) {
    ESource *source=it->data;
    if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) { g_list_free_full(sources,g_object_unref); return NULL; }
    if(!e_source_registry_check_enabled(registry,source) || g_strcmp0(e_source_backend_get_backend_name(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR)),"caldav")) continue;
    g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source); if(!same_uri(selected->url,settings->url,TRUE)) continue;
    g_autoptr(GError) local=NULL;
    gboolean is_origin=e_source_equal(source,e_client_get_source(E_CLIENT(origin)));
    /* Each candidate uses its own EDS credentials. Calendar data is queried
     * only after its principal and inbox match the message's account. */
    g_autoptr(ECalClient) client=is_origin ? g_object_ref(origin):cwc_calendar_connect(source,cancel,&local);
    g_autoptr(CwcScheduling) candidate=client && !is_origin ? cwc_scheduling_discover(client,cancel,&local):NULL;
    if(client && !local && (is_origin || (candidate && candidate->automatic && same_uri(account->principal,candidate->principal,FALSE) && same_uri(account->inbox,candidate->inbox,FALSE)))) {
      g_autoptr(CwcEditVersion) version=cwc_calendar_edit_version(client,message->identity,e_cal_util_component_is_instance(message->identity) ? E_CAL_OBJ_MOD_THIS:E_CAL_OBJ_MOD_ALL,cancel,&local);
      if(version && version->component && !local) {
        if(!same_organizer(message->identity,version->component)) g_set_error_literal(&local,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The event organizer differs from the inbox message"));
        else if(cwc_component_validate(version->component,&local)) {
          g_autoptr(ICalTimezone) start=zone_for(client,version->component,I_CAL_DTSTART_PROPERTY,cancel,&local),end=NULL;
          if(!local) end=zone_for(client,version->component,I_CAL_DTEND_PROPERTY,cancel,&local);
          if(!local) {
            CwcInboxEvent *event=g_new0(CwcInboxEvent,1); event->calendar_uid=g_strdup(e_source_get_uid(source)); event->name=g_strdup(settings->name); event->url=g_strndup(settings->url,strcspn(settings->url,"?#")); event->color=g_strdup(settings->color); event->writable=!e_client_is_readonly(E_CLIENT(client)); event->version=g_steal_pointer(&version); event->start_zone=g_steal_pointer(&start); event->end_zone=g_steal_pointer(&end); g_ptr_array_add(result->events,event);
          }
        }
      }
    }
    if(local) {
      if(g_error_matches(local,G_IO_ERROR,G_IO_ERROR_CANCELLED)) { g_propagate_error(error,g_steal_pointer(&local)); g_list_free_full(sources,g_object_unref); return NULL; }
      g_string_append_printf(result->errors,"%s: %s\n",settings->name ?: e_source_get_uid(source),local->message);
    }
  }
  g_list_free_full(sources,g_object_unref); return g_steal_pointer(&result);
}
