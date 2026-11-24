/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/availability-review.h"
#include "backends/availability-pending.h"
#include "backends/replay.h"
#include <glib/gi18n-lib.h>
typedef struct {gint refs;CwcPending *pending;ESourceRegistry *registry;CwcAvailabilityRemote *current;CwcAvailabilityResource *resource;CwcOutboxLease *lease;gchar *message;gboolean completed;} Review;
typedef struct {GtkWidget *dialog,*original,*draft,*current,*status,*connection;GCancellable *cancel;gchar *id;guint64 generation;Review *review;gboolean busy,destroyed;} Window;
typedef struct {gchar *id;guint64 generation;gboolean retry;Review *previous;} Work;
static Review *ref(Review *r) {if(r) g_atomic_int_inc(&r->refs);return r;}
static void release(gpointer data) {Review *r=data;if(!r || !g_atomic_int_dec_and_test(&r->refs)) return;cwc_pending_free(r->pending);g_clear_object(&r->registry);cwc_availability_remote_free(r->current);cwc_availability_resource_free(r->resource);g_clear_pointer(&r->lease,cwc_outbox_lease_unref);g_free(r->message);g_free(r);}
static void free_work(gpointer data) {Work *w=data;g_free(w->id);release(w->previous);g_free(w);}
static void free_window(gpointer data) {Window *w=data;g_clear_object(&w->cancel);g_free(w->id);release(w->review);g_free(w);}
static void run(GTask *task,gpointer unused G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Work *w=data;Review *r=g_new0(Review,1);r->refs=1;g_autoptr(GError) error=NULL;
  r->lease=w->previous && w->previous->lease ? cwc_outbox_lease_ref(w->previous->lease):cwc_outbox_claim(NULL,w->id,&error);if(!r->lease) goto done;
  r->pending=cwc_outbox_read(NULL,w->id,&error);if(!r->pending) goto done;
  if(!r->pending->availability || (w->generation && w->generation!=r->pending->generation)) {g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_BUSY,_("Pending operation changed; reload it before editing"));goto done;}
  r->registry=cwc_registry_open(cancel,&error);if(!r->registry) goto done;
  if(w->retry) {
    Review *shown=w->previous;
    if(!shown || !shown->current || !cwc_availability_pending_rebase(r->pending,shown->current,shown->resource,&error) || !cwc_outbox_store(NULL,r->pending,&error)) goto done;
    if(cwc_availability_pending_apply(r->registry,NULL,r->pending,cancel,&error)) {
      r->completed=cwc_outbox_remove(NULL,r->pending->id,r->pending->generation,&error);
    } else {if(error) cwc_pending_set_failure(r->pending,error);g_autoptr(GError) stored=NULL;if(!cwc_outbox_store(NULL,r->pending,&stored)) {g_clear_error(&error);error=g_steal_pointer(&stored);}}
  }
  if(!r->completed) {g_autoptr(GError) lookup=NULL;r->current=cwc_availability_pending_current(r->registry,r->pending,&r->resource,cancel,&lookup);if(!error && lookup) error=g_steal_pointer(&lookup);}
done:
  r->message=g_strdup(error ? error->message:r->completed ? _("Changes synchronized"):_("Compare the complete availability versions before replacing the shown server version."));g_task_return_pointer(task,r,release);
}
static void text(GtkWidget *view,const gchar *value) {g_autofree gchar *valid=g_utf8_make_valid(value ?: "",-1);gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)),valid,-1);}
static void start(Window *,gboolean);
static void loaded(GObject *dialog,GAsyncResult *result,gpointer unused G_GNUC_UNUSED) {
  Window *w=g_object_get_data(dialog,"availability-review");g_autoptr(GError) error=NULL;Review *r=g_task_propagate_pointer(G_TASK(result),&error);if(w->destroyed) {release(r);return;}w->busy=FALSE;release(w->review);w->review=r;
  if(r && r->pending && r->pending->availability) {
    w->generation=r->pending->generation;text(w->original,r->pending->availability->original);g_autofree gchar *draft=r->pending->resource ? cwc_component_serialize(r->pending->resource):g_strdup(_("Delete"));text(w->draft,draft);
    text(w->current,r->pending->availability->kind==CWC_AVAILABILITY_PROPERTY ? (r->current ? r->current->text:NULL):(r->resource ? r->resource->text:NULL));
    g_autofree gchar *connection=g_strdup_printf("%s\n%s",r->pending->availability->collection,r->pending->availability->target);gtk_label_set_text(GTK_LABEL(w->connection),connection);
  }
  gtk_label_set_text(GTK_LABEL(w->status),error ? error->message:r && r->message ? r->message:_("Unable to load availability"));
  gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY,r && r->pending && r->current && !r->completed);gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog),1001,!(r && r->completed));
}
static void start(Window *w,gboolean retry) {
  if(w->busy || w->destroyed) return;
  w->busy=TRUE;gtk_dialog_set_response_sensitive(GTK_DIALOG(w->dialog),GTK_RESPONSE_APPLY,FALSE);gtk_dialog_set_response_sensitive(GTK_DIALOG(w->dialog),1001,FALSE);
  Work *work=g_new0(Work,1);work->id=g_strdup(w->id);work->generation=retry || !w->review ? w->generation:0;work->retry=retry;work->previous=ref(w->review);
  GTask *task=g_task_new(w->dialog,w->cancel,loaded,NULL);g_task_set_task_data(task,work,free_work);g_task_run_in_thread(task,run);g_object_unref(task);
}
static void response(GtkDialog *dialog,gint id,Window *w) {
  if(id==GTK_RESPONSE_CLOSE || id==GTK_RESPONSE_DELETE_EVENT) {gtk_widget_destroy(GTK_WIDGET(dialog));return;}
  if(w->busy) return;
  if(id==1001) start(w,FALSE);
  else if(id==GTK_RESPONSE_APPLY && w->review && w->review->current) {
    GtkWidget *confirm=gtk_message_dialog_new(GTK_WINDOW(dialog),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,GTK_MESSAGE_QUESTION,GTK_BUTTONS_OK_CANCEL,"%s",_("Apply this pending availability change to the shown server version? A changed version will require another review."));gint answer=gtk_dialog_run(GTK_DIALOG(confirm));gtk_widget_destroy(confirm);if(!w->destroyed && answer==GTK_RESPONSE_OK) start(w,TRUE);
  }
}
static void destroyed(GtkWidget *widget G_GNUC_UNUSED,Window *w) {w->destroyed=TRUE;g_cancellable_cancel(w->cancel);}
static GtkWidget *page(GtkNotebook *book,const gchar *label,const gchar *name) {
  GtkWidget *view=gtk_text_view_new(),*scroll=gtk_scrolled_window_new(NULL,NULL);gtk_widget_set_name(view,name);gtk_text_view_set_editable(GTK_TEXT_VIEW(view),FALSE);gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(view),FALSE);gtk_text_view_set_monospace(GTK_TEXT_VIEW(view),TRUE);gtk_container_add(GTK_CONTAINER(scroll),view);gtk_notebook_append_page(book,scroll,gtk_label_new(label));return view;
}
GtkWidget *cwc_availability_review_open(GtkWindow *parent,const gchar *id,guint64 generation) {
  Window *w=g_new0(Window,1);w->id=g_strdup(id);w->generation=generation;w->cancel=g_cancellable_new();w->dialog=gtk_dialog_new_with_buttons(_("Review pending availability change"),parent,GTK_DIALOG_DESTROY_WITH_PARENT,_("Close"),GTK_RESPONSE_CLOSE,_("Reload server version"),1001,_("Replace shown version"),GTK_RESPONSE_APPLY,NULL);gtk_widget_set_name(w->dialog,"availability-review");gtk_window_set_default_size(GTK_WINDOW(w->dialog),800,600);
  g_object_set_data_full(G_OBJECT(w->dialog),"availability-review",w,free_window);g_signal_connect(w->dialog,"response",G_CALLBACK(response),w);g_signal_connect(w->dialog,"destroy",G_CALLBACK(destroyed),w);
  GtkWidget *content=gtk_dialog_get_content_area(GTK_DIALOG(w->dialog));gtk_container_set_border_width(GTK_CONTAINER(content),12);GtkWidget *book=gtk_notebook_new();gtk_box_pack_start(GTK_BOX(content),book,TRUE,TRUE,6);
  w->original=page(GTK_NOTEBOOK(book),_("Original resource"),"availability-review-original");w->draft=page(GTK_NOTEBOOK(book),_("Pending draft"),"availability-review-draft");w->current=page(GTK_NOTEBOOK(book),_("Server resource"),"availability-review-current");
  w->connection=gtk_label_new(NULL);gtk_label_set_xalign(GTK_LABEL(w->connection),0);gtk_label_set_line_wrap(GTK_LABEL(w->connection),TRUE);gtk_label_set_selectable(GTK_LABEL(w->connection),TRUE);gtk_box_pack_start(GTK_BOX(content),w->connection,FALSE,FALSE,6);
  w->status=gtk_label_new(_("Loading…"));gtk_widget_set_name(w->status,"availability-review-status");gtk_label_set_line_wrap(GTK_LABEL(w->status),TRUE);gtk_label_set_xalign(GTK_LABEL(w->status),0);gtk_box_pack_start(GTK_BOX(content),w->status,FALSE,FALSE,6);
  gtk_widget_show_all(w->dialog);start(w,FALSE);return w->dialog;
}
