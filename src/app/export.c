/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/export.h"
#include "backends/ical-file.h"
#include <glib/gi18n-lib.h>
typedef struct {
  gchar *calendar, *uid;
  GCancellable *cancel;
  GFile *file;
  GtkWidget *status, *calendars;
  gboolean busy, destroyed;
} Export;
static void export_free(gpointer data) {
  Export *e = data; g_free(e->calendar); g_free(e->uid); g_clear_object(&e->cancel); g_clear_object(&e->file); g_free(e);
}
typedef struct { gchar *calendar, *uid; GFile *file; GWeakRef dialog; guint count; } Work;
static void work_free(gpointer data) { Work *w = data; g_free(w->calendar); g_free(w->uid); g_object_unref(w->file); g_weak_ref_clear(&w->dialog); g_free(w); }
static void worker(GTask *task, gpointer task_source G_GNUC_UNUSED, gpointer data, GCancellable *cancel) {
  Work *w = data; g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(cancel, &error);
  g_autoptr(ESource) source = registry ? e_source_registry_ref_source(registry, w->calendar) : NULL;
  if (registry && !source) g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("Calendar is unavailable"));
  g_autoptr(ECalClient) client = source ? cwc_calendar_connect(source, cancel, &error) : NULL;
  if (client && (w->uid ? cwc_calendar_export_series(client, w->uid, w->file, cancel, &error) : cwc_calendar_export_all(client, w->file, &w->count, cancel, &error))) g_task_return_boolean(task, TRUE);
  else g_task_return_error(task, g_steal_pointer(&error));
}
static void finished(GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data G_GNUC_UNUSED) {
  GTask *task = G_TASK(result); Work *w = g_task_get_task_data(task); g_autoptr(GtkWidget) dialog = g_weak_ref_get(&w->dialog); g_autoptr(GError) error = NULL;
  gboolean success = g_task_propagate_boolean(task, &error); if (!dialog) return;
  Export *e = g_object_get_data(G_OBJECT(dialog), "series-export"); if (e->destroyed) return;
  e->busy = FALSE; if (e->calendars) gtk_widget_set_sensitive(e->calendars,TRUE);
  if (success) {
    if (!w->uid) {
      g_autofree gchar *message=g_strdup_printf(g_dngettext(GETTEXT_PACKAGE,"Exported %u series","Exported %u series",w->count),w->count), *path=g_file_get_parse_name(w->file);
      GtkWidget *done=gtk_message_dialog_new(gtk_window_get_transient_for(GTK_WINDOW(dialog)),GTK_DIALOG_DESTROY_WITH_PARENT,GTK_MESSAGE_INFO,GTK_BUTTONS_OK,"%s",message);
      gtk_widget_set_name(done,"calendar-export-complete"); gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(done),"%s",path); g_signal_connect_swapped(done,"response",G_CALLBACK(gtk_widget_destroy),done); gtk_widget_show(done);
    }
    g_signal_emit_by_name(dialog, "response", GTK_RESPONSE_CLOSE); return;
  }
  gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT, TRUE);
  gtk_label_set_text(GTK_LABEL(e->status), error->message);
}
static void destroyed(GtkWidget *dialog G_GNUC_UNUSED, Export *e) { e->destroyed = TRUE; g_cancellable_cancel(e->cancel); }
static void response(GtkDialog *dialog, gint response_id, Export *e) {
  if (response_id != GTK_RESPONSE_ACCEPT) { gtk_widget_destroy(GTK_WIDGET(dialog)); return; }
  if (e->busy) return;
  if (e->calendars) {
    const gchar *calendar=gtk_combo_box_get_active_id(GTK_COMBO_BOX(e->calendars));
    if (!calendar) { gtk_label_set_text(GTK_LABEL(e->status),_("Choose a calendar to export")); return; }
    g_free(e->calendar); e->calendar=g_strdup(calendar);
  }
  g_clear_object(&e->file); e->file = gtk_file_chooser_get_file(GTK_FILE_CHOOSER(dialog));
  if (!e->file) { gtk_label_set_text(GTK_LABEL(e->status), _("Choose an ICS file")); return; }
  e->busy = TRUE; if(e->calendars) gtk_widget_set_sensitive(e->calendars,FALSE); gtk_dialog_set_response_sensitive(dialog, GTK_RESPONSE_ACCEPT, FALSE); gtk_label_set_text(GTK_LABEL(e->status), e->uid ? _("Exporting saved series…") : _("Exporting calendar…"));
  Work *w = g_new0(Work, 1); w->calendar = g_strdup(e->calendar); w->uid = g_strdup(e->uid); w->file = g_object_ref(e->file); g_weak_ref_init(&w->dialog, dialog);
  g_autoptr(GTask) task = g_task_new(NULL, e->cancel, finished, NULL); g_task_set_task_data(task, w, work_free); g_task_run_in_thread(task, worker);
}
GtkWidget *cwc_export_series_open(GtkWindow *parent, const gchar *calendar, const gchar *uid) {
  GtkWidget *dialog = gtk_file_chooser_dialog_new(_("Export saved series"), parent, GTK_FILE_CHOOSER_ACTION_SAVE, _("Cancel"), GTK_RESPONSE_CANCEL, _("Export"), GTK_RESPONSE_ACCEPT, NULL);
  gtk_widget_set_name(dialog, "series-export-dialog"); gtk_window_set_default_size(GTK_WINDOW(dialog),760,560); gtk_window_set_modal(GTK_WINDOW(dialog), TRUE); gtk_window_set_destroy_with_parent(GTK_WINDOW(dialog), TRUE);
  gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(dialog), TRUE); gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog), "event.ics");
  GtkFileFilter *filter = gtk_file_filter_new(); gtk_file_filter_set_name(filter, _("iCalendar files (*.ics)")); gtk_file_filter_add_pattern(filter, "*.ics"); gtk_file_filter_add_pattern(filter, "*.ICS"); gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);
  Export *e = g_new0(Export, 1); e->calendar = g_strdup(calendar); e->uid = g_strdup(uid); e->cancel = g_cancellable_new();
  GtkWidget *extra = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6), *hint = gtk_label_new(_("Export the complete saved series, including exceptions. Unsaved editor changes remain in the editor."));
  gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(hint),PANGO_WRAP_WORD_CHAR); gtk_label_set_max_width_chars(GTK_LABEL(hint),72); gtk_label_set_width_chars(GTK_LABEL(hint),48); gtk_label_set_xalign(GTK_LABEL(hint), 0); gtk_box_pack_start(GTK_BOX(extra), hint, FALSE, FALSE, 0);
  e->status = gtk_label_new(NULL); gtk_widget_set_name(e->status, "series-export-status"); gtk_label_set_line_wrap(GTK_LABEL(e->status), TRUE); gtk_label_set_xalign(GTK_LABEL(e->status), 0); gtk_box_pack_start(GTK_BOX(extra), e->status, FALSE, FALSE, 0);
  gtk_widget_show_all(extra); gtk_file_chooser_set_extra_widget(GTK_FILE_CHOOSER(dialog), extra);
  g_object_set_data_full(G_OBJECT(dialog), "series-export", e, export_free); g_signal_connect(dialog, "destroy", G_CALLBACK(destroyed), e); g_signal_connect(dialog, "response", G_CALLBACK(response), e); gtk_widget_show(dialog); return dialog;
}

GtkWidget *cwc_export_calendar_open(GtkWindow *parent,CwcSnapshot *snapshot) {
  GtkWidget *dialog=cwc_export_series_open(parent,NULL,NULL); Export *e=g_object_get_data(G_OBJECT(dialog),"series-export");
  gtk_window_set_title(GTK_WINDOW(dialog),_("Export calendar")); gtk_widget_set_name(dialog,"calendar-export-dialog"); gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog),"calendar.ics");
  GtkWidget *extra=gtk_file_chooser_get_extra_widget(GTK_FILE_CHOOSER(dialog)); GList *children=gtk_container_get_children(GTK_CONTAINER(extra));
  if(children) gtk_label_set_text(GTK_LABEL(children->data),_("Export all saved events in the selected calendar, including complete recurring series. Pending changes stay in the application."));
  g_list_free(children);
  e->calendars=gtk_combo_box_text_new(); gtk_widget_set_name(e->calendars,"calendar-export-source"); atk_object_set_name(gtk_widget_get_accessible(e->calendars),_("Calendars"));
  const gchar *preferred=NULL;
  for(guint k=0;snapshot && k<snapshot->calendars->len;k++) { CwcCalendar *calendar=snapshot->calendars->pdata[k]; gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(e->calendars),calendar->uid,calendar->name); if(calendar->default_calendar) preferred=calendar->uid; }
  if(!preferred || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(e->calendars),preferred)) gtk_combo_box_set_active(GTK_COMBO_BOX(e->calendars),0);
  gtk_box_pack_start(GTK_BOX(extra),e->calendars,FALSE,FALSE,0); gtk_box_reorder_child(GTK_BOX(extra),e->calendars,0); gtk_widget_show(e->calendars); gtk_window_resize(GTK_WINDOW(dialog),760,560); return dialog;
}
