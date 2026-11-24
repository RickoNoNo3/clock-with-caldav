/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/import.h"
#include "backends/edit.h"
#include "calendar/import.h"
#include "calendar/revision.h"
#include <glib/gi18n-lib.h>
gboolean cwc_import_set_resource(CwcPending *pending, ICalComponent *resource, GError **error) {
  g_autoptr(ICalComponent) identity=cwc_ical_resource_identity(resource);
  if(!identity) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The file contains no events")); return FALSE; }
  if(!cwc_ical_resource_validate(resource,i_cal_component_get_uid(identity),error)) return FALSE;
  g_autoptr(ICalComponent) copy=cwc_component_clone(resource); ICalComponent *comp=i_cal_component_get_first_component(copy,I_CAL_VEVENT_COMPONENT);
  while(comp) { e_cal_util_component_set_x_property(comp,"X-CWC-OPERATION-ID",pending->id); g_object_unref(comp); comp=i_cal_component_get_next_component(copy,I_CAL_VEVENT_COMPONENT); }
  g_clear_object(&pending->resource); pending->resource=g_steal_pointer(&copy); g_clear_object(&pending->draft); pending->draft=cwc_ical_resource_identity(pending->resource); return TRUE;
}
CwcPending *cwc_import_pending(const gchar *calendar, ICalComponent *resource, GError **error) {
  g_autoptr(CwcPending) pending=g_new0(CwcPending,1); pending->calendar_uid=g_strdup(calendar); pending->id=g_uuid_string_random();
  pending->create=TRUE; pending->scope=E_CAL_OBJ_MOD_ALL;
  if(!cwc_import_set_resource(pending,resource,error)) return NULL;
  return g_steal_pointer(&pending);
}
static gboolean conflict(GError **error) { g_set_error_literal(error,E_CLIENT_ERROR,E_CLIENT_ERROR_OUT_OF_SYNC,_("An event with this UID already exists. Review the import or create a copy.")); return FALSE; }
static ICalComponent *same_identity(const GPtrArray *objects, ICalComponent *wanted) {
  g_autofree gchar *rid=cwc_component_rid(wanted);
  for(guint i=0;i<objects->len;i++) { g_autofree gchar *other=cwc_component_rid(objects->pdata[i]); if(!g_strcmp0(rid,other)) return objects->pdata[i]; }
  return NULL;
}
static GPtrArray *events(ICalComponent *resource) {
  GPtrArray *objects=g_ptr_array_new_with_free_func(g_object_unref); ICalComponent *comp=i_cal_component_get_first_component(resource,I_CAL_VEVENT_COMPONENT);
  while(comp) { g_ptr_array_add(objects,comp); comp=i_cal_component_get_next_component(resource,I_CAL_VEVENT_COMPONENT); } return objects;
}
static gboolean is_dav(ECalClient *client) { ESource *source=e_client_get_source(E_CLIENT(client)); return !g_strcmp0(e_source_backend_get_backend_name(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR)),"caldav"); }
static gboolean subset(const GPtrArray *current, const GPtrArray *desired) {
  for(guint i=0;i<current->len;i++) { ICalComponent *other=same_identity(desired,current->pdata[i]); if(!other || !cwc_component_content_equal(current->pdata[i],other)) return FALSE; } return TRUE;
}
static gboolean extras_equal(ICalComponent *current, ICalComponent *desired) {
  if(!current) return FALSE;
  g_autoptr(ICalComponent) left=cwc_component_clone(current), right=cwc_component_clone(desired); ICalComponent *inputs[]={left,right};
  for(guint i=0;i<2;i++) { ICalComponent *comp; while((comp=i_cal_component_get_first_component(inputs[i],I_CAL_VEVENT_COMPONENT))) { i_cal_component_remove_component(inputs[i],comp); g_object_unref(comp); } cwc_component_remove_properties(inputs[i],I_CAL_PRODID_PROPERTY); }
  return cwc_component_content_equal(left,right);
}
static gboolean zones(ECalClient *client, ICalComponent *resource, GCancellable *cancel, GError **error) {
  ICalComponent *comp=i_cal_component_get_first_component(resource,I_CAL_VTIMEZONE_COMPONENT);
  while(comp) {
    g_autoptr(ICalProperty) property=i_cal_component_get_first_property(comp,I_CAL_TZID_PROPERTY); const gchar *id=i_cal_property_get_tzid(property);
    ICalTimezone *existing=NULL; g_autoptr(GError) local=NULL;
    if(e_cal_client_get_timezone_sync(client,id,&existing,cancel,&local)) {
      ICalComponent *definition=i_cal_timezone_get_component(existing);
      if(!definition || !cwc_component_content_equal(comp,definition)) { g_clear_object(&definition); g_object_unref(comp); g_set_error(error,G_IO_ERROR,G_IO_ERROR_EXISTS,_("A different time zone definition already uses %s"),id); return FALSE; }
      g_object_unref(definition);
    } else if(g_error_matches(local,E_CAL_CLIENT_ERROR,E_CAL_CLIENT_ERROR_OBJECT_NOT_FOUND)) {
      g_autoptr(ICalComponent) definition=cwc_component_clone(comp); ICalTimezone *zone=i_cal_timezone_new(); i_cal_timezone_set_component(zone,definition);
      gboolean ok=e_cal_client_add_timezone_sync(client,zone,cancel,error); g_object_unref(zone); if(!ok) { g_object_unref(comp); return FALSE; }
    } else { g_propagate_error(error,g_steal_pointer(&local)); g_object_unref(comp); return FALSE; }
    g_object_unref(comp); comp=i_cal_component_get_next_component(resource,I_CAL_VTIMEZONE_COMPONENT);
  }
  return TRUE;
}
gboolean cwc_import_confirm(ECalClient *client, CwcPending *pending, GCancellable *cancel, GError **error) {
  const gchar *uid=i_cal_component_get_uid(pending->draft);
  g_autoptr(CwcFamily) current=cwc_calendar_family_read(client,uid,cancel,error); if(!current) return FALSE;
  g_autoptr(GPtrArray) desired=events(pending->resource);
  if(current->family->len!=desired->len || !subset(current->family,desired) || (is_dav(client) && !extras_equal(current->calendar,pending->resource))) return conflict(error);
  return cwc_calendar_family_wait(client,uid,pending->resource,cancel,error);
}
gboolean cwc_import_apply(ECalClient *client, CwcPending *pending, GCancellable *cancel, GError **error) {
  const gchar *uid=i_cal_component_get_uid(pending->draft);
  if(!cwc_ical_resource_validate(pending->resource,uid,error)) return FALSE;
  g_autoptr(CwcFamily) current=cwc_calendar_family_read(client,uid,cancel,error); if(!current) return FALSE;
  g_autoptr(GPtrArray) desired=events(pending->resource);
  if(current->family->len) {
    /* Local creation can stop between the master and its exceptions. Only
     * identical imported components permit resuming that partial creation. */
    if(!subset(current->family,desired)) return conflict(error);
    if(current->family->len==desired->len) return cwc_import_confirm(client,pending,cancel,error);
    if(is_dav(client)) return conflict(error);
    for(guint i=0;i<current->family->len;i++) {
      g_autofree gchar *operation=e_cal_util_component_dup_x_property(current->family->pdata[i],"X-CWC-OPERATION-ID");
      if(g_strcmp0(operation,pending->id)) return conflict(error);
    }
  }
  if(!is_dav(client) && !zones(client,pending->resource,cancel,error)) return FALSE;
  return cwc_calendar_family_write(client,uid,pending->resource,current->revision,cancel,error) && cwc_import_confirm(client,pending,cancel,error);
}
