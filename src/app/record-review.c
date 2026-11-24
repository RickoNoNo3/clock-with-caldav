/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/record-review.h"
#include "backends/records-pending.h"
#include "backends/replay.h"
#include <glib/gi18n-lib.h>
typedef struct { gint refs; CwcPending *pending; CwcRecord *latest; ECalClient *client; CwcOutboxLease *lease; gchar *binding,*connection,*message; gboolean completed,changed; } Review;
typedef struct { GtkWidget *dialog,*original,*draft,*current,*status,*connection,*original_summary,*draft_summary,*current_summary; GCancellable *cancel; gchar *id; guint64 generation; Review *review; gboolean busy,destroyed; } Window;
typedef struct { gchar *id; guint64 generation; gboolean retry; Review *previous; } Work;
static Review *ref(Review *r) {if(r) g_atomic_int_inc(&r->refs);return r;}
static void release(gpointer data) {Review *r=data;if(!r || !g_atomic_int_dec_and_test(&r->refs)) return;cwc_pending_free(r->pending);cwc_record_free(r->latest);g_clear_object(&r->client);g_clear_pointer(&r->lease,cwc_outbox_lease_unref);g_free(r->binding);g_free(r->connection);g_free(r->message);g_free(r);}
static CwcRecord *copy(CwcRecord *old) {if(!old) return NULL;CwcRecord *r=g_new0(CwcRecord,1);r->calendar=cwc_component_clone(old->calendar);r->uid=g_strdup(old->uid);r->href=g_strdup(old->href);r->version=g_strdup(old->version);return r;}
static void free_work(gpointer data) {Work *w=data;g_free(w->id);release(w->previous);g_free(w);}
static void free_window(gpointer data) {Window *w=data;g_clear_object(&w->cancel);g_free(w->id);release(w->review);g_free(w);}
static void run(GTask *task,gpointer unused G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Work *w=data;g_autoptr(GError) error=NULL;Review *r=g_new0(Review,1);r->refs=1;
  r->lease=w->previous && w->previous->lease ? cwc_outbox_lease_ref(w->previous->lease):cwc_outbox_claim(NULL,w->id,&error);if(!r->lease) goto done;
  r->pending=cwc_outbox_read(NULL,w->id,&error);if(!r->pending) goto done;
  if((w->generation && r->pending->generation!=w->generation) || !r->pending->record_kind) {g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_BUSY,_("Pending operation changed; reload it before editing"));goto done;}
  if(w->retry) {
    Review *shown=w->previous;r->client=g_object_ref(shown->client);r->latest=copy(shown->latest);
    if(r->pending->remove && !shown->latest) {
      if(cwc_records_pending_confirm(r->client,r->pending,cancel,&error) && cwc_outbox_remove(NULL,r->pending->id,r->pending->generation,&error)) r->completed=r->changed=TRUE;
      goto done;
    }
    CwcPending *next=cwc_records_pending_new(r->client,r->pending->record_kind,r->pending->remove ? NULL:r->pending->resource,shown->latest,&error);if(!next) goto done;
    if(g_strcmp0(next->record_binding,shown->binding)) {cwc_pending_free(next);g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG,_("The task or journal connection changed. Review its pending operation."));goto done;}
    g_free(next->id);next->id=g_strdup(r->pending->id);next->generation=r->pending->generation;
    if(!cwc_outbox_store(NULL,next,&error)) {cwc_pending_free(next);goto done;}
    r->changed=TRUE;cwc_pending_free(r->pending);r->pending=next;
    if(cwc_records_pending_apply(r->client,next,cancel,&error)) {
      if(cwc_outbox_remove(NULL,next->id,next->generation,&error)) r->completed=TRUE;
    } else {cwc_pending_set_failure(next,error);g_autoptr(GError) stored=NULL;if(!cwc_outbox_store(NULL,next,&stored)) {g_clear_error(&error);error=g_steal_pointer(&stored);}}
  } else {
    g_autoptr(ESourceRegistry) registry=NULL;g_autoptr(ESource) source=NULL;g_autoptr(GPtrArray) rows=NULL;g_autoptr(CwcPending) current=NULL;
    registry=cwc_registry_open(cancel,&error);if(!registry) goto done;
    source=e_source_registry_ref_source(registry,r->pending->calendar_uid);
    if(!source || !e_source_registry_check_enabled(registry,source)) {g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("This list was removed, hidden or disabled. Choose another list."));goto done;}
    r->client=cwc_records_connect(source,r->pending->record_kind,cancel,&error);if(!r->client) goto done;
    rows=cwc_records_load(r->client,r->pending->record_kind,cancel,&error);if(!rows) goto done;
    for(guint i=0;i<rows->len;i++) {CwcRecord *item=rows->pdata[i];if(!g_strcmp0(item->uid,i_cal_component_get_uid(r->pending->draft))) r->latest=copy(item);}
    current=cwc_records_pending_new(r->client,r->pending->record_kind,r->pending->resource,NULL,&error);if(!current) goto done;
    r->binding=g_strdup(current->record_binding);r->connection=g_strdup(current->record_connection);
  }
done:
  if(error) r->message=g_strdup(error->message);else if(r->completed) r->message=g_strdup(_("Changes synchronized"));
  g_task_return_pointer(task,r,release);
}
static void text(GtkWidget *view,ICalComponent *calendar) {g_autofree gchar *wire=calendar ? cwc_component_serialize(calendar):g_strdup("");gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)),wire,-1);}
static void overview(GtkWidget *label,ICalComponent *calendar,ICalComponentKind kind) {
  g_autoptr(ICalComponent) primary=calendar ? cwc_record_primary(calendar,kind):NULL;
  g_autofree gchar *value=primary ? g_strdup_printf("%s\n%s",i_cal_component_get_summary(primary) ?: _("Untitled entry"),i_cal_component_get_description(primary) ?: ""):g_strdup("");
  gtk_label_set_text(GTK_LABEL(label),value);
}
static void start(Window *,gboolean);
static void loaded(GObject *dialog,GAsyncResult *result,gpointer unused G_GNUC_UNUSED) {
  Window *w=g_object_get_data(dialog,"record-review");g_autoptr(GError) error=NULL;Review *r=g_task_propagate_pointer(G_TASK(result),&error);
  if(w->destroyed) {release(r);return;}w->busy=FALSE;release(w->review);w->review=r;
  if(r && r->pending) {w->generation=r->pending->generation;text(w->original,r->pending->record_base);text(w->draft,r->pending->resource);text(w->current,r->latest ? r->latest->calendar:NULL);overview(w->original_summary,r->pending->record_base,r->pending->record_kind);overview(w->draft_summary,r->pending->resource,r->pending->record_kind);overview(w->current_summary,r->latest ? r->latest->calendar:NULL,r->pending->record_kind);}
  if(r && r->changed) g_object_set_data(dialog,"record-review-changed",GINT_TO_POINTER(TRUE));
  GtkWidget *apply=gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY);
  gtk_button_set_label(GTK_BUTTON(apply),r && r->binding && r->pending ? (r->pending->remove ? (r->latest ? _("Delete shown version"):_("Confirm deletion")):r->latest ? _("Replace shown version"):_("Create entry")) : _("Replace shown version"));
  gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog),1001,TRUE);gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY,r && r->client && r->binding && !r->completed && !r->message);
  if(r) {g_autofree gchar *connection=g_strdup_printf(_("Queued connection:\n%s\nCurrent connection:\n%s"),r->pending ? r->pending->record_connection:"",r->connection ?: "");gtk_label_set_text(GTK_LABEL(w->connection),connection);}
  gtk_label_set_text(GTK_LABEL(w->status),error ? error->message:r && r->message ? r->message:r && r->binding && !r->latest ? _("The server resource is absent. Review the draft and connection before confirming."):_("Compare the complete resources. Replace uses the shown server version as its required baseline."));
}
static void start(Window *w,gboolean retry) {
  if(w->busy || w->destroyed) return;
  w->busy=TRUE;gtk_dialog_set_response_sensitive(GTK_DIALOG(w->dialog),1001,FALSE);gtk_dialog_set_response_sensitive(GTK_DIALOG(w->dialog),GTK_RESPONSE_APPLY,FALSE);
  Work *data=g_new0(Work,1);data->id=g_strdup(w->id);data->generation=retry || !w->review ? w->generation:0;data->retry=retry;data->previous=ref(w->review);
  GTask *task=g_task_new(w->dialog,w->cancel,loaded,NULL);g_task_set_task_data(task,data,free_work);g_task_run_in_thread(task,run);g_object_unref(task);
}
static void response(GtkDialog *dialog,gint id,Window *w) {
  if(id==GTK_RESPONSE_CLOSE || id==GTK_RESPONSE_DELETE_EVENT) {gtk_widget_destroy(GTK_WIDGET(dialog));return;}
  if(w->busy) return;
  if(id==1001) start(w,FALSE);
  else if(id==GTK_RESPONSE_APPLY && w->review && w->review->binding) {
    GtkWidget *confirm=gtk_message_dialog_new(GTK_WINDOW(dialog),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,GTK_MESSAGE_QUESTION,GTK_BUTTONS_OK_CANCEL,"%s",w->review->pending->remove ? (w->review->latest ? _("Delete the shown server resource? A changed server version will require another review."):_("Confirm that this pending deletion is complete?")):w->review->latest ? _("Replace the shown server resource with this pending draft? A changed server version will require another review."):_("Create this pending resource at the shown connection?"));
    gint answer=gtk_dialog_run(GTK_DIALOG(confirm));gtk_widget_destroy(confirm);if(!w->destroyed && answer==GTK_RESPONSE_OK) start(w,TRUE);
  }
}
static void destroyed(GtkWidget *dialog G_GNUC_UNUSED,Window *w) {w->destroyed=TRUE;g_cancellable_cancel(w->cancel);}
static GtkWidget *page(GtkNotebook *book,const gchar *title,const gchar *name) {
  GtkWidget *view=gtk_text_view_new(),*scroll=gtk_scrolled_window_new(NULL,NULL);gtk_widget_set_name(view,name);gtk_text_view_set_editable(GTK_TEXT_VIEW(view),FALSE);gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(view),FALSE);gtk_text_view_set_monospace(GTK_TEXT_VIEW(view),TRUE);gtk_container_add(GTK_CONTAINER(scroll),view);gtk_notebook_append_page(book,scroll,gtk_label_new(title));return view;
}
GtkWidget *cwc_record_review_open(GtkWindow *parent,const gchar *id,guint64 generation) {
  Window *w=g_new0(Window,1);w->id=g_strdup(id);w->generation=generation;w->cancel=g_cancellable_new();
  w->dialog=gtk_dialog_new_with_buttons(_("Review pending task or journal change"),parent,GTK_DIALOG_DESTROY_WITH_PARENT,_("Close"),GTK_RESPONSE_CLOSE,_("Reload server version"),1001,_("Replace shown version"),GTK_RESPONSE_APPLY,NULL);gtk_widget_set_name(w->dialog,"record-review");gtk_window_set_default_size(GTK_WINDOW(w->dialog),800,620);
  g_object_set_data_full(G_OBJECT(w->dialog),"record-review",w,free_window);g_signal_connect(w->dialog,"response",G_CALLBACK(response),w);g_signal_connect(w->dialog,"destroy",G_CALLBACK(destroyed),w);
  GtkWidget *content=gtk_dialog_get_content_area(GTK_DIALOG(w->dialog));gtk_container_set_border_width(GTK_CONTAINER(content),12);
  GtkWidget *summary=gtk_grid_new();gtk_grid_set_column_spacing(GTK_GRID(summary),12);gtk_grid_set_row_spacing(GTK_GRID(summary),4);gtk_box_pack_start(GTK_BOX(content),summary,FALSE,FALSE,6);
  GtkWidget **labels[]={&w->original_summary,&w->draft_summary,&w->current_summary};const gchar *names[]={_("Original resource"),_("Pending draft"),_("Server resource")};
  for(guint i=0;i<3;i++) {GtkWidget *title=gtk_label_new(names[i]);gtk_label_set_xalign(GTK_LABEL(title),0);gtk_grid_attach(GTK_GRID(summary),title,i,0,1,1);*labels[i]=gtk_label_new(NULL);gtk_label_set_xalign(GTK_LABEL(*labels[i]),0);gtk_label_set_yalign(GTK_LABEL(*labels[i]),0);gtk_label_set_line_wrap(GTK_LABEL(*labels[i]),TRUE);gtk_label_set_max_width_chars(GTK_LABEL(*labels[i]),28);gtk_label_set_lines(GTK_LABEL(*labels[i]),3);gtk_label_set_ellipsize(GTK_LABEL(*labels[i]),PANGO_ELLIPSIZE_END);gtk_widget_set_hexpand(*labels[i],TRUE);gtk_grid_attach(GTK_GRID(summary),*labels[i],i,1,1,1);}
  GtkWidget *book=gtk_notebook_new();gtk_box_pack_start(GTK_BOX(content),book,TRUE,TRUE,6);
  w->original=page(GTK_NOTEBOOK(book),_("Original resource"),"record-review-original");w->draft=page(GTK_NOTEBOOK(book),_("Pending draft"),"record-review-draft");w->current=page(GTK_NOTEBOOK(book),_("Server resource"),"record-review-current");
  w->connection=gtk_label_new(NULL);gtk_label_set_xalign(GTK_LABEL(w->connection),0);gtk_label_set_line_wrap(GTK_LABEL(w->connection),TRUE);gtk_label_set_selectable(GTK_LABEL(w->connection),TRUE);gtk_box_pack_start(GTK_BOX(content),w->connection,FALSE,FALSE,6);
  w->status=gtk_label_new(_("Loading…"));gtk_widget_set_name(w->status,"record-review-status");gtk_label_set_line_wrap(GTK_LABEL(w->status),TRUE);gtk_label_set_xalign(GTK_LABEL(w->status),0);gtk_box_pack_start(GTK_BOX(content),w->status,FALSE,FALSE,6);
  gtk_widget_show_all(w->dialog);start(w,FALSE);return w->dialog;
}
gboolean cwc_record_review_changed(GtkWidget *dialog) {return GPOINTER_TO_INT(g_object_get_data(G_OBJECT(dialog),"record-review-changed"));}
