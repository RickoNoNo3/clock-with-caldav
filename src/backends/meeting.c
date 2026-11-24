/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/meeting.h"
#include "backends/scheduling.h"
#include "backends/edit.h"
#include "calendar/revision.h"
#include "calendar/recurrence.h"
#include <glib/gi18n-lib.h>
gboolean cwc_meeting_authorize(ECalClient *client,const CwcPending *pending,GCancellable *cancel,GError **error) {
  if(!pending->meeting_action) return TRUE;
  if(!cwc_meeting_validate_scope(pending->draft,pending->base,pending->meeting_identity,pending->meeting_action,pending->scope,error)) return FALSE;
  ESource *source=e_client_get_source(E_CLIENT(client));
  if(g_strcmp0(e_source_backend_get_backend_name(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR)),"caldav")) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("Choose a CalDAV calendar with automatic scheduling for this meeting action")); return FALSE; }
  g_autoptr(CwcScheduling) scheduling=cwc_scheduling_discover(client,cancel,error); if(!scheduling) return FALSE;
  if(!scheduling->automatic) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("The calendar server does not advertise automatic meeting scheduling")); return FALSE; }
  for(guint k=0;k<scheduling->addresses->len;k++) if(cwc_meeting_address_equal(pending->meeting_identity,scheduling->addresses->pdata[k])) return TRUE;
  g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("The prepared meeting identity is no longer available on this account")); return FALSE;
}

gboolean cwc_meeting_recurrence_slot(ECalClient *client,ICalComponent *component,gint64 *slot,GCancellable *cancel,GError **error) {
  g_autoptr(ICalProperty) property=i_cal_component_get_first_property(component,I_CAL_RECURRENCEID_PROPERTY);
  g_autoptr(ICalTime) time=property ? i_cal_property_get_recurrenceid(property):NULL;
  if(!time || i_cal_time_is_null_time(time) || !i_cal_time_is_valid_time(time)) {
    g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Select a recurring occurrence to split the series"));return FALSE;
  }
  ICalTimezone *zone=i_cal_time_get_timezone(time);
  if(i_cal_time_is_date(time) || i_cal_time_is_utc(time)) zone=i_cal_timezone_get_utc_timezone();
  else {
    g_autoptr(ICalParameter) id=i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER);
    if(id) {
      const gchar *tzid=i_cal_parameter_get_tzid(id);zone=e_cal_client_tzlookup_cb(tzid,client,cancel,error);
      if(!zone) {if(!error || !*error) g_set_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Could not resolve recurrence time zone: %s"),tzid);return FALSE;}
    }
  }
  *slot=cwc_time_as_unix(time,zone ?: e_cal_client_get_default_timezone(client));return TRUE;
}
static gboolean simple_event(ICalComponent *component) {
  if (!component || e_cal_util_component_is_instance(component)) return FALSE;
  const ICalPropertyKind recurrence[] = {I_CAL_RRULE_PROPERTY, I_CAL_RDATE_PROPERTY, I_CAL_EXRULE_PROPERTY, I_CAL_EXDATE_PROPERTY};
  for (guint i = 0; i < G_N_ELEMENTS(recurrence); i++) if (i_cal_component_count_properties(component, recurrence[i])) return FALSE;
  return TRUE;
}
gboolean cwc_meeting_simple_edit(const CwcPending *pending) {
  return !pending->create && !pending->remove &&
    (pending->scope == E_CAL_OBJ_MOD_ALL || pending->scope == E_CAL_OBJ_MOD_THIS) &&
    pending->meeting_action >= CWC_MEETING_INVITE && pending->meeting_action <= CWC_MEETING_CANCEL &&
    simple_event(pending->base) && simple_event(pending->draft);
}
gboolean cwc_meeting_uses_tag(const CwcPending *pending) {
  return cwc_meeting_simple_edit(pending) && pending->schedule_tag &&
    i_cal_component_count_properties(pending->base, I_CAL_ORGANIZER_PROPERTY) == 1 &&
    cwc_meeting_attendee_edits_mergeable(pending->base, pending->draft, pending->meeting_identity);
}
gboolean cwc_meeting_applied(const CwcPending *pending, ICalComponent *current) {
  if (!current || !pending->id) return FALSE;
  g_autofree gchar *operation = e_cal_util_component_dup_x_property(current, "X-CWC-OPERATION-ID");
  return !g_strcmp0(operation, pending->id) &&
    cwc_meeting_scheduled_applied(pending->base, pending->draft, current, pending->meeting_identity);
}
gboolean cwc_meeting_future_range(const CwcPending *pending) {
  return pending->scope==E_CAL_OBJ_MOD_THIS_AND_FUTURE && pending->meeting_action>CWC_MEETING_INVITE;
}
static ICalComponent *single(ICalComponent *component) {
  ICalComponent *copy=cwc_component_single_instance(component);
  g_autoptr(ICalProperty) rid=i_cal_component_get_first_property(copy,I_CAL_RECURRENCEID_PROPERTY);
  if(rid) i_cal_property_remove_parameter_by_kind(rid,I_CAL_RANGE_PARAMETER);
  return copy;
}
gboolean cwc_meeting_range_components(ECalClient *client,GPtrArray *objects,const CwcPending *pending,GCancellable *cancel,GError **error) {
  if(!cwc_meeting_future_range(pending) || !cwc_meeting_validate_scope(pending->draft,pending->base,pending->meeting_identity,pending->meeting_action,pending->scope,error)) return FALSE;
  gint64 cut;if(!cwc_meeting_recurrence_slot(client,pending->draft,&cut,cancel,error)) return FALSE;
  g_autoptr(GPtrArray) family=g_ptr_array_new();
  for(guint i=0;i<objects->len;i++) if(!g_strcmp0(i_cal_component_get_uid(objects->pdata[i]),i_cal_component_get_uid(pending->draft))) g_ptr_array_add(family,objects->pdata[i]);
  g_autoptr(ICalComponent) selected=cwc_recurrence_find(client,family,pending->draft,cancel,error);
  if(!selected) {if(!error || !*error) g_set_error_literal(error,E_CLIENT_ERROR,E_CLIENT_ERROR_OUT_OF_SYNC,_("Review conflicting changes before retrying"));return FALSE;}
  g_autoptr(ICalComponent) before=single(pending->base),after=single(pending->draft),selected_original=single(selected);
  g_autoptr(ICalComponent) cut_target=cwc_component_merge_changes(before,after,selected_original);
  g_autoptr(ICalComponent) range=cwc_meeting_apply_people_delta(cut_target,selected_original,before,after,pending->meeting_identity,pending->meeting_action,error);
  if(!range) return FALSE;
  g_autoptr(ICalProperty) rid=i_cal_component_get_first_property(range,I_CAL_RECURRENCEID_PROPERTY);
  g_autoptr(ICalParameter) scope=i_cal_parameter_new_range(I_CAL_RANGE_THISANDFUTURE);i_cal_property_add_parameter(rid,scope);
  e_cal_util_component_set_x_property(range,"X-CWC-OPERATION-ID",pending->id);
  const gchar *uid=i_cal_component_get_uid(pending->draft);
  for(guint i=objects->len;i>0;i--) {
    ICalComponent *original=objects->pdata[i-1];
    if(g_strcmp0(uid,i_cal_component_get_uid(original)) || !e_cal_util_component_is_instance(original)) continue;
    gint64 at;if(!cwc_meeting_recurrence_slot(client,original,&at,cancel,error)) return FALSE;
    if(at<cut) continue;
    if(at==cut) {g_ptr_array_remove_index(objects,i-1);continue;}
    if(i_cal_component_get_status(original)==I_CAL_STATUS_CANCELLED && pending->meeting_action!=CWC_MEETING_CANCEL) continue;
    g_autoptr(ICalComponent) normalized=single(original),target=cwc_component_merge_changes(before,after,normalized);
    ICalComponent *updated=cwc_meeting_apply_people_delta(target,normalized,before,after,pending->meeting_identity,pending->meeting_action,error);if(!updated) return FALSE;
    g_autoptr(ICalProperty) original_id=i_cal_component_get_first_property(original,I_CAL_RECURRENCEID_PROPERTY);
    cwc_component_remove_properties(updated,I_CAL_RECURRENCEID_PROPERTY);g_autoptr(ICalProperty) copy=cwc_property_clone(original_id);i_cal_component_add_property(updated,copy);
    e_cal_util_component_set_x_property(updated,"X-CWC-OPERATION-ID",pending->id);
    g_object_unref(original);objects->pdata[i-1]=updated;
  }
  g_ptr_array_add(objects,g_steal_pointer(&range));return TRUE;
}
static gboolean range_matches(ECalClient *client,CwcFamily *family,CwcPending *pending,GCancellable *cancel,GError **error) {
  gint64 cut;if(!cwc_meeting_recurrence_slot(client,pending->draft,&cut,cancel,error)) return FALSE;
  gboolean found=FALSE;g_autoptr(ICalComponent) before=single(pending->base),after=single(pending->draft);
  for(guint i=0;i<family->family->len;i++) {
    ICalComponent *current=family->family->pdata[i];if(!e_cal_util_component_is_instance(current)) continue;
    gint64 at;if(!cwc_meeting_recurrence_slot(client,current,&at,cancel,error)) return FALSE;
    if(at<cut) continue;
    if(at>cut && pending->meeting_action!=CWC_MEETING_CANCEL && i_cal_component_get_status(current)==I_CAL_STATUS_CANCELLED) continue;
    g_autofree gchar *operation=e_cal_util_component_dup_x_property(current,"X-CWC-OPERATION-ID");if(g_strcmp0(operation,pending->id)) return FALSE;
    if(at==cut) {
      g_autoptr(ICalProperty) id=i_cal_component_get_first_property(current,I_CAL_RECURRENCEID_PROPERTY);g_autoptr(ICalParameter) scope=i_cal_property_get_first_parameter(id,I_CAL_RANGE_PARAMETER);
      g_autoptr(ICalComponent) normalized=single(current);
      if(!scope || i_cal_parameter_get_range(scope)!=I_CAL_RANGE_THISANDFUTURE || !cwc_component_changes_applied(before,after,normalized)) return FALSE;
      found=TRUE;
    }
    if(pending->meeting_action==CWC_MEETING_CANCEL) {if(i_cal_component_get_status(current)!=I_CAL_STATUS_CANCELLED) return FALSE;}
    else {
      ICalProperty *person=i_cal_component_get_first_property(current,I_CAL_ATTENDEE_PROPERTY);gboolean matched=FALSE;
      while(person) {if(cwc_meeting_address_equal(pending->meeting_identity,i_cal_property_get_attendee(person))) {g_autoptr(ICalParameter) state=i_cal_property_get_first_parameter(person,I_CAL_PARTSTAT_PARAMETER);ICalParameterPartstat expected=pending->meeting_action==CWC_MEETING_ACCEPT ? I_CAL_PARTSTAT_ACCEPTED:pending->meeting_action==CWC_MEETING_TENTATIVE ? I_CAL_PARTSTAT_TENTATIVE:I_CAL_PARTSTAT_DECLINED;matched=state && i_cal_parameter_get_partstat(state)==expected;}g_object_unref(person);person=i_cal_component_get_next_property(current,I_CAL_ATTENDEE_PROPERTY);}
      if(!matched) return FALSE;
    }
  }
  return found;
}
gboolean cwc_meeting_range_confirm(ECalClient *client,CwcPending *pending,GCancellable *cancel,GError **error) {
  g_autoptr(CwcFamily) current=cwc_calendar_family_read(client,i_cal_component_get_uid(pending->draft),cancel,error);if(!current) return FALSE;
  if(range_matches(client,current,pending,cancel,error)) return cwc_calendar_family_wait(client,i_cal_component_get_uid(pending->draft),current->calendar,cancel,error);
  if(!error || !*error) g_set_error_literal(error,E_CLIENT_ERROR,E_CLIENT_ERROR_OUT_OF_SYNC,_("Review conflicting changes before retrying"));
  return FALSE;
}
static gboolean range_save(ECalClient *client,CwcPending *pending,GCancellable *cancel,GError **error) {
  const gchar *uid=i_cal_component_get_uid(pending->draft);g_autoptr(CwcFamily) current=cwc_calendar_family_read(client,uid,cancel,error);if(!current) return FALSE;
  if(range_matches(client,current,pending,cancel,error)) return TRUE;
  if(error && *error) return FALSE;
  if(g_strcmp0(current->revision,pending->revision)) {g_set_error_literal(error,E_CLIENT_ERROR,E_CLIENT_ERROR_OUT_OF_SYNC,_("Review conflicting changes before retrying"));return FALSE;}
  if(!cwc_meeting_range_components(client,current->family,pending,cancel,error)) return FALSE;
  g_autoptr(ICalComponent) calendar=cwc_calendar_family_calendar(client,current->calendar,current->family);
  return cwc_calendar_family_write_meeting(client,uid,calendar,pending->revision,cancel,error);
}
gboolean cwc_meeting_wait(ECalClient *client,const CwcPending *pending,GCancellable *cancel,GError **error) {
  const gchar *uid=i_cal_component_get_uid(pending->draft);
  g_autoptr(CwcFamily) current=cwc_calendar_family_read(client,uid,cancel,error);
  return current && cwc_calendar_family_wait(client,uid,current->calendar,cancel,error);
}
gboolean cwc_meeting_save(ECalClient *client, CwcPending *pending, GCancellable *cancel, GError **error) {
  if(cwc_meeting_future_range(pending)) return range_save(client,pending,cancel,error);
  if(!cwc_meeting_simple_edit(pending)) return cwc_calendar_save_meeting_revision(client,pending->draft,pending->create,pending->scope,pending->revision,pending->meeting_identity,pending->meeting_action,cancel,error);
  const gchar *uid = i_cal_component_get_uid(pending->draft);
  g_autoptr(CwcFamily) current = cwc_calendar_family_read(client, uid, cancel, error); if (!current) return FALSE;
  gboolean tagged = cwc_meeting_uses_tag(pending);
  /* ETag protects organizer edits to participant details. Equal scheduling
   * versions permit server updates to other attendees during a tagged write. */
  gboolean version_matches = tagged ? !g_strcmp0(current->schedule_tag, pending->schedule_tag) : !g_strcmp0(current->revision, pending->revision);
  if (!cwc_meeting_simple_edit(pending) || current->family->len != 1 || !version_matches ||
      (tagged && (i_cal_component_get_sequence(pending->base) != i_cal_component_get_sequence(current->family->pdata[0]) ||
        !cwc_meeting_scheduled_equal(pending->base, current->family->pdata[0], pending->meeting_identity)))) {
    g_set_error_literal(error, E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC, _("Review conflicting changes before retrying")); return FALSE;
  }
  g_autoptr(GPtrArray) desired = g_ptr_array_new(); g_ptr_array_add(desired, pending->draft);
  g_autoptr(ICalComponent) calendar = cwc_calendar_family_calendar(client, current->calendar, desired);
  gboolean written=tagged ? cwc_calendar_family_write_scheduled(client, uid, calendar, pending->schedule_tag, cancel, error) :
    cwc_calendar_family_write_meeting(client, uid, calendar, pending->revision, cancel, error);
  /* Read the server's merged participant properties before confirming its
   * cache, including replies which legitimately changed other attendees. */
  return written && cwc_meeting_wait(client,pending,cancel,error);
}
