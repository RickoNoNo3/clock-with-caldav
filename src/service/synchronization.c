/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "service/synchronization.h"
#include "backends/inbox-actions.h"
#include "service/collection-monitor.h"
#include <glib/gi18n-lib.h>
struct _CwcSynchronization {
  GObject parent;
  ESourceRegistry *registry;
  GFileMonitor *monitor;
  GNetworkMonitor *network;
  GCancellable *cancel;
  CwcCollectionMonitor *collections;
  guint timer, wake;
  gboolean running, stopped, again;
};
G_DEFINE_TYPE(CwcSynchronization, cwc_synchronization, G_TYPE_OBJECT)
typedef struct { GWeakRef service; ESourceRegistry *registry; gchar *warning; } Work;
static void work_free(gpointer data) { Work *work = data; g_weak_ref_clear(&work->service); g_object_unref(work->registry); g_free(work->warning); g_free(work); }
gchar *cwc_synchronization_error_summary(const GError *error) {
  if (!error) return NULL;
  const gchar *domain = g_quark_to_string(error->domain);
  return g_strdup_printf(_("Calendar synchronization failed (%s, error %d)"),
                         domain ?: "unknown", error->code);
}
static void emit_safe_error(CwcSynchronization *self, const GError *error) {
  g_autofree gchar *summary = cwc_synchronization_error_summary(error);
  if (!summary) return;
  g_signal_emit_by_name(self, "sync-error", summary);
}
static void run(GTask *task, gpointer source G_GNUC_UNUSED, gpointer data, GCancellable *cancel) {
  Work *work = data; g_autoptr(GError) error = NULL, ack_error=NULL;
  CwcReplayResult *events=cwc_replay_batch(work->registry,NULL,cancel,&error);
  CwcReplayResult *acks=g_cancellable_is_cancelled(cancel) ? NULL:cwc_inbox_acks_replay(work->registry,cancel,&ack_error);
  CwcReplayResult *total=g_new0(CwcReplayResult,1);
  if(events) { *total=*events; g_free(events); }
  if(acks) { total->completed+=acks->completed; total->failed+=acks->failed; total->blocked+=acks->blocked; total->busy+=acks->busy; g_free(acks); }
  if(error) work->warning=cwc_synchronization_error_summary(error);
  if(ack_error) {
    g_autofree gchar *summary=cwc_synchronization_error_summary(ack_error);
    if(work->warning) { gchar *combined=g_strconcat(work->warning,"; ",summary,NULL); g_free(work->warning); work->warning=combined; }
    else work->warning=g_strdup(summary);
  }
  g_task_return_pointer(task,total,g_free);
}
static gboolean tick(gpointer);
static void finished(GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data G_GNUC_UNUSED) {
  Work *work = g_task_get_task_data(G_TASK(result)); g_autoptr(CwcSynchronization) self = g_weak_ref_get(&work->service);
  g_autoptr(GError) error = NULL; CwcReplayResult *batch = g_task_propagate_pointer(G_TASK(result), &error);
  if (self && !self->stopped) {
    self->running = FALSE;
    if (batch && (batch->completed || batch->failed)) g_signal_emit_by_name(self, "changed");
    if (error && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) emit_safe_error(self,error);
    if(work->warning) g_signal_emit_by_name(self,"sync-error",work->warning);
    if (self->again) { self->again = FALSE; tick(self); }
  }
  g_free(batch);
}
static gboolean tick(gpointer data) {
  CwcSynchronization *self = data;
  if (self->stopped) return G_SOURCE_REMOVE;
  if (self->running) { self->again = TRUE; return G_SOURCE_CONTINUE; }
  self->running = TRUE;
  Work *work = g_new0(Work, 1); g_weak_ref_init(&work->service, self); work->registry = g_object_ref(self->registry);
  GTask *task = g_task_new(NULL, self->cancel, finished, NULL); g_task_set_task_data(task, work, work_free);
  g_task_run_in_thread(task, run); g_object_unref(task); return G_SOURCE_CONTINUE;
}
static gboolean wake(gpointer data) { CwcSynchronization *self = data; self->wake = 0; tick(self); return G_SOURCE_REMOVE; }
static void schedule(CwcSynchronization *self) {
  if (!self->wake && !self->stopped) self->wake = g_timeout_add(250, wake, self);
}
static void changed(GFileMonitor *monitor G_GNUC_UNUSED, GFile *file, GFile *other, GFileMonitorEvent event G_GNUC_UNUSED, CwcSynchronization *self) {
  g_autofree gchar *name = g_file_get_basename(file), *target = other ? g_file_get_basename(other) : NULL;
  if (g_str_has_suffix(name, ".ini") || (target && g_str_has_suffix(target, ".ini"))) schedule(self);
}
static void network_changed(GNetworkMonitor *network G_GNUC_UNUSED, gboolean available, CwcSynchronization *self) { if (available) schedule(self); }
static void source_changed(ESourceRegistry *registry G_GNUC_UNUSED, ESource *source G_GNUC_UNUSED, CwcSynchronization *self) { schedule(self); }
void cwc_synchronization_stop(CwcSynchronization *self) {
  if (self->stopped) return;
  self->stopped = TRUE; g_cancellable_cancel(self->cancel);
  if(self->collections) cwc_collection_monitor_stop(self->collections);
  if (self->timer) { g_source_remove(self->timer); self->timer = 0; }
  if (self->wake) { g_source_remove(self->wake); self->wake = 0; }
  if (self->monitor) { g_file_monitor_cancel(self->monitor); g_signal_handlers_disconnect_by_data(self->monitor, self); }
  g_signal_handlers_disconnect_by_data(self->registry, self); g_signal_handlers_disconnect_by_data(self->network, self);
}
static void dispose(GObject *object) {
  CwcSynchronization *self = CWC_SYNCHRONIZATION(object); cwc_synchronization_stop(self);
  g_clear_object(&self->collections);
  g_clear_object(&self->registry); g_clear_object(&self->monitor); g_clear_object(&self->network); g_clear_object(&self->cancel);
  G_OBJECT_CLASS(cwc_synchronization_parent_class)->dispose(object);
}
static void cwc_synchronization_class_init(CwcSynchronizationClass *klass) {
  G_OBJECT_CLASS(klass)->dispose = dispose;
  g_signal_new("changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  g_signal_new("sync-error", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}
static void cwc_synchronization_init(CwcSynchronization *self) { self->cancel = g_cancellable_new(); }
static void collection_updated(CwcCollectionMonitor *monitor,const gchar *uid,gboolean changed,CwcSynchronization *self) {
  if(self->stopped) return;
  if(changed) g_signal_emit_by_name(self,"changed");
  g_autoptr(GError) error=cwc_collection_monitor_dup_error(monitor,uid);
  if(error) emit_safe_error(self,error);
}
CwcSynchronization *cwc_synchronization_new(ESourceRegistry *registry) {
  CwcSynchronization *self = g_object_new(CWC_TYPE_SYNCHRONIZATION, NULL); self->registry = g_object_ref(registry);
  g_autofree gchar *path = g_build_filename(g_get_user_data_dir(), "clock-with-caldav", "outbox", NULL);
  if (g_mkdir_with_parents(path, 0700) == 0) {
    g_autoptr(GFile) file = g_file_new_for_path(path); self->monitor = g_file_monitor_directory(file, G_FILE_MONITOR_WATCH_MOVES, self->cancel, NULL);
    if (self->monitor) g_signal_connect(self->monitor, "changed", G_CALLBACK(changed), self);
  }
  self->collections=cwc_collection_monitor_new(registry);g_signal_connect_object(self->collections,"updated",G_CALLBACK(collection_updated),self,0);
  self->network = g_object_ref(g_network_monitor_get_default()); g_signal_connect(self->network, "network-changed", G_CALLBACK(network_changed), self);
  g_signal_connect(registry, "source-changed", G_CALLBACK(source_changed), self); g_signal_connect(registry, "source-enabled", G_CALLBACK(source_changed), self);
  self->timer = g_timeout_add_seconds(10, tick, self); schedule(self); return self;
}
gint64 cwc_synchronization_collection_updated(CwcSynchronization *self,const gchar *uid) {return self->collections ? cwc_collection_monitor_updated(self->collections,uid):0;}
GError *cwc_synchronization_collection_error(CwcSynchronization *self,const gchar *uid) {return self->collections ? cwc_collection_monitor_dup_error(self->collections,uid):NULL;}
