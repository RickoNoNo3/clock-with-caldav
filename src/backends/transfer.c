/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/transfer.h"
#include "backends/import.h"
#include "backends/edit.h"
#include "calendar/import.h"
#include <glib/gi18n-lib.h>
static gboolean conflict(GError **error,const gchar *message) { g_set_error_literal(error,E_CLIENT_ERROR,E_CLIENT_ERROR_OUT_OF_SYNC,message); return FALSE; }
CwcPending *cwc_transfer_prepare(ECalClient *client,const gchar *target,const gchar *uid,gboolean move,GCancellable *cancel,GError **error) {
  const gchar *origin=e_source_get_uid(e_client_get_source(E_CLIENT(client)));
  if(!target || !*target || (move && !g_strcmp0(target,origin))) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Choose a different calendar for the move")); return NULL; }
  g_autoptr(CwcFamily) family=cwc_calendar_family_read(client,uid,cancel,error); if(!family) return NULL;
  if(!family->family->len) { g_set_error_literal(error,E_CAL_CLIENT_ERROR,E_CAL_CLIENT_ERROR_OBJECT_NOT_FOUND,_("The saved event is no longer available")); return NULL; }
  g_autoptr(ICalComponent) resource=cwc_calendar_family_calendar(client,family->calendar,family->family);
  if(!move) { g_autofree gchar *copy_uid=g_uuid_string_random(); cwc_ical_resource_set_uid(resource,copy_uid); }
  g_autoptr(CwcPending) pending=cwc_import_pending(target,resource,error); if(!pending) return NULL;
  pending->copy=!move;
  if(move) { pending->move_calendar=g_strdup(origin); pending->move_revision=g_strdup(family->revision); }
  return g_steal_pointer(&pending);
}
static ECalClient *source_client(ESourceRegistry *registry,CwcPending *pending,GCancellable *cancel,GError **error) {
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,pending->move_calendar);
  if(!source || !e_source_registry_check_enabled(registry,source)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Enable the source calendar to continue this move")); return NULL; }
  return cwc_calendar_connect(source,cancel,error);
}
static gboolean target_owned(ECalClient *target,CwcPending *pending,GCancellable *cancel,GError **error) {
  g_autoptr(CwcFamily) current=cwc_calendar_family_read(target,i_cal_component_get_uid(pending->draft),cancel,error); if(!current) return FALSE;
  for(guint k=0;k<current->family->len;k++) {
    g_autofree gchar *operation=e_cal_util_component_dup_x_property(current->family->pdata[k],"X-CWC-OPERATION-ID");
    if(g_strcmp0(operation,pending->id)) return conflict(error,_("The destination already contains this event UID. Keep both calendars and review the move."));
  }
  return TRUE;
}
static gboolean target_contents(ECalClient *target,CwcPending *pending,gboolean create,GCancellable *cancel,GError **error) {
  gboolean ok=create ? cwc_import_apply(target,pending,cancel,error) : cwc_import_confirm(target,pending,cancel,error);
  if(!ok && error && *error && cwc_calendar_is_conflict(*error)) { g_clear_error(error); return conflict(error,_("The destination changed. Keep both calendars and review the move.")); }
  return ok;
}
gboolean cwc_transfer_confirm(ESourceRegistry *registry,ECalClient *target,CwcPending *pending,GCancellable *cancel,GError **error) {
  if(!pending->move_stage) return conflict(error,_("Confirm the destination before completing this move"));
  if(!target_owned(target,pending,cancel,error) || !target_contents(target,pending,FALSE,cancel,error)) return FALSE;
  g_autoptr(ECalClient) origin=source_client(registry,pending,cancel,error); if(!origin) return FALSE;
  const gchar *uid=i_cal_component_get_uid(pending->draft);
  g_autoptr(CwcFamily) current=cwc_calendar_family_read(origin,uid,cancel,error); if(!current) return FALSE;
  if(current->family->len) return conflict(error,_("The source event is still present. Review the move before retrying."));
  return cwc_calendar_family_wait(origin,uid,NULL,cancel,error);
}
gboolean cwc_transfer_apply(ESourceRegistry *registry,ECalClient *target,CwcPending *pending,const gchar *directory,GCancellable *cancel,GError **error) {
  g_autoptr(ECalClient) origin=source_client(registry,pending,cancel,error); if(!origin) return FALSE;
  const gchar *uid=i_cal_component_get_uid(pending->draft);
  g_autoptr(CwcFamily) current=cwc_calendar_family_read(origin,uid,cancel,error); if(!current) return FALSE;
  if((!current->family->len && !pending->move_stage) || (current->family->len && g_strcmp0(current->revision,pending->move_revision)))
    return conflict(error,_("The source event changed. Keep both calendars and review the move."));
  if(!target_owned(target,pending,cancel,error)) return FALSE;
  if(!target_contents(target,pending,TRUE,cancel,error)) return FALSE;
  if(!pending->move_stage) {
    /* A durable acknowledgement precedes deletion. Recovery can distinguish
     * a missing source after deletion from one removed before the move. */
    pending->move_stage=1;
    if(!cwc_outbox_store(directory,pending,error)) { pending->move_stage=0; return FALSE; }
  }
  if(current->family->len && !cwc_calendar_remove_revision(origin,pending->draft,E_CAL_OBJ_MOD_ALL,pending->move_revision,cancel,error)) return FALSE;
  return cwc_transfer_confirm(registry,target,pending,cancel,error);
}
