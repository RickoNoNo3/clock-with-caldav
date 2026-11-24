/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "calendar/pending-watch.h"
#include <string.h>
struct _CwcPendingWatch {
  GObject parent;
  GFileMonitor *monitor;
  guint wake, poll;
  gchar *path, *fingerprint;
  gboolean checking;
};
G_DEFINE_TYPE(CwcPendingWatch, cwc_pending_watch, G_TYPE_OBJECT)
static gint name_order(gconstpointer a, gconstpointer b) { return g_strcmp0(*(gchar *const *)a, *(gchar *const *)b); }
static void fingerprint(GTask *task, gpointer source G_GNUC_UNUSED, gpointer data, GCancellable *cancel G_GNUC_UNUSED) {
  const gchar *path = data;
  g_autoptr(GChecksum) checksum = g_checksum_new(G_CHECKSUM_SHA256);
  g_autoptr(GError) error = NULL;
  g_autoptr(GDir) dir = g_dir_open(path, 0, &error);
  if (!dir) { g_task_return_pointer(task, g_strdup_printf("directory-error:%u:%d", error->domain, error->code), g_free); return; }
  g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
  const gchar *name;
  while ((name = g_dir_read_name(dir))) if (g_str_has_suffix(name, ".ini")) g_ptr_array_add(names, g_strdup(name));
  g_ptr_array_sort(names, name_order);
  for (guint i = 0; i < names->len; i++) {
    name = names->pdata[i];
    g_checksum_update(checksum, (const guchar *)name, strlen(name)+1);
    g_autofree gchar *file = g_build_filename(path, name, NULL), *contents = NULL;
    gsize length;
    if (g_file_get_contents(file, &contents, &length, &error)) g_checksum_update(checksum, (const guchar *)contents, length);
    else {
      g_autofree gchar *failure = g_strdup_printf("file-error:%u:%d", error->domain, error->code);
      g_checksum_update(checksum, (const guchar *)failure, strlen(failure)); g_clear_error(&error);
    }
    g_checksum_update(checksum, (const guchar *)"", 1);
  }
  g_task_return_pointer(task, g_strdup(g_checksum_get_string(checksum)), g_free);
}
static void checked(GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data) {
  GWeakRef *weak = data;
  g_autoptr(CwcPendingWatch) self = g_weak_ref_get(weak);
  g_autofree gchar *current = g_task_propagate_pointer(G_TASK(result), NULL);
  if (self) {
    self->checking = FALSE;
    if (g_strcmp0(self->fingerprint, current)) {
      g_free(self->fingerprint); self->fingerprint = g_steal_pointer(&current);
      g_signal_emit_by_name(self, "changed");
    }
  }
  g_weak_ref_clear(weak); g_free(weak);
}
static gboolean poll(gpointer data) {
  CwcPendingWatch *self = data;
  if (!self->checking) {
    self->checking = TRUE;
    GWeakRef *weak = g_new0(GWeakRef, 1); g_weak_ref_init(weak, self);
    GTask *task = g_task_new(NULL, NULL, checked, weak);
    g_task_set_task_data(task, g_strdup(self->path), g_free);
    g_task_run_in_thread(task, fingerprint); g_object_unref(task);
  }
  return G_SOURCE_CONTINUE;
}
static gboolean notify(gpointer data) { CwcPendingWatch *self = data; self->wake = 0; g_signal_emit_by_name(self, "changed"); return G_SOURCE_REMOVE; }
static void changed(GFileMonitor *monitor G_GNUC_UNUSED, GFile *file, GFile *other, GFileMonitorEvent event G_GNUC_UNUSED, CwcPendingWatch *self) {
  g_autofree gchar *name = g_file_get_basename(file), *target = other ? g_file_get_basename(other) : NULL;
  if (!self->wake && (g_str_has_suffix(name, ".ini") || (target && g_str_has_suffix(target, ".ini")))) self->wake = g_timeout_add(200, notify, self);
}
static void dispose(GObject *object) {
  CwcPendingWatch *self = CWC_PENDING_WATCH(object);
  if (self->wake) { g_source_remove(self->wake); self->wake = 0; }
  if (self->poll) { g_source_remove(self->poll); self->poll = 0; }
  if (self->monitor) { g_file_monitor_cancel(self->monitor); g_signal_handlers_disconnect_by_data(self->monitor, self); }
  g_clear_object(&self->monitor); G_OBJECT_CLASS(cwc_pending_watch_parent_class)->dispose(object);
}
static void finalize(GObject *object) {
  CwcPendingWatch *self = CWC_PENDING_WATCH(object);
  g_free(self->path); g_free(self->fingerprint);
  G_OBJECT_CLASS(cwc_pending_watch_parent_class)->finalize(object);
}
static void cwc_pending_watch_class_init(CwcPendingWatchClass *klass) {
  G_OBJECT_CLASS(klass)->dispose = dispose;
  G_OBJECT_CLASS(klass)->finalize = finalize;
  g_signal_new("changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}
static void cwc_pending_watch_init(CwcPendingWatch *self G_GNUC_UNUSED) { }
CwcPendingWatch *cwc_pending_watch_new_for_directory(const gchar *directory) {
  CwcPendingWatch *self = g_object_new(CWC_TYPE_PENDING_WATCH, NULL);
  self->path = g_strdup(directory);
  if (g_mkdir_with_parents(self->path, 0700) == 0) {
    g_autoptr(GFile) file = g_file_new_for_path(self->path); self->monitor = g_file_monitor_directory(file, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
    if (self->monitor) g_signal_connect(self->monitor, "changed", G_CALLBACK(changed), self);
  }
  if (!self->monitor) {
    /* Content hashes detect atomic replacement and changes on coarse clocks.
     * Worker tasks hold weak references so closing a view releases its watch. */
    self->poll = g_timeout_add_seconds(2, poll, self); poll(self);
  }
  return self;
}

CwcPendingWatch *cwc_pending_watch_new(void) {
  g_autofree gchar *directory=g_build_filename(g_get_user_data_dir(),"clock-with-caldav","outbox",NULL);
  return cwc_pending_watch_new_for_directory(directory);
}
