/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/snapshot.h"
#include "backends/outbox.h"
#include "backends/eds-compat.h"
#include "backends/source-settings.h"
#include "backends/dav-sync-source.h"
#include "i18n.h"
gchar *cwc_snapshot_status(CwcSnapshot *snapshot) {
  GString *text=g_string_new(NULL);
  if(snapshot->state & CWC_SNAPSHOT_SIGN_IN) g_string_append_printf(text,"%s\n",_("Sign-in required — open Accounts in Calendar"));
  if(snapshot->state & CWC_SNAPSHOT_OFFLINE) g_string_append_printf(text,"%s\n",_("Offline — showing available calendar data"));
  if(snapshot->state & CWC_SNAPSHOT_SYNC_FAILED) g_string_append_printf(text,"%s\n",_("Calendar synchronization failed"));
  g_string_append(text,snapshot->errors->str);
  if(snapshot->pending_count) {
    if(text->len && text->str[text->len-1]!='\n') g_string_append_c(text,'\n');
    g_string_append_printf(text,dngettext(GETTEXT_PACKAGE,"%u pending change","%u pending changes",snapshot->pending_count),snapshot->pending_count);
  }
  return g_string_free(text,FALSE);
}
static void calendar_free(gpointer data) {
  CwcCalendar *cal = data;
  g_free(cal->uid); g_free(cal->name); g_free(cal->color); g_free(cal);
}
CwcSnapshot *cwc_snapshot_copy_calendars(const CwcSnapshot *source) {
  CwcSnapshot *copy=g_new0(CwcSnapshot,1); copy->calendars=g_ptr_array_new_with_free_func(calendar_free); copy->events=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_event_free); copy->errors=g_string_new(NULL);
  for(guint k=0;source && k<source->calendars->len;k++) { CwcCalendar *cal=source->calendars->pdata[k],*item=g_new0(CwcCalendar,1); *item=*cal; item->uid=g_strdup(cal->uid); item->name=g_strdup(cal->name); item->color=g_strdup(cal->color); g_ptr_array_add(copy->calendars,item); }
  return copy;
}
void cwc_snapshot_free(CwcSnapshot *snapshot) {
  if (!snapshot) return;
  g_ptr_array_unref(snapshot->calendars);
  g_ptr_array_unref(snapshot->events);
  g_string_free(snapshot->errors, TRUE);
  g_free(snapshot);
}
CwcCalendar *cwc_snapshot_calendar(CwcSnapshot *snapshot, const gchar *uid) {
  for (guint i = 0; i < snapshot->calendars->len; i++) {
    CwcCalendar *cal = snapshot->calendars->pdata[i];
    if (!g_strcmp0(cal->uid, uid)) return cal;
  }
  return NULL;
}
typedef struct { gint64 start, end; gchar *zone; } Request;
static void request_free(gpointer data) { Request *r = data; g_free(r->zone); g_free(r); }
static gint event_order(gconstpointer a, gconstpointer b) {
  const CwcEvent *ea = *(CwcEvent *const *)a, *eb = *(CwcEvent *const *)b;
  if(ea->start!=eb->start) return ea->start<eb->start ? -1:1;
  if(ea->end!=eb->end) return ea->end>eb->end ? -1:1;
  /* Equal-time events retain their lanes across backend enumeration and edits. */
  gint order=g_strcmp0(ea->calendar_uid,eb->calendar_uid);
  if(!order) order=g_strcmp0(i_cal_component_get_uid(ea->component),i_cal_component_get_uid(eb->component));
  if(order) return order;
  g_autofree gchar *a_rid=cwc_component_rid(ea->component),*b_rid=cwc_component_rid(eb->component);
  return g_strcmp0(a_rid,b_rid);
}
/* Classify typed backend errors; translated diagnostic text is never parsed. */
static guint failure_state(const GError *error) {
  if(!error || g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) return 0;
  if(g_error_matches(error,E_CLIENT_ERROR,E_CLIENT_ERROR_AUTHENTICATION_REQUIRED) ||
     g_error_matches(error,E_CLIENT_ERROR,E_CLIENT_ERROR_AUTHENTICATION_FAILED) ||
     g_error_matches(error,E_SOUP_SESSION_ERROR,401)) return CWC_SNAPSHOT_SIGN_IN;
  if(g_error_matches(error,E_CLIENT_ERROR,E_CLIENT_ERROR_REPOSITORY_OFFLINE) ||
     g_error_matches(error,E_CLIENT_ERROR,E_CLIENT_ERROR_OFFLINE_UNAVAILABLE) ||
     g_error_matches(error,G_IO_ERROR,G_IO_ERROR_HOST_UNREACHABLE) ||
     g_error_matches(error,G_IO_ERROR,G_IO_ERROR_NETWORK_UNREACHABLE) ||
     g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CONNECTION_REFUSED) ||
     g_error_matches(error,G_IO_ERROR,G_IO_ERROR_NOT_CONNECTED)) return CWC_SNAPSHOT_OFFLINE;
#if !EDS_CHECK_VERSION(3,46,0)
  if(error->domain==E_SOUP_SESSION_ERROR && (error->code==SOUP_STATUS_CANT_RESOLVE || error->code==SOUP_STATUS_CANT_CONNECT || error->code==SOUP_STATUS_IO_ERROR)) return CWC_SNAPSHOT_OFFLINE;
#endif
  return CWC_SNAPSHOT_SYNC_FAILED;
}
static guint source_state(ESourceRegistry *registry,ESource *source) {
  guint state=0;
  g_autoptr(ESource) current=g_object_ref(source);
  /* Parent account credentials also govern its calendar children. */
  for(guint depth=0;current && depth<32;depth++) {
    if(cwc_source_authorization_pending_get(current)) state|=CWC_SNAPSHOT_SIGN_IN;
    ESourceConnectionStatus status=e_source_get_connection_status(current);
    if(status==E_SOURCE_CONNECTION_STATUS_AWAITING_CREDENTIALS) state|=CWC_SNAPSHOT_SIGN_IN;
    if(status==E_SOURCE_CONNECTION_STATUS_SSL_FAILED) state|=CWC_SNAPSHOT_SYNC_FAILED;
    g_autofree gchar *parent=e_source_dup_parent(current);
    g_clear_object(&current);
    if(parent && *parent) current=e_source_registry_ref_source(registry,parent);
  }
  return state;
}
static void load(GTask *task, gpointer source G_GNUC_UNUSED, gpointer data, GCancellable *cancel) {
  Request *r = data;
  g_log(GETTEXT_PACKAGE, G_LOG_LEVEL_DEBUG, "Snapshot %p: opening registry", r);
  g_autoptr(GError) error = NULL;
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(cancel, &error);
  if (!registry) { g_task_return_error(task, g_steal_pointer(&error)); return; }
  g_log(GETTEXT_PACKAGE, G_LOG_LEVEL_DEBUG, "Snapshot %p: registry ready", r);
  CwcSnapshot *snapshot = g_new0(CwcSnapshot, 1);
  snapshot->calendars = g_ptr_array_new_with_free_func(calendar_free);
  snapshot->events = g_ptr_array_new_with_free_func((GDestroyNotify)cwc_event_free);
  snapshot->errors = g_string_new(NULL);
  g_autoptr(GPtrArray) pending = cwc_outbox_list(NULL, &error);
  if (error) { snapshot->state|=failure_state(error); g_string_append_printf(snapshot->errors, "%s\n", error->message); g_clear_error(&error); }
  GList *sources = e_source_registry_list_sources(registry, E_SOURCE_EXTENSION_CALENDAR);
  g_autoptr(ESource) default_calendar = e_source_registry_ref_default_calendar(registry);
  for (GList *it = sources; it && !g_cancellable_is_cancelled(cancel); it = it->next) {
    ESource *src = it->data;
    if (!e_source_registry_check_enabled(registry, src)) continue;
    ESourceSelectable *sel = e_source_get_extension(src, E_SOURCE_EXTENSION_CALENDAR);
    CwcCalendar *cal = g_new0(CwcCalendar, 1);
    cal->uid = g_strdup(e_source_get_uid(src));
    cal->name = g_strdup(e_source_get_display_name(src));
    cal->color = e_source_selectable_dup_color(sel);
    cal->selected = e_source_selectable_get_selected(sel);
    cal->default_calendar = default_calendar && e_source_equal(src, default_calendar);
    g_ptr_array_add(snapshot->calendars, cal);
    if(cal->selected) {
      snapshot->state|=source_state(registry,src);
      g_autoptr(CwcDavSyncContext) context=cwc_dav_sync_context_new(registry,src,NULL);
      g_autoptr(GError) sync=context ? cwc_dav_sync_state_dup_error(context->source,context->binding,context->collection):NULL;
      if(sync) {snapshot->state|=failure_state(sync);g_string_append_printf(snapshot->errors,"%s: %s\n",cal->name,sync->message);}
    }
    g_autoptr(ECalClient) client = cwc_calendar_connect(src, cancel, &error);
    g_log(GETTEXT_PACKAGE, G_LOG_LEVEL_DEBUG, "Snapshot %p: calendar connection %s", r, client ? "ready" : "failed");
    if (client) {
      cal->writable = !e_client_is_readonly(E_CLIENT(client));
      if(!cal->selected) continue;
      if(!cwc_calendar_is_local(client) && !e_client_is_online(E_CLIENT(client))) snapshot->state|=CWC_SNAPSHOT_OFFLINE;
      for (guint i = 0; pending && i < pending->len; i++) if (!g_strcmp0(((CwcPending *)pending->pdata[i])->calendar_uid, cal->uid)) snapshot->pending_count++;
      ICalTimezone *zone = cwc_display_timezone(r->zone);
      if (zone) e_cal_client_set_default_timezone(client, zone);
      CwcQueryInfo info = {0};
      GPtrArray *events = cwc_calendar_query_pending_full(client, r->start, r->end, pending, &info, cancel, &error);
      cal->writable = !e_client_is_readonly(E_CLIENT(client));
      if (info.saved_copy || info.message) g_string_append_printf(snapshot->errors, "%s: %s%s%s\n", cal->name, info.saved_copy ? _("Using saved calendar data") : "", info.saved_copy && info.message ? " · " : "", info.message ?: "");
      if(info.error_domain) { GError detail={info.error_domain,info.error_code,info.message}; snapshot->state|=failure_state(&detail); }
      g_free(info.message);
      g_log(GETTEXT_PACKAGE, G_LOG_LEVEL_DEBUG, "Snapshot %p: query %s", r, events ? "ready" : "failed");
      if (events) {
        while (events->len) g_ptr_array_add(snapshot->events, g_ptr_array_steal_index(events, events->len - 1));
        g_ptr_array_unref(events);
      }
    }
    if (error) {
      if(cal->selected) {
        snapshot->state|=failure_state(error);
        g_string_append_printf(snapshot->errors, "%s: %s\n", cal->name, error->message);
      }
      g_clear_error(&error);
    }
  }
  g_list_free_full(sources, g_object_unref);
  g_ptr_array_sort(snapshot->events, event_order);
  g_log(GETTEXT_PACKAGE, G_LOG_LEVEL_DEBUG, "Snapshot %p: returning %u events", r, snapshot->events->len);
  g_task_return_pointer(task, snapshot, (GDestroyNotify)cwc_snapshot_free);
}
void cwc_snapshot_load_async(gint64 start, gint64 end, const gchar *zone, GCancellable *cancel,
                             GAsyncReadyCallback callback, gpointer data) {
  GTask *task = g_task_new(NULL, cancel, callback, data);
  Request *r = g_new0(Request, 1);
  r->start = start; r->end = end; r->zone = g_strdup(zone);
  g_task_set_task_data(task, r, request_free);
  g_task_run_in_thread(task, load);
  g_object_unref(task);
}
CwcSnapshot *cwc_snapshot_load_finish(GAsyncResult *result, GError **error) {
  return g_task_propagate_pointer(G_TASK(result), error);
}
