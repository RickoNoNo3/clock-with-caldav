/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/import.h"
#include "calendar/import.h"
#include "backends/import.h"
#include "backends/replay.h"
#include <glib/gi18n-lib.h>
typedef struct {
  GtkWidget *dialog,*status,*retry,*copy;
  GtkTextBuffer *buffer;
  GCancellable *cancel; CwcOutboxLease *lease;
  gchar *id; guint64 generation; gboolean destroyed,busy;
  GCallback changed; gpointer data;
} Review;
static void free_review(gpointer data) { Review *r=data; g_clear_object(&r->cancel); g_clear_pointer(&r->lease,cwc_outbox_lease_unref); g_free(r->id); g_free(r); }
static void destroy(GtkWidget *widget G_GNUC_UNUSED, Review *r) { r->destroyed=TRUE; g_cancellable_cancel(r->cancel); g_clear_pointer(&r->lease,cwc_outbox_lease_unref); }
static void sensitive(Review *r,gboolean busy) { r->busy=busy; gtk_widget_set_sensitive(r->retry,!busy && r->lease); gtk_widget_set_sensitive(r->copy,!busy && r->lease); gtk_text_view_set_editable(GTK_TEXT_VIEW(g_object_get_data(G_OBJECT(r->dialog),"import-text")),!busy); }
typedef struct { gchar *id,*text; guint64 generation; gboolean copy,stored; CwcPending *pending; CwcOutboxLease *lease; } Work;
static void free_work(gpointer data) { Work *w=data; g_free(w->id); g_free(w->text); cwc_pending_free(w->pending); g_clear_pointer(&w->lease,cwc_outbox_lease_unref); g_free(w); }
static void worker(GTask *task,gpointer source G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Work *w=data; g_autoptr(GError) error=NULL;
  g_autoptr(GPtrArray) resources=NULL; g_autoptr(ICalComponent) identity=NULL;
  g_autoptr(ESourceRegistry) registry=NULL; g_autoptr(ESource) calendar=NULL; g_autoptr(ECalClient) client=NULL; w->pending=cwc_outbox_read(NULL,w->id,&error);
  if(!w->pending) goto done;
  if(w->pending->generation!=w->generation) { g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_BUSY,_("Pending operation changed; reload it before editing")); goto done; }
  resources=cwc_ical_import_parse(w->text,strlen(w->text),&error); if(!resources) goto done;
  if(resources->len!=1) { g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Review one imported UID series at a time")); goto done; }
  ICalComponent *resource=resources->pdata[0]; identity=cwc_ical_resource_identity(resource);
  if(g_strcmp0(i_cal_component_get_uid(identity),i_cal_component_get_uid(w->pending->draft))) { g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("Use Create copy to assign a new UID")); goto done; }
  if(w->copy) { w->pending->copy=TRUE; g_autofree gchar *uid=g_uuid_string_random(); cwc_ical_resource_set_uid(resource,uid); }
  if(!cwc_import_set_resource(w->pending,resource,&error)) goto done;
  w->pending->blocked=FALSE; w->pending->retry_at=0; w->pending->attempts=0;
  if(!cwc_outbox_store(NULL,w->pending,&error)) goto done;
  w->stored=TRUE;
  registry=cwc_registry_open(cancel,&error); if(!registry) goto failure;
  calendar=e_source_registry_ref_source(registry,w->pending->calendar_uid);
  if(!calendar) { g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Calendar is unavailable")); goto failure; }
  if(!e_source_registry_check_enabled(registry,calendar)) { g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("Enable the calendar account before saving changes")); goto failure; }
  client=cwc_calendar_connect(calendar,cancel,&error);
  if(client && cwc_pending_apply(client,w->pending,cancel,&error)) { if(cwc_outbox_remove(NULL,w->pending->id,w->pending->generation,&error)) { g_task_return_boolean(task,TRUE); return; } }
failure:
  if(error) {
    cwc_pending_set_failure(w->pending,error); g_autoptr(GError) stored_error=NULL;
    if(!cwc_outbox_store(NULL,w->pending,&stored_error)) { g_prefix_error(&stored_error,"%s\n",error->message); g_clear_error(&error); error=g_steal_pointer(&stored_error); }
  }
done:
  if(error) g_task_return_error(task,g_steal_pointer(&error)); else g_task_return_new_error(task,G_IO_ERROR,G_IO_ERROR_FAILED,"%s",_("The import could not be completed"));
}
static void finished(GObject *dialog,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  Review *r=g_object_get_data(dialog,"import-review"); Work *w=g_task_get_task_data(G_TASK(result)); g_autoptr(GError) error=NULL;
  gboolean done=g_task_propagate_boolean(G_TASK(result),&error); if(r->destroyed) return;
  sensitive(r,FALSE);
  if(w->stored) {
    r->generation=w->pending->generation; g_autofree gchar *text=cwc_component_serialize(w->pending->resource); gtk_text_buffer_set_text(r->buffer,text,-1);
    if(r->changed) ((void(*)(gpointer))r->changed)(r->data);
  }
  if(r->destroyed) return;
  if(done) { gtk_widget_destroy(GTK_WIDGET(dialog)); return; }
  gtk_label_set_text(GTK_LABEL(r->status),error->message);
}
static void response(GtkDialog *dialog,gint id,Review *r) {
  if(id!=1001 && id!=1002) { gtk_widget_destroy(GTK_WIDGET(dialog)); return; }
  if(r->busy || !r->lease) return;
  GtkTextIter start,end; gtk_text_buffer_get_bounds(r->buffer,&start,&end);
  Work *w=g_new0(Work,1); w->id=g_strdup(r->id); w->generation=r->generation; w->copy=id==1002; w->text=gtk_text_buffer_get_text(r->buffer,&start,&end,FALSE); w->lease=cwc_outbox_lease_ref(r->lease);
  sensitive(r,TRUE); gtk_label_set_text(GTK_LABEL(r->status),_("Saving imported series…"));
  g_autoptr(GTask) task=g_task_new(dialog,r->cancel,finished,NULL); g_task_set_task_data(task,w,free_work); g_task_run_in_thread(task,worker);
}
static void draft_changed(GtkTextBuffer *buffer G_GNUC_UNUSED,GObject *dialog) {
  Review *r=g_object_get_data(dialog,"import-review"); if(!r->destroyed && !r->busy && r->lease) gtk_label_set_text(GTK_LABEL(r->status),"");
}
GtkWidget *cwc_import_review_open(GtkWindow *parent,CwcSnapshot *snapshot,const CwcPending *pending,GCallback changed,gpointer data) {
  Review *r=g_new0(Review,1); r->id=g_strdup(pending->id); r->generation=pending->generation; r->cancel=g_cancellable_new(); r->changed=changed; r->data=data;
  r->dialog=gtk_dialog_new_with_buttons(pending->copy ? _("Review copied series") : _("Review imported series"),parent,GTK_DIALOG_DESTROY_WITH_PARENT,_("Close"),GTK_RESPONSE_CLOSE,_("Retry import"),1001,_("Create copy"),1002,NULL);
  gtk_widget_set_name(r->dialog,"import-review"); gtk_window_set_default_size(GTK_WINDOW(r->dialog),760,600);
  r->retry=gtk_dialog_get_widget_for_response(GTK_DIALOG(r->dialog),1001); gtk_widget_set_name(r->retry,"import-review-retry"); r->copy=gtk_dialog_get_widget_for_response(GTK_DIALOG(r->dialog),1002); gtk_widget_set_name(r->copy,"import-review-copy");
  GtkWidget *content=gtk_dialog_get_content_area(GTK_DIALOG(r->dialog)); gtk_container_set_border_width(GTK_CONTAINER(content),12);
  CwcCalendar *calendar=snapshot ? cwc_snapshot_calendar(snapshot,pending->calendar_uid) : NULL;
  g_autofree gchar *target=g_strdup_printf("%s: %s",_("Target calendar"),calendar ? calendar->name : pending->calendar_uid);
  GtkWidget *name=gtk_label_new(target); gtk_label_set_xalign(GTK_LABEL(name),0); gtk_label_set_line_wrap(GTK_LABEL(name),TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(name),PANGO_WRAP_WORD_CHAR); gtk_box_pack_start(GTK_BOX(content),name,FALSE,FALSE,6);
  GtkWidget *hint=gtk_label_new(_("Review the complete imported series. Create copy assigns one new UID to the series and all its exceptions. Closing keeps the pending operation.")); gtk_label_set_line_wrap(GTK_LABEL(hint),TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(hint),PANGO_WRAP_WORD_CHAR); gtk_label_set_xalign(GTK_LABEL(hint),0); gtk_box_pack_start(GTK_BOX(content),hint,FALSE,FALSE,0);
  GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL),*view=gtk_text_view_new(); atk_object_set_name(gtk_widget_get_accessible(view),_("iCalendar")); gtk_widget_set_name(view,"import-review-text"); gtk_text_view_set_monospace(GTK_TEXT_VIEW(view),TRUE); r->buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
  g_autofree gchar *text=cwc_component_serialize(pending->resource); gtk_text_buffer_set_text(r->buffer,text,-1); gtk_container_add(GTK_CONTAINER(scroll),view); gtk_box_pack_start(GTK_BOX(content),scroll,TRUE,TRUE,8);
  r->status=gtk_label_new(pending->last_error ?: ""); gtk_widget_set_name(r->status,"import-review-status"); gtk_label_set_line_wrap(GTK_LABEL(r->status),TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(r->status),PANGO_WRAP_WORD_CHAR); gtk_label_set_xalign(GTK_LABEL(r->status),0); gtk_box_pack_start(GTK_BOX(content),r->status,FALSE,FALSE,0);
  g_autoptr(GError) error=NULL; r->lease=cwc_outbox_claim(NULL,r->id,&error);
  if(r->lease) { g_autoptr(CwcPending) current=cwc_outbox_read(NULL,r->id,&error); if(current && current->generation!=pending->generation) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_BUSY,_("Pending operation changed; reload it before editing")); if(error) g_clear_pointer(&r->lease,cwc_outbox_lease_unref); }
  if(error) gtk_label_set_text(GTK_LABEL(r->status),error->message);
  g_object_set_data_full(G_OBJECT(r->dialog),"import-review",r,free_review); g_object_set_data(G_OBJECT(r->dialog),"import-text",view); sensitive(r,FALSE); g_signal_connect_object(r->buffer,"changed",G_CALLBACK(draft_changed),r->dialog,0);
  g_signal_connect(r->dialog,"response",G_CALLBACK(response),r); g_signal_connect(r->dialog,"destroy",G_CALLBACK(destroy),r); gtk_widget_show_all(r->dialog); return r->dialog;
}
