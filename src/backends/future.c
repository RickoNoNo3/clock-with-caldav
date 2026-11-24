/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/future.h"
#include "backends/edit.h"
#include "backends/meeting.h"
#include "calendar/overlay.h"
#include "calendar/revision.h"
#include <glib/gi18n-lib.h>
typedef struct {
  gchar *old_uid, *new_uid, *old_revision, *new_revision;
  ICalComponent *old_base, *old_desired, *new_base, *new_desired, *draft;
} Plan;
static void plan_free(Plan *plan) {
  if (!plan) return;
  g_free(plan->old_uid); g_free(plan->new_uid); g_free(plan->old_revision); g_free(plan->new_revision);
  g_clear_object(&plan->old_base); g_clear_object(&plan->old_desired); g_clear_object(&plan->new_base); g_clear_object(&plan->new_desired); g_clear_object(&plan->draft); g_free(plan);
}
G_DEFINE_AUTOPTR_CLEANUP_FUNC(Plan, plan_free)
static gboolean conflict(GError **error) {
  g_set_error_literal(error, E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC, _("The series changed while its future occurrences were being saved")); return FALSE;
}
static ICalComponent *read_component(GKeyFile *key, const gchar *name, gboolean event, GError **error) {
  g_autofree gchar *text = g_key_file_get_string(key, "Split", name, error); if (!text) return NULL;
  ICalComponent *component = i_cal_component_new_from_string(text);
  if (!component || i_cal_component_count_errors(component) || i_cal_component_isa(component) != (event ? I_CAL_VEVENT_COMPONENT : I_CAL_VCALENDAR_COMPONENT)) {
    g_clear_object(&component); g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("The saved series split contains invalid calendar data"));
  }
  return component;
}
static Plan *read_plan(const CwcPending *pending, GError **error) {
  g_autoptr(GKeyFile) key = g_key_file_new();
  if (!g_key_file_load_from_data(key, pending->split_plan, -1, G_KEY_FILE_NONE, error)) return NULL;
  g_autoptr(Plan) plan = g_new0(Plan, 1);
  if (g_key_file_get_integer(key, "Split", "version", error) != 1) {
    if (!error || !*error) g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("Unsupported series split format"));
    return NULL;
  }
#define STRING(field, name) do { plan->field = g_key_file_get_string(key, "Split", name, error); if (!plan->field) return NULL; } while (0)
  STRING(old_uid, "old-uid"); STRING(new_uid, "new-uid"); STRING(old_revision, "old-revision"); STRING(new_revision, "new-revision");
#undef STRING
#define COMPONENT(field, name, event) do { plan->field = read_component(key, name, event, error); if (!plan->field) return NULL; } while (0)
  COMPONENT(old_base, "old-base", FALSE); COMPONENT(old_desired, "old-desired", FALSE);
  COMPONENT(new_base, "new-base", FALSE); COMPONENT(new_desired, "new-desired", FALSE); COMPONENT(draft, "draft", TRUE);
#undef COMPONENT
  if (g_strcmp0(plan->old_uid, i_cal_component_get_uid(pending->draft)) || g_strcmp0(plan->new_uid, pending->id) || !g_strcmp0(plan->old_uid, plan->new_uid)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("The saved series split has inconsistent identifiers")); return NULL;
  }
  return g_steal_pointer(&plan);
}
gboolean cwc_future_targets(const CwcPending *pending, ICalComponent **before, ICalComponent **after, GError **error) {
  g_autoptr(Plan) plan = read_plan(pending, error); if (!plan) return FALSE;
  *before = cwc_component_clone(plan->old_desired); *after = cwc_component_clone(plan->new_desired); return TRUE;
}
static gchar *serialize(Plan *plan) {
  g_autoptr(GKeyFile) key = g_key_file_new(); g_key_file_set_integer(key, "Split", "version", 1);
  g_key_file_set_string(key, "Split", "old-uid", plan->old_uid); g_key_file_set_string(key, "Split", "new-uid", plan->new_uid);
  g_key_file_set_string(key, "Split", "old-revision", plan->old_revision ?: ""); g_key_file_set_string(key, "Split", "new-revision", plan->new_revision ?: "");
  ICalComponent *objects[] = {plan->old_base, plan->old_desired, plan->new_base, plan->new_desired, plan->draft};
  const gchar *names[] = {"old-base", "old-desired", "new-base", "new-desired", "draft"};
  for (guint i = 0; i < G_N_ELEMENTS(objects); i++) {
    g_autofree gchar *text = cwc_component_serialize(objects[i]); g_key_file_set_string(key, "Split", names[i], text);
  }
  return g_key_file_to_data(key, NULL, NULL);
}
static GPtrArray *events(ICalComponent *calendar) {
  GPtrArray *result = g_ptr_array_new_with_free_func(g_object_unref);
  if (calendar) {
    ICalComponent *comp = i_cal_component_get_first_component(calendar, I_CAL_VEVENT_COMPONENT);
    while (comp) { g_ptr_array_add(result, comp); comp = i_cal_component_get_next_component(calendar, I_CAL_VEVENT_COMPONENT); }
  }
  return result;
}
static gboolean equal(const CwcFamily *current, ICalComponent *desired) {
  g_autoptr(GPtrArray) objects = events(desired); if (current->family->len != objects->len) return FALSE;
  for (guint i = 0; i < objects->len; i++) {
    gboolean found = FALSE;
    for (guint j = 0; j < current->family->len; j++) if (cwc_component_content_equal(objects->pdata[i], current->family->pdata[j])) { found = TRUE; break; }
    if (!found) return FALSE;
  }
  return TRUE;
}
static Plan *prepare(ECalClient *client, CwcPending *pending, Plan *previous, GCancellable *cancel, GError **error) {
  g_autoptr(CwcFamily) old = cwc_calendar_family_read(client, i_cal_component_get_uid(pending->draft), cancel, error); if (!old) return NULL;
  if (!old->family->len || g_strcmp0(old->revision, pending->revision)) { conflict(error); return NULL; }
  g_autoptr(CwcFamily) next = cwc_calendar_family_read(client, pending->id, cancel, error); if (!next) return NULL;
  if (next->family->len && (!previous || !equal(next, previous->new_desired))) { conflict(error); return NULL; }
  g_autoptr(GPtrArray) objects = g_ptr_array_new_with_free_func(g_object_unref), operations = g_ptr_array_new();
  gint64 cut=0;
  if(pending->meeting_action && !cwc_meeting_recurrence_slot(client,pending->draft,&cut,cancel,error)) return NULL;
  for (guint i = 0; i < old->family->len; i++) {
    ICalComponent *original=old->family->pdata[i];g_autoptr(ICalComponent) copy=cwc_component_clone(original);
    if(pending->meeting_action && e_cal_util_component_is_instance(original)) {
      gint64 at=0;if(!cwc_meeting_recurrence_slot(client,original,&at,cancel,error)) return NULL;
      if(at>=cut && i_cal_component_get_status(original)!=I_CAL_STATUS_CANCELLED) {
        ICalComponent *updated=cwc_meeting_apply_people_delta(copy,original,pending->base,pending->draft,pending->meeting_identity,pending->meeting_action,error);
        if(!updated) return NULL;
        g_object_unref(copy);copy=updated;
      }
    }
    g_ptr_array_add(objects,g_steal_pointer(&copy));
  }
  CwcPending preview = *pending; preview.split_plan = NULL;
  g_ptr_array_add(operations, &preview);
  if (!cwc_overlay_apply(client, objects, operations, cancel, error)) return NULL;
  g_autoptr(GPtrArray) before = g_ptr_array_new(), after = g_ptr_array_new();
  g_autofree gchar *synthetic = g_strconcat("cwc-pending-", pending->id, NULL);
  for (guint i = 0; i < objects->len; i++) {
    ICalComponent *comp = objects->pdata[i]; CwcEvent event = {.component=comp}; cwc_overlay_event(&event); g_free(event.pending_id);
    if(pending->meeting_action) {cwc_meeting_use_server(comp);e_cal_util_component_set_x_property(comp,"X-CWC-OPERATION-ID",pending->id);}
    if (!g_strcmp0(i_cal_component_get_uid(comp), synthetic)) {
      i_cal_component_set_uid(comp, pending->id);
      if (!e_cal_util_component_is_instance(comp)) {
        e_cal_util_component_set_x_property(comp, "X-CWC-OPERATION-ID", pending->id);
        if(pending->meeting_action) {
          g_autoptr(ICalProperty) related=i_cal_property_new_relatedto(i_cal_component_get_uid(pending->draft));
          g_autoptr(ICalParameter) relation=i_cal_parameter_new_reltype(I_CAL_RELTYPE_SIBLING);
          i_cal_property_add_parameter(related,relation);i_cal_component_add_property(comp,related);
        }
      }
      g_ptr_array_add(after, comp);
    } else if (!g_strcmp0(i_cal_component_get_uid(comp), i_cal_component_get_uid(pending->draft))) g_ptr_array_add(before, comp);
  }
  if (!after->len) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("Select a recurring occurrence to split the series")); return NULL; }
  Plan *plan = g_new0(Plan, 1); plan->old_uid = g_strdup(i_cal_component_get_uid(pending->draft)); plan->new_uid = g_strdup(pending->id);
  plan->old_revision = g_strdup(old->revision); plan->new_revision = g_strdup(next->revision);
  plan->old_base = cwc_component_clone(old->calendar); plan->old_desired = cwc_calendar_family_calendar(client, old->calendar, before);
  plan->new_base = next->calendar ? cwc_component_clone(next->calendar) : cwc_calendar_family_calendar(client, NULL, next->family);
  plan->new_desired = cwc_calendar_family_calendar(client, old->calendar, after); plan->draft = cwc_component_clone(pending->draft);
  return plan;
}
static gboolean apply_part(ECalClient *client, const gchar *uid, ICalComponent *desired, const gchar *revision, gboolean scheduled, GCancellable *cancel, GError **error) {
  g_autoptr(CwcFamily) current = cwc_calendar_family_read(client, uid, cancel, error); if (!current) return FALSE;
  if (equal(current, desired)) return TRUE;
  if (g_strcmp0(current->revision, revision && *revision ? revision : NULL)) return conflict(error);
  gboolean written=scheduled ? cwc_calendar_family_write_meeting(client,uid,desired,current->revision,cancel,error) :
    cwc_calendar_family_write(client,uid,desired,current->revision,cancel,error);
  if(!written) return FALSE;
  g_autoptr(CwcFamily) result = cwc_calendar_family_read(client, uid, cancel, error); if (!result) return FALSE;
  return equal(result, desired) || conflict(error);
}
gboolean cwc_future_confirm(ECalClient *client, CwcPending *pending, GCancellable *cancel, GError **error) {
  g_autoptr(Plan) plan = read_plan(pending, error); if (!plan) return FALSE;
  g_autoptr(CwcFamily) old = cwc_calendar_family_read(client, plan->old_uid, cancel, error); if (!old) return FALSE;
  g_autoptr(CwcFamily) next = cwc_calendar_family_read(client, plan->new_uid, cancel, error); if (!next) return FALSE;
  return (equal(old, plan->old_desired) && equal(next, plan->new_desired)) || conflict(error);
}
gboolean cwc_future_prepare(ECalClient *client, CwcPending *pending, const gchar *directory, GCancellable *cancel, GError **error) {
  if (pending->scope != E_CAL_OBJ_MOD_THIS_AND_FUTURE || pending->create || pending->remove) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Select a recurring occurrence to split the series")); return FALSE;
  }
  if(pending->meeting_action && (pending->meeting_action!=CWC_MEETING_INVITE || !cwc_meeting_authorize(client,pending,cancel,error))) {
    if(!error || !*error) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("Choose this occurrence or the entire series for this meeting action"));
    return FALSE;
  }
  gboolean saved = pending->split_plan && *pending->split_plan;
  g_autoptr(Plan) plan = saved ? read_plan(pending, error) : NULL;
  if (saved && !plan) return FALSE;
  if (!plan || !cwc_component_content_equal(plan->draft, pending->draft)) {
    Plan *next = prepare(client, pending, plan, cancel, error); if (!next) return FALSE;
    g_clear_pointer(&plan, plan_free); plan = next;
    g_free(pending->split_plan); pending->split_plan = serialize(plan);
    if (!cwc_outbox_store(directory, pending, error)) return FALSE;
  }
  return TRUE;
}
gboolean cwc_future_apply(ECalClient *client, CwcPending *pending, const gchar *directory, GCancellable *cancel, GError **error) {
  if (!cwc_future_prepare(client, pending, directory, cancel, error)) return FALSE;
  g_autoptr(Plan) plan = read_plan(pending, error); if (!plan) return FALSE;
  /* The new resource is committed first. The original remains available if
   * its conditional update needs review. Both payloads survive interruption. */
  if (!apply_part(client, plan->new_uid, plan->new_desired, plan->new_revision, pending->meeting_action!=CWC_MEETING_NONE, cancel, error)) return FALSE;
  /* EDS 3.44 cannot consume created and modified lists in one multiget.
   * Confirm the new resource in its cache before changing the old resource,
   * so a reconnect can resume the two steps with distinct refresh batches. */
  if(!cwc_calendar_family_wait(client,plan->new_uid,plan->new_desired,cancel,error)) return FALSE;
  if (!apply_part(client, plan->old_uid, plan->old_desired, plan->old_revision, pending->meeting_action!=CWC_MEETING_NONE, cancel, error)) {
    g_prefix_error(error, "%s", _("The future series is saved; the original series still needs confirmation: ")); return FALSE;
  }
  if (!cwc_future_confirm(client, pending, cancel, error)) return FALSE;
  return cwc_calendar_family_wait(client, plan->new_uid, plan->new_desired, cancel, error) &&
    cwc_calendar_family_wait(client, plan->old_uid, plan->old_desired, cancel, error);
}
