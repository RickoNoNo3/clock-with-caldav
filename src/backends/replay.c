/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/replay.h"
#include "backends/records-pending.h"
#include "backends/availability-pending.h"
#include "backends/meeting.h"
#include "backends/import.h"
#include "backends/transfer.h"
#include "backends/edit.h"
#include "backends/future.h"
#include "calendar/revision.h"
#include "calendar/recurrence.h"
#include <glib/gi18n-lib.h>
gint64 cwc_retry_after(const gchar *value,gint64 now) {
  if(!value || now<0) return 0;
  g_autofree gchar *text=g_strdup(value);g_strstrip(text);if(!*text) return 0;
  gboolean numeric=TRUE;for(const gchar *c=text;*c;c++) if(!g_ascii_isdigit(*c)) {numeric=FALSE;break;}
  if(numeric) {
    guint64 seconds=g_ascii_strtoull(text,NULL,10);
    return seconds>(guint64)(G_MAXINT64-now) ? G_MAXINT64:now+(gint64)seconds;
  }
#if EDS_CHECK_VERSION(3,46,0)
  g_autoptr(GDateTime) date=soup_date_time_new_from_http_string(text);
  return date ? MAX(now,g_date_time_to_unix(date)):0;
#else
  SoupDate *date=soup_date_new_from_string(text);if(!date) return 0;
  gint64 result=MAX(now,(gint64)soup_date_to_time_t(date));soup_date_free(date);return result;
#endif
}
gboolean cwc_pending_retryable(const GError *error) {
  if (!error) return FALSE;
  if (error->domain == G_IO_ERROR) switch (error->code) {
    case G_IO_ERROR_CANCELLED: case G_IO_ERROR_TIMED_OUT: case G_IO_ERROR_WOULD_BLOCK:
    case G_IO_ERROR_HOST_NOT_FOUND: case G_IO_ERROR_HOST_UNREACHABLE: case G_IO_ERROR_NETWORK_UNREACHABLE:
    case G_IO_ERROR_CONNECTION_REFUSED: case G_IO_ERROR_CONNECTION_CLOSED: case G_IO_ERROR_NOT_CONNECTED:
      return TRUE;
    default: break;
  }
#if !EDS_CHECK_VERSION(3,46,0)
  if(error->domain==E_SOUP_SESSION_ERROR && (error->code==SOUP_STATUS_CANT_RESOLVE || error->code==SOUP_STATUS_CANT_CONNECT || error->code==SOUP_STATUS_IO_ERROR)) return TRUE;
#endif
  if (g_error_matches(error, E_CLIENT_ERROR, E_CLIENT_ERROR_REPOSITORY_OFFLINE)) return TRUE;
  return error->domain == E_SOUP_SESSION_ERROR && (error->code == 408 || error->code == 429 || (error->code >= 500 && error->code < 600));
}
void cwc_pending_set_failure(CwcPending *pending, const GError *error) {
  g_free(pending->last_error); pending->last_error = g_strdup(error->message);
  pending->blocked = !cwc_pending_retryable(error); pending->attempts = MIN(pending->attempts, 30u) + 1;
  guint seconds = MIN(300u, 5u << MIN(pending->attempts - 1, 6u));
  /* A server deadline can extend the local exponential backoff. */
  pending->retry_at = MAX(pending->retry_at,g_get_real_time()/G_USEC_PER_SEC + seconds);
}
static gboolean conflict(GError **error) {
  g_set_error_literal(error, E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC, _("Review conflicting changes before retrying")); return FALSE;
}
gboolean cwc_pending_confirm(ECalClient *client, CwcPending *pending, GCancellable *cancel, GError **error) {
  if(pending->availability) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Use the availability connection to recover this operation"));return FALSE;}
  if(pending->record_kind) return cwc_records_pending_confirm(client,pending,cancel,error);
  if (pending->move_calendar) {
    g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,error);
    return registry && cwc_transfer_confirm(registry,client,pending,cancel,error);
  }
  if (pending->resource) return cwc_import_confirm(client, pending, cancel, error);
  if(cwc_meeting_future_range(pending)) return cwc_meeting_range_confirm(client,pending,cancel,error);
  if (pending->split_plan && *pending->split_plan) return cwc_future_confirm(client, pending, cancel, error);
  g_autoptr(CwcEditVersion) latest = pending->scope == E_CAL_OBJ_MOD_THIS_AND_FUTURE && !pending->remove ?
    cwc_calendar_receipt(client, pending->id, cancel, error) : cwc_calendar_edit_version(client, pending->draft, pending->scope, cancel, error);
  if (!latest) return FALSE;
  if (pending->scope == E_CAL_OBJ_MOD_THIS_AND_FUTURE && !pending->remove && latest->component &&
      g_strcmp0(i_cal_component_get_uid(latest->component), i_cal_component_get_uid(pending->draft))) {
    g_autoptr(CwcEditVersion) prior = cwc_calendar_edit_version(client, pending->draft, E_CAL_OBJ_MOD_THIS, cancel, error);
    if (!prior) return FALSE;
    if (prior->component) return conflict(error);
  }
  if (cwc_meeting_uses_tag(pending)) return cwc_meeting_applied(pending, latest->component) || conflict(error);
  gboolean applied = pending->remove ? latest->component == NULL : latest->component &&
    (pending->create ? cwc_component_content_equal(pending->draft, latest->component) :
     cwc_component_changes_applied(pending->base, pending->draft, latest->component));
  if (applied && pending->remove) {
    const gchar *uid = i_cal_component_get_uid(pending->draft);
    g_autoptr(CwcFamily) current = cwc_calendar_family_read(client, uid, cancel, error); if (!current) return FALSE;
    if (current->family->len) {
      if (pending->scope == E_CAL_OBJ_MOD_ALL || !e_cal_util_component_is_instance(pending->draft)) return conflict(error);
      g_autoptr(GError) lookup_error = NULL;
      g_autoptr(ICalComponent) instance = cwc_recurrence_find(client, current->family, pending->draft, cancel, &lookup_error);
      if (lookup_error) { g_propagate_error(error, g_steal_pointer(&lookup_error)); return FALSE; }
      if (instance) return conflict(error);
    }
    return cwc_calendar_family_wait(client, uid, current->calendar, cancel, error);
  }
  return applied || conflict(error);
}
gboolean cwc_pending_apply_in_store(ECalClient *client, CwcPending *pending, const gchar *directory, GCancellable *cancel, GError **error) {
  if(pending->availability) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Use the availability connection to recover this operation"));return FALSE;}
  if(pending->record_kind) return cwc_records_pending_apply(client,pending,cancel,error);
  if(pending->meeting_action && (pending->remove || pending->resource || pending->move_calendar)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("Choose this occurrence or the entire series for this meeting action")); return FALSE; }
  if (pending->move_calendar) {
    g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,error);
    return registry && cwc_transfer_apply(registry,client,pending,directory,cancel,error);
  }
  if (pending->resource) return cwc_import_apply(client, pending, cancel, error);
  if(cwc_meeting_future_range(pending)) {
    if(cwc_meeting_range_confirm(client,pending,cancel,NULL)) return TRUE;
    return cwc_meeting_authorize(client,pending,cancel,error) && cwc_meeting_save(client,pending,cancel,error) && cwc_pending_confirm(client,pending,cancel,error);
  }
  if (pending->scope == E_CAL_OBJ_MOD_THIS_AND_FUTURE && !pending->remove) {
    if(!cwc_meeting_authorize(client,pending,cancel,error)) return FALSE;
    if (!pending->split_plan || !*pending->split_plan) {
      g_autoptr(CwcEditVersion) receipt = cwc_calendar_receipt(client, pending->id, cancel, error); if (!receipt) return FALSE;
      if (receipt->component) return cwc_pending_confirm(client, pending, cancel, error);
      g_autoptr(CwcEditVersion) latest = cwc_calendar_edit_version(client, pending->draft, pending->scope, cancel, error); if (!latest) return FALSE;
      if (!latest->component) return conflict(error);
      if (g_strcmp0(latest->revision, pending->revision)) {
        if(pending->meeting_action) return conflict(error);
        if (cwc_component_changes_conflict(pending->base, pending->draft, latest->component)) return conflict(error);
        ICalComponent *merged = cwc_component_merge_changes(pending->base, pending->draft, latest->component);
        g_clear_object(&pending->draft); pending->draft = merged;
        g_clear_object(&pending->base); pending->base = cwc_component_clone(latest->component);
        g_free(pending->revision); pending->revision = g_strdup(latest->revision);
      }
    }
    return cwc_future_apply(client, pending, directory, cancel, error);
  }
  if (!pending->remove) e_cal_util_component_set_x_property(pending->draft, "X-CWC-OPERATION-ID", pending->id);
  g_autoptr(CwcEditVersion) latest = cwc_calendar_edit_version(client, pending->draft, pending->scope, cancel, error);
  if (!latest) return FALSE;
  if (pending->remove) {
    if (!latest->component) return cwc_pending_confirm(client, pending, cancel, error);
    if (g_strcmp0(pending->revision, latest->revision)) return conflict(error);
    return cwc_calendar_remove_revision(client, pending->draft, pending->scope, pending->revision, cancel, error) && cwc_pending_confirm(client, pending, cancel, error);
  }
  /* A recorded operation may already have reached the server before the
   * process exited. Matching content acknowledges it without a second write. */
  if (cwc_meeting_uses_tag(pending) && cwc_meeting_applied(pending, latest->component)) return cwc_meeting_wait(client,pending,cancel,error);
  if (!cwc_meeting_uses_tag(pending) && latest->component && cwc_component_content_equal(pending->draft, latest->component)) return !pending->meeting_action || cwc_meeting_wait(client,pending,cancel,error);
  if (!cwc_meeting_uses_tag(pending) && !pending->create && latest->component && cwc_component_changes_applied(pending->base, pending->draft, latest->component)) return !pending->meeting_action || cwc_meeting_wait(client,pending,cancel,error);
  if(!cwc_meeting_authorize(client,pending,cancel,error)) return FALSE;
  if (pending->meeting_action)
    return cwc_meeting_save(client, pending, cancel, error) && cwc_pending_confirm(client, pending, cancel, error);
  if (pending->create) {
    if (latest->component) return conflict(error);
    return cwc_calendar_save_revision(client, pending->draft, TRUE, pending->scope, NULL, cancel, error) && cwc_pending_confirm(client, pending, cancel, error);
  }
  if (!latest->component) return conflict(error);
  if (!g_strcmp0(pending->revision, latest->revision))
    return cwc_calendar_save_revision(client, pending->draft, FALSE, pending->scope, pending->revision, cancel, error) && cwc_pending_confirm(client, pending, cancel, error);
  if (pending->meeting_action || cwc_component_changes_conflict(pending->base, pending->draft, latest->component)) return conflict(error);
  g_autoptr(ICalComponent) merged = cwc_component_merge_changes(pending->base, pending->draft, latest->component);
  e_cal_util_component_set_x_property(merged, "X-CWC-OPERATION-ID", pending->id);
  return cwc_calendar_save_revision(client, merged, FALSE, pending->scope, latest->revision, cancel, error) && cwc_pending_confirm(client, pending, cancel, error);
}
gboolean cwc_pending_apply(ECalClient *client, CwcPending *pending, GCancellable *cancel, GError **error) {
  return cwc_pending_apply_in_store(client, pending, NULL, cancel, error);
}
CwcReplayResult *cwc_replay_batch(ESourceRegistry *registry, const gchar *directory, GCancellable *cancel, GError **error) {
  g_autoptr(GPtrArray) list = cwc_outbox_list(directory, error); if (!list) return NULL;
  CwcReplayResult *result = g_new0(CwcReplayResult, 1);
  g_autoptr(GHashTable) waiting = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for (guint i = 0; i < list->len; i++) {
    if (cancel && g_cancellable_set_error_if_cancelled(cancel, error)) { g_free(result); return NULL; }
    CwcPending *listed = list->pdata[i];
    if(listed->record_kind || listed->meeting_action) continue;
    g_autofree gchar *key = listed->availability ? g_strconcat("availability:",listed->availability->target,NULL):g_strdup_printf("%zu:%s%s", strlen(listed->calendar_uid), listed->calendar_uid, i_cal_component_get_uid(listed->draft));
    if (g_hash_table_contains(waiting, key)) continue;
    g_autoptr(GError) local = NULL;
    g_autoptr(CwcOutboxLease) lease = cwc_outbox_claim(directory, listed->id, &local);
    if (!lease) {
      if (g_error_matches(local, G_IO_ERROR, G_IO_ERROR_BUSY)) { result->busy++; g_hash_table_add(waiting, g_steal_pointer(&key)); continue; }
      g_propagate_error(error, g_steal_pointer(&local)); g_free(result); return NULL;
    }
    g_autoptr(CwcPending) pending = cwc_outbox_read(directory, listed->id, &local);
    if (!pending) {
      if (g_error_matches(local, G_FILE_ERROR, G_FILE_ERROR_NOENT)) continue;
      g_propagate_error(error, g_steal_pointer(&local)); g_free(result); return NULL;
    }
    if (pending->blocked || pending->retry_at > g_get_real_time()/G_USEC_PER_SEC) {
      if (pending->blocked) result->blocked++;
      g_hash_table_add(waiting, g_steal_pointer(&key)); continue;
    }
    g_autoptr(ESource) source = e_source_registry_ref_source(registry, pending->calendar_uid);
    if (!source || !e_source_registry_check_enabled(registry, source)) {
      result->blocked++; g_hash_table_add(waiting, g_steal_pointer(&key)); continue;
    }
    g_autoptr(ECalClient) client = pending->availability ? NULL:pending->record_kind ? cwc_records_connect(source,pending->record_kind,cancel,&local):cwc_calendar_connect(source, cancel, &local);
    gboolean done = pending->availability ? cwc_availability_pending_apply(registry,directory,pending,cancel,&local):client && cwc_pending_apply_in_store(client, pending, directory, cancel, &local);
    if (done) {
      if (!cwc_outbox_remove(directory, pending->id, pending->generation, error)) { g_free(result); return NULL; }
      result->completed++;
    } else {
      if(pending->availability && g_error_matches(local,G_IO_ERROR,G_IO_ERROR_BUSY)) {result->busy++;g_hash_table_add(waiting,g_steal_pointer(&key));continue;}
      cwc_pending_set_failure(pending, local);
      if (!cwc_outbox_store(directory, pending, error)) { g_free(result); return NULL; }
      result->failed++; if (pending->blocked) result->blocked++;
      g_hash_table_add(waiting, g_steal_pointer(&key));
    }
  }
  return result;
}
