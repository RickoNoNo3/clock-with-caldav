/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "calendar/overlay.h"
#include "calendar/import.h"
#include "calendar/recurrence.h"
#include "calendar/revision.h"
#include "backends/future.h"
#include "backends/meeting.h"
#define PENDING_ID "X-CWC-PENDING-ID"
#define PENDING_STATE "X-CWC-PENDING-STATE"
static void mark(ICalComponent *comp, const CwcPending *pending) {
  e_cal_util_component_set_x_property(comp, PENDING_ID, pending->id);
  e_cal_util_component_set_x_property(comp, PENDING_STATE, pending->blocked ? "review" : "waiting");
}
void cwc_overlay_event(CwcEvent *event) {
  event->pending_id = e_cal_util_component_dup_x_property(event->component, PENDING_ID);
  g_autofree gchar *state = e_cal_util_component_dup_x_property(event->component, PENDING_STATE);
  event->pending_blocked = !g_strcmp0(state, "review");
  e_cal_util_component_remove_x_property(event->component, PENDING_ID);
  e_cal_util_component_remove_x_property(event->component, PENDING_STATE);
}
static gint64 slot(ECalClient *client, ICalComponent *comp, ICalPropertyKind kind) {
  g_autoptr(ICalProperty) property = i_cal_component_get_first_property(comp, kind);
  if (!property) return G_MININT64;
  g_autoptr(ICalTime) time = kind == I_CAL_RECURRENCEID_PROPERTY ? i_cal_property_get_recurrenceid(property) : i_cal_property_get_dtstart(property);
  ICalTimezone *zone = i_cal_time_get_timezone(time);
  g_autoptr(ICalParameter) parameter = i_cal_property_get_first_parameter(property, I_CAL_TZID_PARAMETER);
  if (!zone && parameter) zone = e_cal_client_tzlookup_cb(i_cal_parameter_get_tzid(parameter), client, NULL, NULL);
  return cwc_time_as_unix(time, zone ?: e_cal_client_get_default_timezone(client));
}
static gboolean same_uid(ICalComponent *comp, const gchar *uid) { return !g_strcmp0(i_cal_component_get_uid(comp), uid); }
static ICalComponent *master(GPtrArray *objects, const gchar *uid) {
  for (guint i = 0; i < objects->len; i++) if (same_uid(objects->pdata[i], uid) && !e_cal_util_component_is_instance(objects->pdata[i])) return objects->pdata[i];
  return NULL;
}
static void remove_uid(GPtrArray *objects, const gchar *uid) {
  for (guint i = objects->len; i > 0; i--) if (same_uid(objects->pdata[i-1], uid)) g_ptr_array_remove_index(objects, i-1);
}
static gboolean is_range(ICalComponent *comp) {
  g_autoptr(ICalProperty) rid = i_cal_component_get_first_property(comp, I_CAL_RECURRENCEID_PROPERTY);
  g_autoptr(ICalParameter) range = rid ? i_cal_property_get_first_parameter(rid, I_CAL_RANGE_PARAMETER) : NULL;
  return range != NULL;
}
static gboolean first(ECalClient *client, ICalComponent *comp, ICalTime *rid) {
  ECalComponent *wrapper = e_cal_component_new_from_icalcomponent(cwc_component_clone(comp));
  gboolean result = e_cal_util_is_first_instance(wrapper, rid, e_cal_client_tzlookup_cb, client); g_object_unref(wrapper); return result;
}
static void remove_range(ECalClient *client, GPtrArray *objects, const CwcPending *pending) {
  const gchar *uid = i_cal_component_get_uid(pending->draft);
  gint64 cut = slot(client, pending->draft, I_CAL_RECURRENCEID_PROPERTY);
  g_autoptr(ICalTime) rid = i_cal_component_get_recurrenceid(pending->draft);
  ICalComponent *root = master(objects, uid);
  gboolean entire = pending->scope == E_CAL_OBJ_MOD_ALL || !rid || i_cal_time_is_null_time(rid) ||
    (root && pending->scope == E_CAL_OBJ_MOD_THIS_AND_FUTURE && first(client, root, rid));
  if (entire) { remove_uid(objects, uid); return; }
  if (root) e_cal_util_remove_instances_ex(root, rid, pending->scope, e_cal_client_tzlookup_cb, client);
  for (guint i = objects->len; i > 0; i--) {
    ICalComponent *comp = objects->pdata[i-1]; if (!same_uid(comp, uid) || !e_cal_util_component_is_instance(comp)) continue;
    gint64 value = slot(client, comp, I_CAL_RECURRENCEID_PROPERTY);
    if (pending->scope == E_CAL_OBJ_MOD_THIS ? value == cut && (!root || !is_range(comp)) : value >= cut) g_ptr_array_remove_index(objects, i-1);
  }
}
static ICalComponent *occurrence(ECalClient *client, GPtrArray *objects, const CwcPending *pending, GCancellable *cancel, GError **error) {
  g_autoptr(GPtrArray) family = g_ptr_array_new(); const gchar *uid = i_cal_component_get_uid(pending->draft);
  for (guint i = 0; i < objects->len; i++) if (same_uid(objects->pdata[i], uid)) g_ptr_array_add(family, objects->pdata[i]);
  return cwc_recurrence_find(client, family, pending->draft, cancel, error);
}
static void copy_bounds(ICalComponent *target, ICalComponent *source) {
  const ICalPropertyKind kinds[] = {I_CAL_DTSTART_PROPERTY, I_CAL_DTEND_PROPERTY, I_CAL_DURATION_PROPERTY};
  for (guint i = 0; i < G_N_ELEMENTS(kinds); i++) {
    cwc_component_remove_properties(target, kinds[i]);
    g_autoptr(ICalProperty) property = i_cal_component_get_first_property(source, kinds[i]);
    if (property) { g_autoptr(ICalProperty) copy = cwc_property_clone(property); i_cal_component_add_property(target, copy); }
  }
}
static gint day_delta(ICalTime *from, ICalTime *to) {
  GDate a, b; g_date_clear(&a, 1); g_date_clear(&b, 1);
  g_date_set_dmy(&a, i_cal_time_get_day(from), i_cal_time_get_month(from), i_cal_time_get_year(from));
  g_date_set_dmy(&b, i_cal_time_get_day(to), i_cal_time_get_month(to), i_cal_time_get_year(to));
  return (gint)g_date_get_julian(&b) - (gint)g_date_get_julian(&a);
}
static ICalComponent *recurrence_set(ICalComponent *comp, ICalPropertyKind kind) {
  ICalComponent *set = i_cal_component_new(I_CAL_VEVENT_COMPONENT);
  ICalProperty *property = i_cal_component_get_first_property(comp, kind);
  while (property) {
    g_autoptr(ICalProperty) copy = cwc_property_clone(property); i_cal_component_add_property(set, copy); g_object_unref(property);
    property = i_cal_component_get_next_property(comp, kind);
  }
  return set;
}
gboolean cwc_overlay_apply(ECalClient *client, GPtrArray *objects, const GPtrArray *operations, GCancellable *cancel, GError **error) {
  const gchar *calendar = e_source_get_uid(e_client_get_source(E_CLIENT(client)));
  for (guint i = 0; i < objects->len; i++) {
    e_cal_util_component_remove_x_property(objects->pdata[i], PENDING_ID); e_cal_util_component_remove_x_property(objects->pdata[i], PENDING_STATE);
  }
  for (guint i = 0; operations && i < operations->len; i++) {
    const CwcPending *pending = operations->pdata[i];
    if(pending->record_kind || pending->availability) continue;
    if(pending->move_calendar && !g_strcmp0(pending->move_calendar,calendar)) {
      for(guint k=0;k<objects->len;k++) if(same_uid(objects->pdata[k],i_cal_component_get_uid(pending->draft))) mark(objects->pdata[k],pending);
    }
    if (g_strcmp0(pending->calendar_uid, calendar)) continue;
    if (cancel && g_cancellable_set_error_if_cancelled(cancel, error)) return FALSE;
    const gchar *uid = i_cal_component_get_uid(pending->draft);
    if (pending->resource) {
      remove_uid(objects, uid);
      g_autoptr(ICalComponent) preview = cwc_ical_resource_preview(client, pending->resource, pending->id);
      ICalComponent *comp = i_cal_component_get_first_component(preview, I_CAL_VEVENT_COMPONENT);
      while (comp) { ICalComponent *copy = cwc_component_clone(comp); mark(copy, pending); g_ptr_array_add(objects, copy); g_object_unref(comp); comp = i_cal_component_get_next_component(preview, I_CAL_VEVENT_COMPONENT); }
      continue;
    }
    if (pending->split_plan && *pending->split_plan) {
      g_autoptr(ICalComponent) before = NULL, after = NULL;
      if (!cwc_future_targets(pending, &before, &after, error)) return FALSE;
      /* A saved split is authoritative across both cache update steps. */
      remove_uid(objects, uid); remove_uid(objects, pending->id);
      ICalComponent *parts[] = {before, after};
      for (guint k = 0; k < G_N_ELEMENTS(parts); k++) {
        ICalComponent *comp = i_cal_component_get_first_component(parts[k], I_CAL_VEVENT_COMPONENT);
        while (comp) {
          ICalComponent *copy = cwc_component_clone(comp); mark(copy, pending); g_ptr_array_add(objects, copy); g_object_unref(comp);
          comp = i_cal_component_get_next_component(parts[k], I_CAL_VEVENT_COMPONENT);
        }
      }
      continue;
    }
    if (pending->remove) {
      if(pending->scope==E_CAL_OBJ_MOD_THIS && !cwc_recurrence_preserve_range(client,objects,pending->draft,cancel,error)) return FALSE;
      remove_range(client, objects, pending); continue;
    }
    if(cwc_meeting_future_range(pending)) {
      if(!cwc_meeting_range_components(client,objects,pending,cancel,error)) return FALSE;
      for(guint k=0;k<objects->len;k++) if(same_uid(objects->pdata[k],uid)) mark(objects->pdata[k],pending);
      continue;
    }
    ICalComponent *root = master(objects, uid);
    g_autoptr(ICalComponent) current = NULL;
    if (root && (pending->scope == E_CAL_OBJ_MOD_ALL || !e_cal_util_component_is_instance(pending->draft))) current = cwc_component_clone(root);
    else if (!pending->create) current = occurrence(client, objects, pending, cancel, error);
    if (error && *error) return FALSE;
    g_autoptr(ICalComponent) draft = pending->base && current ? cwc_component_merge_changes(pending->base, pending->draft, current) : cwc_component_clone(pending->draft);
    /* Recurrence sets for future scope come from the editing draft; an
     * expanded current occurrence carries the old master's rule count. */
    if (pending->scope == E_CAL_OBJ_MOD_THIS_AND_FUTURE && root && !pending->create && e_cal_util_component_is_instance(draft)) {
      g_autoptr(ICalTime) rid = i_cal_component_get_recurrenceid(draft), start = i_cal_component_get_dtstart(root);
      g_autoptr(ICalComponent) split = e_cal_util_split_at_instance_ex(draft, rid, start, e_cal_client_tzlookup_cb, client);
      if (!split) split = cwc_component_clone(draft);
      const ICalPropertyKind rules[] = {I_CAL_RRULE_PROPERTY, I_CAL_EXRULE_PROPERTY};
      for (guint k = 0; k < G_N_ELEMENTS(rules); k++) {
        g_autoptr(ICalComponent) before_rules = recurrence_set(pending->base, rules[k]), after_rules = recurrence_set(pending->draft, rules[k]);
        if (cwc_component_content_equal(before_rules, after_rules)) continue;
        cwc_component_remove_properties(split, rules[k]);
        ICalProperty *property = i_cal_component_get_first_property(pending->draft, rules[k]);
        while (property) {
          g_autoptr(ICalProperty) copy = cwc_property_clone(property); i_cal_component_add_property(split, copy); g_object_unref(property);
          property = i_cal_component_get_next_property(pending->draft, rules[k]);
        }
      }
      copy_bounds(split, draft); cwc_component_remove_properties(split, I_CAL_RECURRENCEID_PROPERTY);
      g_autofree gchar *split_uid = g_strconcat("cwc-pending-", pending->id, NULL);
      i_cal_component_set_uid(split, split_uid); mark(split, pending);
      g_autoptr(GPtrArray) exceptions = g_ptr_array_new_with_free_func(g_object_unref);
      gint64 cut = slot(client, draft, I_CAL_RECURRENCEID_PROPERTY), shift = slot(client, draft, I_CAL_DTSTART_PROPERTY) - cut;
      g_autoptr(ICalTime) target_start = i_cal_component_get_dtstart(draft);
      for (guint j = 0; j < objects->len; j++) {
        ICalComponent *comp = objects->pdata[j];
        if (!same_uid(comp, uid) || !e_cal_util_component_is_instance(comp) || slot(client, comp, I_CAL_RECURRENCEID_PROPERTY) < cut) continue;
        ICalComponent *copy = cwc_component_clone(comp); i_cal_component_set_uid(copy, split_uid);
        g_autoptr(ICalProperty) property = i_cal_component_get_first_property(copy, I_CAL_RECURRENCEID_PROPERTY);
        g_autoptr(ICalTime) old = i_cal_property_get_recurrenceid(property);
        g_autoptr(ICalTime) shifted = i_cal_time_is_date(old) ? i_cal_time_clone(old) :
          i_cal_time_new_from_timet_with_zone(slot(client, comp, I_CAL_RECURRENCEID_PROPERTY) + shift, FALSE, i_cal_timezone_get_utc_timezone());
        if (i_cal_time_is_date(old)) i_cal_time_adjust(shifted, day_delta(rid, target_start), 0, 0, 0);
        i_cal_property_set_recurrenceid(property, shifted); i_cal_property_remove_parameter_by_kind(property, I_CAL_TZID_PARAMETER);
        mark(copy, pending); g_ptr_array_add(exceptions, copy);
      }
      /* A server-confirmed split can already be in the EDS snapshot. */
      for (guint j = objects->len; j > 0; j--) {
        g_autofree gchar *marker = e_cal_util_component_dup_x_property(objects->pdata[j-1], "X-CWC-OPERATION-ID");
        if (!g_strcmp0(marker, pending->id) && !same_uid(objects->pdata[j-1], uid)) g_ptr_array_remove_index(objects, j-1);
      }
      remove_range(client, objects, pending); g_ptr_array_add(objects, g_steal_pointer(&split));
      while (exceptions->len) g_ptr_array_add(objects, g_ptr_array_steal_index(exceptions, 0));
      continue;
    }
    if (pending->create || pending->scope == E_CAL_OBJ_MOD_ALL || !e_cal_util_component_is_instance(draft)) {
      if (pending->create) remove_uid(objects, uid);
      else for (guint j = objects->len; j > 0; j--) if (same_uid(objects->pdata[j-1], uid) && !e_cal_util_component_is_instance(objects->pdata[j-1])) g_ptr_array_remove_index(objects, j-1);
    } else {
      if(!cwc_recurrence_preserve_range(client,objects,draft,cancel,error)) return FALSE;
      gint64 cut = slot(client, draft, I_CAL_RECURRENCEID_PROPERTY);
      for (guint j = objects->len; j > 0; j--) if (same_uid(objects->pdata[j-1], uid) && e_cal_util_component_is_instance(objects->pdata[j-1]) &&
          slot(client, objects->pdata[j-1], I_CAL_RECURRENCEID_PROPERTY) == cut && !is_range(objects->pdata[j-1])) g_ptr_array_remove_index(objects, j-1);
      g_autoptr(ICalComponent) single = cwc_component_single_instance(draft); g_clear_object(&draft); draft = g_steal_pointer(&single);
      g_autoptr(ICalProperty) rid = i_cal_component_get_first_property(draft, I_CAL_RECURRENCEID_PROPERTY);
      if (rid) i_cal_property_remove_parameter_by_kind(rid, I_CAL_RANGE_PARAMETER);
    }
    mark(draft, pending); g_ptr_array_add(objects, g_steal_pointer(&draft));
  }
  return TRUE;
}
