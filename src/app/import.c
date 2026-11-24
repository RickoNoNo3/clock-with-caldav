/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/import.h"
#include "calendar/import.h"
#include "backends/import.h"
#include "backends/dav-collections.h"
#include <glib/gi18n-lib.h>
typedef struct {
  GtkWidget *dialog,*file,*calendars,*list,*status,*queue,*access_status;
  GPtrArray *resources;
  GCancellable *cancel;
  gboolean destroyed,busy;
  guint generation;
  GCallback changed; gpointer data;
} Import;
static void free_import(gpointer data) { Import *i=data; g_clear_pointer(&i->resources,g_ptr_array_unref); g_clear_object(&i->cancel); g_free(i); }
static void destroy(GtkWidget *widget G_GNUC_UNUSED,Import *i) { i->destroyed=TRUE; g_cancellable_cancel(i->cancel); }
static void clear(GtkWidget *widget,gpointer data G_GNUC_UNUSED) { gtk_widget_destroy(widget); }
static void state(Import *i,gboolean busy) {
  i->busy=busy; gtk_widget_set_sensitive(i->file,!busy); gtk_widget_set_sensitive(i->calendars,!busy); gtk_widget_set_sensitive(i->list,!busy);
  if(!busy && !gtk_combo_box_get_active_id(GTK_COMBO_BOX(i->calendars))) gtk_label_set_text(GTK_LABEL(i->status),_("Choose a writable target calendar"));
  gtk_dialog_set_response_sensitive(GTK_DIALOG(i->dialog),1001,!busy); gtk_widget_set_sensitive(i->queue,!busy && i->resources && gtk_combo_box_get_active_id(GTK_COMBO_BOX(i->calendars)));
}
static void file_changed(GtkFileChooser *chooser G_GNUC_UNUSED,Import *i) {
  if(i->busy) return;
  i->generation++; g_clear_pointer(&i->resources,g_ptr_array_unref); gtk_container_foreach(GTK_CONTAINER(i->list),clear,NULL); gtk_label_set_text(GTK_LABEL(i->status),_("Preview the file before importing")); state(i,FALSE);
}
static void calendar_changed(GtkComboBox *combo G_GNUC_UNUSED,Import *i) { state(i,i->busy); }
typedef struct {
  GFile *file; GPtrArray *resources; GArray *indices; gchar *calendar; guint generation,queued; gboolean importing; gchar *failure;
} Work;
static void free_work(gpointer data) { Work *w=data; g_clear_object(&w->file); g_clear_pointer(&w->resources,g_ptr_array_unref); g_clear_pointer(&w->indices,g_array_unref); g_free(w->calendar); g_free(w->failure); g_free(w); }
static void worker(GTask *task,gpointer source G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Work *w=data; g_autoptr(GError) error=NULL;
  if(!w->importing) {
    g_autofree gchar *text=NULL; gsize length=0;
    if(g_file_load_contents(w->file,cancel,&text,&length,NULL,&error)) w->resources=cwc_ical_import_parse(text,length,&error);
  } else {
    g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,&error); g_autoptr(ESource) calendar=registry ? e_source_registry_ref_source(registry,w->calendar) : NULL;
    if(registry && (!calendar || !e_source_registry_check_enabled(registry,calendar))) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Enable the target calendar before importing"));
    for(guint k=0;!error && k<w->resources->len;k++) {
      if(g_cancellable_set_error_if_cancelled(cancel,&error)) break;
      g_autoptr(CwcPending) pending=cwc_import_pending(w->calendar,w->resources->pdata[k],&error);
      if(!pending || !cwc_outbox_store(NULL,pending,&error)) break;
      w->queued++;
    }
  }
  /* Each queued series is durable independently; a later failure retains
   * earlier records for the background service and the recovery window. */
  if(error && w->importing) { w->failure=g_strdup(error->message); g_task_return_boolean(task,FALSE); }
  else if(error) g_task_return_error(task,g_steal_pointer(&error));
  else g_task_return_boolean(task,TRUE);
}
static void finished(GObject *dialog,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  Import *i=g_object_get_data(dialog,"ical-import"); Work *w=g_task_get_task_data(G_TASK(result)); g_autoptr(GError) error=NULL;
  gboolean ok=g_task_propagate_boolean(G_TASK(result),&error); if(i->destroyed || i->generation!=w->generation) return;
  state(i,FALSE);
  if(w->importing) {
    g_autofree gchar *count=g_strdup_printf(g_dngettext(GETTEXT_PACKAGE,"%u series queued for import","%u series queued for import",w->queued),w->queued);
    g_autofree gchar *status=g_strconcat(count,w->failure ? "\n" : "",w->failure ?: "",error ? "\n" : "",error ? error->message : "",NULL); gtk_label_set_text(GTK_LABEL(i->status),status);
    for(guint k=0;k<w->queued;k++) {
      GtkListBoxRow *row=gtk_list_box_get_row_at_index(GTK_LIST_BOX(i->list),g_array_index(w->indices,guint,k));
      gtk_list_box_unselect_row(GTK_LIST_BOX(i->list),row); g_object_set_data(G_OBJECT(row),"import-queued",GINT_TO_POINTER(TRUE)); gtk_widget_set_sensitive(GTK_WIDGET(row),FALSE);
    }
    if(w->queued && i->changed) ((void(*)(gpointer))i->changed)(i->data);
    if(i->destroyed) return;
    if(ok) { g_clear_pointer(&i->resources,g_ptr_array_unref); gtk_widget_set_sensitive(i->queue,FALSE); }
    return;
  }
  if(!ok) { gtk_label_set_text(GTK_LABEL(i->status),error->message); return; }
  i->resources=g_ptr_array_ref(w->resources); gtk_container_foreach(GTK_CONTAINER(i->list),clear,NULL);
  for(guint k=0;k<i->resources->len;k++) {
    ICalComponent *resource=i->resources->pdata[k]; g_autoptr(ICalComponent) identity=cwc_ical_resource_identity(resource);
    g_autofree gchar *text=g_strdup_printf("%s\nUID: %s",i_cal_component_get_summary(identity) ?: _("Untitled event"),i_cal_component_get_uid(identity));
    GtkWidget *row=gtk_list_box_row_new(),*label=gtk_label_new(text); gtk_label_set_xalign(GTK_LABEL(label),0); gtk_label_set_line_wrap(GTK_LABEL(label),TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(label),PANGO_WRAP_WORD_CHAR); gtk_container_set_border_width(GTK_CONTAINER(row),8); gtk_container_add(GTK_CONTAINER(row),label);
    g_object_set_data(G_OBJECT(row),"resource-index",GUINT_TO_POINTER(k)); gtk_container_add(GTK_CONTAINER(i->list),row);
  }
  gtk_widget_show_all(i->list); gtk_list_box_select_all(GTK_LIST_BOX(i->list));
  g_autofree gchar *status=g_strdup_printf(g_dngettext(GETTEXT_PACKAGE,"%u series ready to import","%u series ready to import",i->resources->len),i->resources->len); gtk_label_set_text(GTK_LABEL(i->status),status); state(i,FALSE);
}
static void response(GtkDialog *dialog,gint id,Import *i) {
  if(id!=1001 && id!=1002) { gtk_widget_destroy(GTK_WIDGET(dialog)); return; }
  if(i->busy) return;
  Work *w=g_new0(Work,1); w->generation=i->generation; w->importing=id==1002;
  if(!w->importing) { g_clear_pointer(&i->resources,g_ptr_array_unref); gtk_container_foreach(GTK_CONTAINER(i->list),clear,NULL); w->file=gtk_file_chooser_get_file(GTK_FILE_CHOOSER(i->file)); if(!w->file) { free_work(w); gtk_label_set_text(GTK_LABEL(i->status),_("Choose an ICS file")); return; } }
  else {
    const gchar *calendar=gtk_combo_box_get_active_id(GTK_COMBO_BOX(i->calendars));
    if(!calendar || !i->resources) { free_work(w); return; }
    w->calendar=g_strdup(calendar); w->resources=g_ptr_array_new_with_free_func(g_object_unref); w->indices=g_array_new(FALSE,FALSE,sizeof(guint));
    GList *rows=gtk_list_box_get_selected_rows(GTK_LIST_BOX(i->list));
    for(GList *it=rows;it;it=it->next) { if(g_object_get_data(G_OBJECT(it->data),"import-queued")) continue; guint index=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(it->data),"resource-index")); g_array_append_val(w->indices,index); g_ptr_array_add(w->resources,cwc_component_clone(i->resources->pdata[index])); }
    g_list_free(rows);
    if(!w->resources->len) { free_work(w); gtk_label_set_text(GTK_LABEL(i->status),_("Select at least one series to import")); return; }
  }
  state(i,TRUE); gtk_label_set_text(GTK_LABEL(i->status),w->importing ? _("Saving import operations…") : _("Reading iCalendar file…"));
  g_autoptr(GTask) task=g_task_new(dialog,i->cancel,finished,NULL); g_task_set_task_data(task,w,free_work); g_task_run_in_thread(task,worker);
}
typedef struct { GPtrArray *ids,*denied; gboolean unavailable; } Access;
static void access_free(gpointer data) { Access *a=data; g_ptr_array_unref(a->ids); g_ptr_array_unref(a->denied); g_free(a); }
static void access_worker(GTask *task,gpointer source G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Access *a=data; g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,&error);
  if(!registry) { g_task_return_error(task,g_steal_pointer(&error)); return; }
  for(guint k=0;k<a->ids->len;k++) {
    if(g_cancellable_set_error_if_cancelled(cancel,&error)) { g_task_return_error(task,g_steal_pointer(&error)); return; }
    g_autoptr(ESource) calendar=e_source_registry_ref_source(registry,a->ids->pdata[k]);
    if(!calendar || !e_source_registry_check_enabled(registry,calendar)) { g_ptr_array_add(a->denied,g_strdup(a->ids->pdata[k])); continue; }
    CwcDavAccess access={0}; g_autoptr(GError) local=NULL;
    if(!cwc_dav_collection_access(registry,calendar,&access,cancel,&local)) a->unavailable=TRUE;
    else if(access.known && !access.bind) g_ptr_array_add(a->denied,g_strdup(a->ids->pdata[k]));
    else if(!access.known && e_source_has_extension(calendar,E_SOURCE_EXTENSION_WEBDAV_BACKEND)) a->unavailable=TRUE;
  }
  g_task_return_boolean(task,TRUE);
}
static void access_finished(GObject *dialog,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  Import *i=g_object_get_data(dialog,"ical-import"); Access *a=g_task_get_task_data(G_TASK(result)); g_autoptr(GError) error=NULL;
  gboolean ok=g_task_propagate_boolean(G_TASK(result),&error); if(i->destroyed) return;
  GtkTreeModel *model=gtk_combo_box_get_model(GTK_COMBO_BOX(i->calendars)); GtkTreeIter row;
  for(guint k=0;k<a->denied->len;k++) {
    gboolean valid=gtk_tree_model_get_iter_first(model,&row);
    while(valid) { gchar *id=NULL; gtk_tree_model_get(model,&row,1,&id,-1); gboolean same=!g_strcmp0(id,a->denied->pdata[k]); g_free(id); if(same) { gtk_list_store_remove(GTK_LIST_STORE(model),&row); break; } valid=gtk_tree_model_iter_next(model,&row); }
  }
  if(!gtk_combo_box_get_active_id(GTK_COMBO_BOX(i->calendars))) gtk_combo_box_set_active(GTK_COMBO_BOX(i->calendars),0);
  gtk_label_set_text(GTK_LABEL(i->access_status),!ok || a->unavailable ? _("Calendar access will be verified when synchronizing") : ""); state(i,i->busy);
}
GtkWidget *cwc_import_open(GtkWindow *parent,CwcSnapshot *snapshot,GCallback changed,gpointer data) {
  Import *i=g_new0(Import,1); i->cancel=g_cancellable_new(); i->changed=changed; i->data=data;
  i->dialog=gtk_dialog_new_with_buttons(_("Import iCalendar file"),parent,GTK_DIALOG_DESTROY_WITH_PARENT,_("Close"),GTK_RESPONSE_CLOSE,_("Preview"),1001,_("Import selected series"),1002,NULL);
  gtk_widget_set_name(i->dialog,"ical-import"); gtk_window_set_default_size(GTK_WINDOW(i->dialog),760,560); i->queue=gtk_dialog_get_widget_for_response(GTK_DIALOG(i->dialog),1002); gtk_widget_set_name(i->queue,"ical-import-queue");
  GtkWidget *content=gtk_dialog_get_content_area(GTK_DIALOG(i->dialog)); gtk_container_set_border_width(GTK_CONTAINER(content),12);
  GtkWidget *hint=gtk_label_new(_("Import complete series with their original UIDs. Existing different data requires review in Pending changes. Choose the series and target calendar before importing.")); gtk_label_set_line_wrap(GTK_LABEL(hint),TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(hint),PANGO_WRAP_WORD_CHAR); gtk_label_set_xalign(GTK_LABEL(hint),0); gtk_box_pack_start(GTK_BOX(content),hint,FALSE,FALSE,6);
  i->file=gtk_file_chooser_button_new(_("Choose an ICS file"),GTK_FILE_CHOOSER_ACTION_OPEN); gtk_widget_set_name(i->file,"ical-import-file"); GtkFileFilter *filter=gtk_file_filter_new(); gtk_file_filter_set_name(filter,_("iCalendar files (*.ics)")); gtk_file_filter_add_pattern(filter,"*.ics"); gtk_file_filter_add_pattern(filter,"*.ICS"); gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(i->file),filter); gtk_box_pack_start(GTK_BOX(content),i->file,FALSE,FALSE,6);
  i->calendars=gtk_combo_box_text_new(); gtk_widget_set_name(i->calendars,"ical-import-calendar"); atk_object_set_name(gtk_widget_get_accessible(i->calendars),_("Target calendar"));
  const gchar *preferred=NULL;
  for(guint k=0;snapshot && k<snapshot->calendars->len;k++) { CwcCalendar *cal=snapshot->calendars->pdata[k]; if(!cal->writable) continue; gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(i->calendars),cal->uid,cal->name); if(cal->default_calendar) preferred=cal->uid; }
  if(!preferred || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(i->calendars),preferred)) gtk_combo_box_set_active(GTK_COMBO_BOX(i->calendars),0);
  GtkWidget *calendar_label=gtk_label_new(_("Target calendar")); gtk_label_set_xalign(GTK_LABEL(calendar_label),0); gtk_label_set_mnemonic_widget(GTK_LABEL(calendar_label),i->calendars); gtk_box_pack_start(GTK_BOX(content),calendar_label,FALSE,FALSE,0);
  gtk_box_pack_start(GTK_BOX(content),i->calendars,FALSE,FALSE,6);
  i->access_status=gtk_label_new(_("Checking calendar permissions…")); gtk_widget_set_name(i->access_status,"ical-import-access"); gtk_label_set_xalign(GTK_LABEL(i->access_status),0); gtk_label_set_line_wrap(GTK_LABEL(i->access_status),TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(i->access_status),PANGO_WRAP_WORD_CHAR); gtk_box_pack_start(GTK_BOX(content),i->access_status,FALSE,FALSE,0);
  i->list=gtk_list_box_new(); gtk_widget_set_name(i->list,"ical-import-series"); gtk_list_box_set_selection_mode(GTK_LIST_BOX(i->list),GTK_SELECTION_MULTIPLE);
  GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL); gtk_container_add(GTK_CONTAINER(scroll),i->list); gtk_box_pack_start(GTK_BOX(content),scroll,TRUE,TRUE,6);
  i->status=gtk_label_new(_("Preview the file before importing")); gtk_widget_set_name(i->status,"ical-import-status"); gtk_label_set_xalign(GTK_LABEL(i->status),0); gtk_label_set_line_wrap(GTK_LABEL(i->status),TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(i->status),PANGO_WRAP_WORD_CHAR); gtk_box_pack_start(GTK_BOX(content),i->status,FALSE,FALSE,6);
  g_object_set_data_full(G_OBJECT(i->dialog),"ical-import",i,free_import); g_signal_connect(i->file,"file-set",G_CALLBACK(file_changed),i); g_signal_connect(i->calendars,"changed",G_CALLBACK(calendar_changed),i); g_signal_connect(i->dialog,"response",G_CALLBACK(response),i); g_signal_connect(i->dialog,"destroy",G_CALLBACK(destroy),i); state(i,FALSE); gtk_widget_show_all(i->dialog);
  Access *access=g_new0(Access,1); access->ids=g_ptr_array_new_with_free_func(g_free); access->denied=g_ptr_array_new_with_free_func(g_free);
  GtkTreeModel *model=gtk_combo_box_get_model(GTK_COMBO_BOX(i->calendars)); GtkTreeIter row; gboolean valid=gtk_tree_model_get_iter_first(model,&row);
  while(valid) { gchar *id=NULL; gtk_tree_model_get(model,&row,1,&id,-1); if(id) g_ptr_array_add(access->ids,id); valid=gtk_tree_model_iter_next(model,&row); }
  g_autoptr(GTask) task=g_task_new(i->dialog,i->cancel,access_finished,NULL); g_task_set_task_data(task,access,access_free); g_task_run_in_thread(task,access_worker); return i->dialog;
}
