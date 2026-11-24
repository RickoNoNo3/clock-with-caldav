/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/managed-attachments.h"
#include "backends/records.h"
#include <glib/gi18n-lib.h>
ICalComponentKind cwc_managed_client_kind(ECalClient *client) {
  switch(e_cal_client_get_source_type(client)) {
    case E_CAL_CLIENT_SOURCE_TYPE_EVENTS: return I_CAL_VEVENT_COMPONENT;
    case E_CAL_CLIENT_SOURCE_TYPE_TASKS: return I_CAL_VTODO_COMPONENT;
    case E_CAL_CLIENT_SOURCE_TYPE_MEMOS: return I_CAL_VJOURNAL_COMPONENT;
    default: return I_CAL_NO_COMPONENT;
  }
}
ICalComponentKind cwc_managed_calendar_kind(ICalComponent *calendar) {
  if(!calendar || i_cal_component_isa(calendar)!=I_CAL_VCALENDAR_COMPONENT) return I_CAL_NO_COMPONENT;
  ICalComponentKind result=I_CAL_NO_COMPONENT; gboolean valid=TRUE;
  for(ICalComponent *part=i_cal_component_get_first_component(calendar,I_CAL_ANY_COMPONENT);part;part=i_cal_component_get_next_component(calendar,I_CAL_ANY_COMPONENT)) {
    ICalComponentKind kind=i_cal_component_isa(part); g_object_unref(part);
    if(kind==I_CAL_VTIMEZONE_COMPONENT) continue;
    if(kind!=I_CAL_VEVENT_COMPONENT && kind!=I_CAL_VTODO_COMPONENT && kind!=I_CAL_VJOURNAL_COMPONENT) { valid=FALSE; continue; }
    if(result!=I_CAL_NO_COMPONENT && result!=kind) valid=FALSE;
    result=kind;
  }
  if(!valid) return I_CAL_NO_COMPONENT;
  return result;
}
CwcFamily *cwc_managed_family_read(ECalClient *client,const gchar *uid,GCancellable *cancel,GError **error) {
  ICalComponentKind kind=cwc_managed_client_kind(client);
  if(kind==I_CAL_VEVENT_COMPONENT) return cwc_calendar_family_read(client,uid,cancel,error);
  if(kind!=I_CAL_VTODO_COMPONENT && kind!=I_CAL_VJOURNAL_COMPONENT) {
    g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("Select a calendar, task list or journal list")); return NULL;
  }
  g_autoptr(GPtrArray) records=cwc_records_load(client,kind,cancel,error); if(!records) return NULL;
  CwcFamily *family=g_new0(CwcFamily,1); family->family=g_ptr_array_new_with_free_func(g_object_unref);
  family->revision=g_strdup("missing");
  for(guint i=0;i<records->len;i++) {
    CwcRecord *record=records->pdata[i]; if(g_strcmp0(record->uid,uid)) continue;
    family->calendar=cwc_component_clone(record->calendar); family->href=g_strdup(record->href);
    g_free(family->revision); family->revision=g_strdup_printf("%d:%s",kind,record->version);
    /* Remote record versions are strong quoted entity tags. CwcFamily stores
     * the tag without quotes, matching the event resource interface. */
    gsize length=record->version ? strlen(record->version):0;
    if(record->href && length>=2 && record->version[0]=='"' && record->version[length-1]=='"') family->etag=g_strndup(record->version+1,length-2);
    for(ICalComponent *part=i_cal_component_get_first_component(family->calendar,kind);part;part=i_cal_component_get_next_component(family->calendar,kind)) g_ptr_array_add(family->family,part);
    break;
  }
  return family;
}
