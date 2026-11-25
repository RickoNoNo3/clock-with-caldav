/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/pending.h"
#include "app/availability-review.h"
#include "backends/availability-pending.h"
#include "app/managed-pending.h"
#include <glib/gi18n-lib.h>
typedef struct {
  GtkWidget *dialog, *list, *status, *open, *discard;
  CwcSnapshot *snapshot;
  GPtrArray *operations;
  GFileMonitor *monitor;
  GCancellable *cancel;
  guint wake;
  gboolean destroyed, busy, again;
  GCallback changed; gpointer data;
} PendingWindow;
static void refresh(PendingWindow *,const CwcPending *);
static void calendar_free(gpointer data) { CwcCalendar *cal = data; g_free(cal->uid); g_free(cal->name); g_free(cal->color); g_free(cal); }
static void pending_free(gpointer data) {
  PendingWindow *window = data;
  g_clear_object(&window->monitor);g_clear_object(&window->cancel);
  cwc_snapshot_free(window->snapshot); g_clear_pointer(&window->operations, g_ptr_array_unref); g_free(window);
}
static CwcPending *selection(PendingWindow *window) {
  GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(window->list));
  return row ? g_object_get_data(G_OBJECT(row), "pending") : NULL;
}
static void selected(GtkListBox *list G_GNUC_UNUSED, GtkListBoxRow *row G_GNUC_UNUSED, PendingWindow *window) {
  CwcPending *pending = selection(window);
  gtk_widget_set_sensitive(window->open, !window->busy && pending);
  gtk_widget_set_sensitive(window->discard, !window->busy && pending);
}
typedef struct { gchar *id; guint64 generation; } Request;
static void request_free(gpointer data) { Request *request = data; g_free(request->id); g_free(request); }
static void load(GTask *task, gpointer source G_GNUC_UNUSED, gpointer data, GCancellable *cancel G_GNUC_UNUSED) {
  Request *request = data; g_autoptr(GError) error = NULL;
  g_autoptr(CwcOutboxLease) lease = request->id ? cwc_outbox_claim(NULL, request->id, &error) : NULL;
  if(request->id) {
    g_autoptr(CwcPending) pending=lease ? cwc_outbox_read(NULL,request->id,&error):NULL;
    if(pending && pending->generation!=request->generation) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_BUSY,_("Pending operation changed; reload it before removing"));
    if(pending && !error && pending->availability) {g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,&error);if(registry) cwc_availability_pending_before_discard(registry,pending,cancel,&error);}
    if(error || !pending || !cwc_outbox_remove(NULL,request->id,request->generation,&error)) {g_task_return_error(task,g_steal_pointer(&error));return;}
  }
  GPtrArray *items = cwc_outbox_list(NULL, &error);
  if (error) g_task_return_error(task, g_steal_pointer(&error)); else g_task_return_pointer(task, items, (GDestroyNotify)g_ptr_array_unref);
}
static void clear(GtkWidget *child, gpointer data G_GNUC_UNUSED) { gtk_widget_destroy(child); }
static void loaded(GObject *dialog, GAsyncResult *result, gpointer data G_GNUC_UNUSED) {
  PendingWindow *window = g_object_get_data(dialog, "pending-window"); g_autoptr(GError) error = NULL;
  GPtrArray *items = g_task_propagate_pointer(G_TASK(result), &error);
  if (window->destroyed) { if (items) g_ptr_array_unref(items); return; }
  window->busy = FALSE;
  if (error) gtk_label_set_text(GTK_LABEL(window->status), error->message);
  else {
    CwcPending *previous=selection(window);g_autofree gchar *wanted=previous ? g_strdup(previous->id):NULL;
    guint visible=0;GtkListBoxRow *chosen=NULL;
    gtk_container_foreach(GTK_CONTAINER(window->list), clear, NULL);
    g_clear_pointer(&window->operations, g_ptr_array_unref); window->operations = items;
    for (guint i = 0; i < items->len; i++) {
      CwcPending *pending = items->pdata[i]; if(pending->record_kind || pending->meeting_action) continue; CwcCalendar *cal = cwc_snapshot_calendar(window->snapshot, pending->calendar_uid);
      visible++;
      const gchar *kind = pending->availability ? _("Availability") : pending->move_calendar ? _("Move series") : pending->copy ? _("Copy series") : pending->resource ? _("Import series") : pending->remove ? _("Delete") : pending->create ? _("Create") : _("Edit event");
      g_autofree gchar *summary=pending->availability ? cwc_availability_pending_summary(pending):g_strdup(i_cal_component_get_summary(pending->draft) ?: _("Untitled event"));
      g_autofree gchar *text = g_strdup_printf("%s · %s\n%s · %s\n%s", kind, summary,
        cal ? cal->name : pending->availability ? pending->availability->collection:pending->record_kind ? (pending->record_kind==I_CAL_VTODO_COMPONENT ? _("Task list"):_("Journal list")) : _("Calendar unavailable"), pending->blocked ? _("Needs review") : _("Waiting to retry"), pending->last_error ?: "");
      GtkWidget *row = gtk_list_box_row_new(), *label = gtk_label_new(text);
      gtk_label_set_xalign(GTK_LABEL(label), 0); gtk_label_set_line_wrap(GTK_LABEL(label), TRUE); gtk_label_set_selectable(GTK_LABEL(label), TRUE);
      gtk_container_set_border_width(GTK_CONTAINER(row), 8); gtk_container_add(GTK_CONTAINER(row), label);
      g_object_set_data(G_OBJECT(row), "pending", pending); gtk_container_add(GTK_CONTAINER(window->list), row);
      if(!g_strcmp0(wanted,pending->id)) chosen=GTK_LIST_BOX_ROW(row);
    }
    gtk_label_set_text(GTK_LABEL(window->status), visible ? _("Open a draft to review and retry. Discard removes only the local pending operation.") : _("No queued changes. For attachment requests, open Attachment operations."));
    gtk_widget_show_all(window->list);
    if(chosen) gtk_list_box_select_row(GTK_LIST_BOX(window->list),chosen);
  }
  selected(NULL, NULL, window);
  if(window->again) {window->again=FALSE;refresh(window,NULL);}
}
static void refresh(PendingWindow *window, const CwcPending *remove) {
  if(window->destroyed) return;
  if (window->busy) {if(!remove) window->again=TRUE;return;}
  window->busy = TRUE; selected(NULL, NULL, window);
  gtk_label_set_text(GTK_LABEL(window->status),remove ? _("Discarding pending change…"):_("Loading pending changes…"));
  Request *request = g_new0(Request, 1);
  if (remove) { request->id = g_strdup(remove->id); request->generation = remove->generation; }
  GTask *task = g_task_new(window->dialog, window->cancel, loaded, NULL); g_task_set_task_data(task, request, request_free);
  g_task_run_in_thread(task, load); g_object_unref(task);
}
static void retry_saved(gpointer data) {
  PendingWindow *window = data;
  if (window->destroyed) return;
  refresh(window, NULL); if (window->changed) ((void (*)(gpointer))window->changed)(window->data);
}
static void discard_response(GtkDialog *dialog, gint response, PendingWindow *window) {
  if (!window->destroyed && response == GTK_RESPONSE_OK) {
    CwcPending *pending = g_object_get_data(G_OBJECT(dialog), "pending"); refresh(window, pending);
  }
  gtk_widget_destroy(GTK_WIDGET(dialog));
}
static void response(GtkDialog *dialog, gint id, PendingWindow *window) {
  if (id == GTK_RESPONSE_CLOSE || id == GTK_RESPONSE_DELETE_EVENT) { gtk_widget_destroy(GTK_WIDGET(dialog)); return; }
  if (window->busy) return;
  CwcPending *pending = selection(window);
  if (id == 1001) refresh(window, NULL);
  else if (id == 1002 && pending) {if(pending->availability) cwc_availability_review_open(GTK_WINDOW(dialog),pending->id,pending->generation);else cwc_editor_recover(GTK_WINDOW(dialog), window->snapshot, pending, G_CALLBACK(retry_saved), window);}
  else if (id == 1003 && pending) {
    GtkWidget *confirm = gtk_message_dialog_new(GTK_WINDOW(dialog), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
      GTK_MESSAGE_QUESTION, GTK_BUTTONS_OK_CANCEL, "%s", _("Discard this local pending operation? Calendar data on the server is preserved."));
    /* The confirmation owns an immutable copy of the selected generation. */
    CwcPending *copy = g_new0(CwcPending, 1); copy->id = g_strdup(pending->id); copy->generation = pending->generation;
    g_object_set_data_full(G_OBJECT(confirm), "pending", copy, (GDestroyNotify)cwc_pending_free);
    g_signal_connect(confirm, "response", G_CALLBACK(discard_response), window); gtk_widget_show(confirm);
  }
}
static void attachment_operations(GtkButton *button G_GNUC_UNUSED,PendingWindow *window) { if(!window->destroyed) cwc_managed_pending_open(GTK_WINDOW(window->dialog)); }
static gboolean update(gpointer data) { PendingWindow *window = data; window->wake = 0; if (!window->destroyed) refresh(window, NULL); return G_SOURCE_REMOVE; }
static void file_changed(GFileMonitor *monitor G_GNUC_UNUSED, GFile *file, GFile *other, GFileMonitorEvent event G_GNUC_UNUSED, PendingWindow *window) {
  g_autofree gchar *name = g_file_get_basename(file), *target = other ? g_file_get_basename(other) : NULL;
  if (!window->destroyed && !window->wake && (g_str_has_suffix(name, ".ini") || (target && g_str_has_suffix(target, ".ini")))) window->wake = g_timeout_add(250, update, window);
}
static void destroyed(GtkWidget *widget G_GNUC_UNUSED, PendingWindow *window) {
  window->destroyed = TRUE;g_cancellable_cancel(window->cancel);
  if (window->wake) { g_source_remove(window->wake); window->wake = 0; }
  if (window->monitor) { g_file_monitor_cancel(window->monitor); g_signal_handlers_disconnect_by_data(window->monitor, window); }
}
GtkWidget *cwc_pending_open(GtkWindow *parent, CwcSnapshot *snapshot, GCallback changed, gpointer data) {
  PendingWindow *window = g_new0(PendingWindow, 1);window->cancel=g_cancellable_new(); window->changed = changed; window->data = data;
  window->snapshot = g_new0(CwcSnapshot, 1); window->snapshot->calendars = g_ptr_array_new_with_free_func(calendar_free);
  window->snapshot->events = g_ptr_array_new_with_free_func((GDestroyNotify)cwc_event_free); window->snapshot->errors = g_string_new(NULL);
  for (guint i = 0; snapshot && i < snapshot->calendars->len; i++) {
    CwcCalendar *source = snapshot->calendars->pdata[i], *copy = g_new0(CwcCalendar, 1); *copy = *source;
    copy->uid = g_strdup(source->uid); copy->name = g_strdup(source->name); copy->color = g_strdup(source->color); g_ptr_array_add(window->snapshot->calendars, copy);
  }
  window->dialog = gtk_dialog_new_with_buttons(_("Pending changes"), parent, GTK_DIALOG_DESTROY_WITH_PARENT,
    _("Close"), GTK_RESPONSE_CLOSE, _("Refresh"), 1001, _("Open draft"), 1002, _("Discard pending change"), 1003, NULL);
  gtk_widget_set_name(window->dialog, "pending-changes"); gtk_window_set_default_size(GTK_WINDOW(window->dialog), 720, 480);
  window->open = gtk_dialog_get_widget_for_response(GTK_DIALOG(window->dialog), 1002); gtk_widget_set_name(window->open, "pending-open");
  window->discard = gtk_dialog_get_widget_for_response(GTK_DIALOG(window->dialog), 1003); gtk_widget_set_name(window->discard, "pending-discard");
  GtkWidget *attachment_button=gtk_button_new_with_label(_("Attachment operations…")); gtk_widget_set_name(attachment_button,"pending-attachments"); gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(window->dialog))),attachment_button,FALSE,FALSE,6); g_signal_connect(attachment_button,"clicked",G_CALLBACK(attachment_operations),window);
  window->list = gtk_list_box_new(); gtk_widget_set_name(window->list, "pending-list");
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL); gtk_container_add(GTK_CONTAINER(scroll), window->list); gtk_widget_set_vexpand(scroll, TRUE);
  GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(window->dialog)); gtk_container_set_border_width(GTK_CONTAINER(content), 8);
  gtk_box_pack_start(GTK_BOX(content), scroll, TRUE, TRUE, 0); window->status = gtk_label_new(NULL); gtk_widget_set_name(window->status, "pending-status"); gtk_label_set_line_wrap(GTK_LABEL(window->status), TRUE);
  gtk_box_pack_start(GTK_BOX(content), window->status, FALSE, FALSE, 8);
  g_object_set_data_full(G_OBJECT(window->dialog), "pending-window", window, pending_free);
  g_signal_connect(window->list, "row-selected", G_CALLBACK(selected), window);
  g_signal_connect(window->dialog, "response", G_CALLBACK(response), window); g_signal_connect(window->dialog, "destroy", G_CALLBACK(destroyed), window);
  g_autofree gchar *path = g_build_filename(g_get_user_data_dir(), "clock-with-caldav", "outbox", NULL);
  if (g_mkdir_with_parents(path, 0700) == 0) {
    g_autoptr(GFile) file = g_file_new_for_path(path); window->monitor = g_file_monitor_directory(file, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
    if (window->monitor) g_signal_connect(window->monitor, "changed", G_CALLBACK(file_changed), window);
  }
  gtk_widget_show_all(window->dialog); refresh(window, NULL); return window->dialog;
}
