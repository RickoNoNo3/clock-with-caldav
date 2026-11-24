/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/transfer.h"
#include "backends/transfer.h"
#include "backends/replay.h"
#include <glib/gi18n-lib.h>
typedef struct {
  GtkWidget *dialog,*targets,*status,*action,*discard;
  gchar *origin,*uid,*id; guint64 generation; gboolean move,review,busy,destroyed;
  GCancellable *cancel; CwcOutboxLease *lease; GCallback changed; gpointer data;
} Transfer;
static void free_transfer(gpointer data) { Transfer *t=data; g_free(t->origin); g_free(t->uid); g_free(t->id); g_clear_object(&t->cancel); g_clear_pointer(&t->lease,cwc_outbox_lease_unref); g_free(t); }
static void destroy(GtkWidget *widget G_GNUC_UNUSED,Transfer *t) { t->destroyed=TRUE; g_cancellable_cancel(t->cancel); g_clear_pointer(&t->lease,cwc_outbox_lease_unref); }
typedef struct { gchar *origin,*target,*uid,*id; guint64 generation; gboolean move,review,discard,stored; CwcPending *pending; CwcOutboxLease *lease; } Work;
static void free_work(gpointer data) { Work *w=data; g_free(w->origin); g_free(w->target); g_free(w->uid); g_free(w->id); cwc_pending_free(w->pending); g_clear_pointer(&w->lease,cwc_outbox_lease_unref); g_free(w); }
static void worker(GTask *task,gpointer source G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Work *w=data; g_autoptr(GError) error=NULL;
  if(w->review) {
    w->pending=cwc_outbox_read(NULL,w->id,&error); if(!w->pending) goto done;
    if(w->generation!=w->pending->generation || !w->pending->move_calendar) { g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_BUSY,_("Pending operation changed; reload it before editing")); goto done; }
    if(w->discard) { if(cwc_outbox_remove(NULL,w->id,w->generation,&error)) { w->stored=TRUE; g_task_return_boolean(task,TRUE); return; } goto done; }
    w->pending->blocked=FALSE; w->pending->retry_at=0; w->pending->attempts=0; g_clear_pointer(&w->pending->last_error,g_free);
  } else {
    g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,&error); if(!registry) goto done;
    g_autoptr(ESource) source=e_source_registry_ref_source(registry,w->origin),target=e_source_registry_ref_source(registry,w->target);
    if(!source || !target || !e_source_registry_check_enabled(registry,source) || !e_source_registry_check_enabled(registry,target)) { g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Calendar is unavailable")); goto done; }
    g_autoptr(ECalClient) client=cwc_calendar_connect(source,cancel,&error); if(!client) goto done;
    w->pending=cwc_transfer_prepare(client,w->target,w->uid,w->move,cancel,&error); if(!w->pending) goto done;
  }
  /* Queue first; the shared synchronization service owns network replay. */
  if(cwc_outbox_store(NULL,w->pending,&error)) { w->stored=TRUE; g_task_return_boolean(task,TRUE); return; }
done:
  g_task_return_error(task,g_steal_pointer(&error));
}
static void finished(GObject *dialog,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  Transfer *t=g_object_get_data(dialog,"transfer"); Work *w=g_task_get_task_data(G_TASK(result)); g_autoptr(GError) error=NULL;
  gboolean ok=g_task_propagate_boolean(G_TASK(result),&error); if(t->destroyed) return; t->busy=FALSE;
  gtk_widget_set_sensitive(t->action,!t->review || t->lease); if(t->discard) gtk_widget_set_sensitive(t->discard,t->lease!=NULL); if(t->targets) gtk_widget_set_sensitive(t->targets,TRUE);
  if(ok) { if(w->stored && t->changed) ((void(*)(gpointer))t->changed)(t->data); if(!t->destroyed) gtk_widget_destroy(GTK_WIDGET(dialog)); }
  else gtk_label_set_text(GTK_LABEL(t->status),error->message);
}
static void response(GtkDialog *dialog,gint id,Transfer *t) {
  if(id!=GTK_RESPONSE_ACCEPT && id!=1001) { gtk_widget_destroy(GTK_WIDGET(dialog)); return; }
  if(t->busy || (t->review && !t->lease)) return;
  const gchar *target=t->targets ? gtk_combo_box_get_active_id(GTK_COMBO_BOX(t->targets)) : NULL;
  if(!t->review && !target) { gtk_label_set_text(GTK_LABEL(t->status),_("Select a writable calendar")); return; }
  Work *w=g_new0(Work,1); w->origin=g_strdup(t->origin); w->uid=g_strdup(t->uid); w->target=g_strdup(target); w->id=g_strdup(t->id); w->generation=t->generation; w->move=t->move; w->review=t->review; w->discard=id==1001; w->lease=t->lease ? cwc_outbox_lease_ref(t->lease) : NULL;
  t->busy=TRUE; gtk_widget_set_sensitive(t->action,FALSE); if(t->discard) gtk_widget_set_sensitive(t->discard,FALSE); if(t->targets) gtk_widget_set_sensitive(t->targets,FALSE); gtk_label_set_text(GTK_LABEL(t->status),_("Saving pending operation…"));
  g_autoptr(GTask) task=g_task_new(dialog,t->cancel,finished,NULL); g_task_set_task_data(task,w,free_work); g_task_run_in_thread(task,worker);
}
static GtkWidget *label(GtkWidget *box,const gchar *text) { GtkWidget *widget=gtk_label_new(text); gtk_label_set_xalign(GTK_LABEL(widget),0); gtk_label_set_line_wrap(GTK_LABEL(widget),TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(widget),PANGO_WRAP_WORD_CHAR); gtk_label_set_max_width_chars(GTK_LABEL(widget),72); gtk_box_pack_start(GTK_BOX(box),widget,FALSE,FALSE,6); return widget; }
static Transfer *create(GtkWindow *parent,const gchar *title,const gchar *action,GCallback changed,gpointer data) {
  Transfer *t=g_new0(Transfer,1); t->changed=changed; t->data=data; t->cancel=g_cancellable_new();
  t->dialog=gtk_dialog_new_with_buttons(title,parent,GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,_("Close"),GTK_RESPONSE_CLOSE,action,GTK_RESPONSE_ACCEPT,NULL); gtk_widget_set_name(t->dialog,"calendar-transfer"); gtk_window_set_default_size(GTK_WINDOW(t->dialog),560,240);
  t->action=gtk_dialog_get_widget_for_response(GTK_DIALOG(t->dialog),GTK_RESPONSE_ACCEPT); gtk_widget_set_name(t->action,"transfer-confirm");
  gtk_container_set_border_width(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(t->dialog))),12);
  g_object_set_data_full(G_OBJECT(t->dialog),"transfer",t,free_transfer); g_signal_connect(t->dialog,"response",G_CALLBACK(response),t); g_signal_connect(t->dialog,"destroy",G_CALLBACK(destroy),t); return t;
}
GtkWidget *cwc_transfer_open(GtkWindow *parent,CwcSnapshot *snapshot,const gchar *origin,const gchar *uid,gboolean move,GCallback changed,gpointer data) {
  Transfer *t=create(parent,move?_("Move saved series"):_("Copy saved series"),move?_("Queue move"):_("Queue copy"),changed,data); t->origin=g_strdup(origin); t->uid=g_strdup(uid); t->move=move;
  GtkWidget *box=gtk_dialog_get_content_area(GTK_DIALOG(t->dialog));
  label(box,move?_("Move the complete saved series, including exceptions, to another calendar. The source is deleted after the destination is confirmed. Unsaved editor changes stay in the editor."):_("Copy the complete saved series, including exceptions, using a new UID. Unsaved editor changes stay in the editor."));
  label(box,_("Target calendar")); t->targets=gtk_combo_box_text_new(); gtk_widget_set_name(t->targets,"transfer-target"); atk_object_set_name(gtk_widget_get_accessible(t->targets),_("Target calendar"));
  for(guint k=0;snapshot && k<snapshot->calendars->len;k++) { CwcCalendar *cal=snapshot->calendars->pdata[k]; if(!cal->writable || (move && !g_strcmp0(cal->uid,origin))) continue; gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(t->targets),cal->uid,cal->name); }
  gtk_combo_box_set_active(GTK_COMBO_BOX(t->targets),0); gtk_box_pack_start(GTK_BOX(box),t->targets,FALSE,FALSE,0); t->status=label(box,""); gtk_widget_set_name(t->status,"transfer-status"); gtk_widget_show_all(t->dialog); return t->dialog;
}
GtkWidget *cwc_transfer_review_open(GtkWindow *parent,CwcSnapshot *snapshot,const CwcPending *pending,GCallback changed,gpointer data) {
  Transfer *t=create(parent,_("Review calendar move"),_("Retry move"),changed,data); t->review=TRUE; t->id=g_strdup(pending->id); t->generation=pending->generation;
  GtkWidget *box=gtk_dialog_get_content_area(GTK_DIALOG(t->dialog)); gtk_widget_set_name(t->dialog,"calendar-transfer-review");
  CwcCalendar *from=snapshot ? cwc_snapshot_calendar(snapshot,pending->move_calendar) : NULL,*to=snapshot ? cwc_snapshot_calendar(snapshot,pending->calendar_uid) : NULL;
  g_autofree gchar *names=g_strdup_printf("%s → %s",from?from->name:pending->move_calendar,to?to->name:pending->calendar_uid); label(box,names);
  label(box,pending->move_stage?_("The destination was confirmed. The source is deleted only when its saved version still matches."):_("The source stays in place until the complete destination is confirmed."));
  label(box,_("Keep calendars ends this pending move and preserves the current data in both calendars. Closing keeps the operation for review."));
  t->discard=gtk_dialog_add_button(GTK_DIALOG(t->dialog),_("Keep calendars"),1001); gtk_widget_set_name(t->discard,"transfer-keep");
  GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL),*text=gtk_text_view_new(); gtk_widget_set_name(text,"transfer-resource"); gtk_text_view_set_editable(GTK_TEXT_VIEW(text),FALSE); gtk_text_view_set_monospace(GTK_TEXT_VIEW(text),TRUE);
  g_autofree gchar *resource=cwc_component_serialize(pending->resource); gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(text)),resource,-1); gtk_container_add(GTK_CONTAINER(scroll),text); gtk_widget_set_size_request(scroll,-1,200); gtk_box_pack_start(GTK_BOX(box),scroll,TRUE,TRUE,6);
  t->status=label(box,pending->last_error?:""); gtk_widget_set_name(t->status,"transfer-status");
  g_autoptr(GError) error=NULL; t->lease=cwc_outbox_claim(NULL,t->id,&error);
  if(t->lease) { g_autoptr(CwcPending) current=cwc_outbox_read(NULL,t->id,&error); if(current && current->generation!=t->generation) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_BUSY,_("Pending operation changed; reload it before editing")); if(error) g_clear_pointer(&t->lease,cwc_outbox_lease_unref); }
  if(error) gtk_label_set_text(GTK_LABEL(t->status),error->message);
  gtk_widget_set_sensitive(t->action,t->lease!=NULL); gtk_widget_set_sensitive(t->discard,t->lease!=NULL); gtk_widget_show_all(t->dialog); return t->dialog;
}
