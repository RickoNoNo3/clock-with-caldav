/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/managed-pending.h"
#include "app/managed-attachments.h"
#include "backends/managed-attempt.h"
#include "calendar/pending-watch.h"
#include <glib/gi18n-lib.h>
typedef enum { LIST,EXPORT,FORGET } Action;
typedef struct {
  GtkWidget *dialog,*list,*details,*status,*review,*save,*forget,*reload,*child;
  GPtrArray *entries; GCancellable *cancel; CwcPendingWatch *watch;
  gchar *notice; gboolean busy,destroyed,dirty;
} Pending;
typedef struct { Action action; gchar *key,*fingerprint; GFile *file; GPtrArray *entries; } Work;
static void free_work(gpointer data) { Work *w=data; g_free(w->key); g_free(w->fingerprint); g_clear_object(&w->file); g_clear_pointer(&w->entries,g_ptr_array_unref); g_free(w); }
static void free_pending(gpointer data) { Pending *p=data; g_clear_pointer(&p->entries,g_ptr_array_unref); g_clear_object(&p->watch); g_object_unref(p->cancel); g_free(p->notice); g_free(p); }
static CwcManagedEntry *selected(Pending *p) { GtkListBoxRow *row=gtk_list_box_get_selected_row(GTK_LIST_BOX(p->list)); return row ? g_object_get_data(G_OBJECT(row),"entry"):NULL; }
static void controls(Pending *p) {
  CwcManagedEntry *entry=selected(p); gboolean available=!p->busy && !p->child;
  gtk_widget_set_sensitive(p->reload,available); gtk_widget_set_sensitive(p->review,available && entry && !entry->problem && entry->source && entry->uid);
  gtk_widget_set_sensitive(p->save,available && entry && entry->fingerprint); gtk_widget_set_sensitive(p->forget,available && entry && entry->fingerprint);
}
static void select_row(GtkListBox *list G_GNUC_UNUSED,GtkListBoxRow *row G_GNUC_UNUSED,Pending *p) {
  CwcManagedEntry *entry=selected(p); g_autofree gchar *value=NULL;
  if(entry) value=entry->problem ? g_strdup_printf("%s\n\n%s",entry->key,entry->problem->message):g_strdup_printf(entry->kind==I_CAL_VEVENT_COMPONENT ? _("Event: %s\nFile: %s\nResource: %s\nOperation ID: %s"):_("Entry: %s\nFile: %s\nResource: %s\nOperation ID: %s"),entry->title ?: (entry->kind==I_CAL_VEVENT_COMPONENT ? _("Untitled event"):_("Untitled entry")),entry->filename ?: "—",entry->href ?: "",entry->id);
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(p->details)),value ?: "",-1); controls(p);
}
static void refresh(Pending *,Action,const gchar *,const gchar *,GFile *);
static void worker(GTask *task,gpointer source G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Work *w=data; g_autoptr(GError) error=NULL;
  if(cancel && g_cancellable_set_error_if_cancelled(cancel,&error)) { g_task_return_error(task,g_steal_pointer(&error)); return; }
  if(w->action==FORGET && !cwc_managed_attempt_forget(w->key,w->fingerprint,&error)) { g_task_return_error(task,g_steal_pointer(&error)); return; }
  if(w->action==EXPORT) {
    g_autoptr(GBytes) bytes=cwc_managed_attempt_bytes(w->key,w->fingerprint,&error); if(!bytes) { g_task_return_error(task,g_steal_pointer(&error)); return; }
    gsize size=0; const gchar *body=g_bytes_get_data(bytes,&size);
    if(!g_file_replace_contents(w->file,body,size,NULL,FALSE,G_FILE_CREATE_PRIVATE,NULL,cancel,&error)) { g_task_return_error(task,g_steal_pointer(&error)); return; }
  }
  w->entries=cwc_managed_attempt_list(cancel,&error);
  if(error) g_task_return_error(task,g_steal_pointer(&error)); else g_task_return_boolean(task,TRUE);
}
static void finished(GObject *dialog,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  Pending *p=g_object_get_data(dialog,"managed-pending"); Work *w=g_task_get_task_data(G_TASK(result)); g_autoptr(GError) error=NULL; gboolean ok=g_task_propagate_boolean(G_TASK(result),&error); if(p->destroyed) return;
  p->busy=FALSE;
  if(ok) {
    g_autofree gchar *selection=selected(p) ? g_strdup(selected(p)->key):NULL; GList *children=gtk_container_get_children(GTK_CONTAINER(p->list)); for(GList *it=children;it;it=it->next) gtk_widget_destroy(it->data); g_list_free(children);
    g_clear_pointer(&p->entries,g_ptr_array_unref); p->entries=g_steal_pointer(&w->entries);
    for(guint i=0;i<p->entries->len;i++) {
      CwcManagedEntry *entry=p->entries->pdata[i]; const gchar *action=entry->action==CWC_ATTACHMENT_ADD ? _("Upload"):entry->action==CWC_ATTACHMENT_UPDATE ? _("Replace"):_("Remove");
      g_autofree gchar *caption=entry->problem ? g_strdup_printf("%s\n%s\n%s",_("Saved record needs review"),entry->key,entry->problem->message):g_strdup_printf("%s · %s\n%s\n%s",action,entry->filename ?: _("Managed attachment"),entry->title ?: (entry->kind==I_CAL_VEVENT_COMPONENT ? _("Untitled event"):_("Untitled entry")),entry->href ?: "");
      GtkWidget *row=gtk_list_box_row_new(),*label=gtk_label_new(caption); gtk_label_set_xalign(GTK_LABEL(label),0); gtk_label_set_line_wrap(GTK_LABEL(label),TRUE); gtk_label_set_max_width_chars(GTK_LABEL(label),70); gtk_label_set_line_wrap_mode(GTK_LABEL(label),PANGO_WRAP_WORD_CHAR); gtk_container_set_border_width(GTK_CONTAINER(row),6); gtk_container_add(GTK_CONTAINER(row),label); g_object_set_data(G_OBJECT(row),"entry",entry); gtk_container_add(GTK_CONTAINER(p->list),row); gtk_widget_show_all(row);
      if(selection && !g_strcmp0(selection,entry->key)) gtk_list_box_select_row(GTK_LIST_BOX(p->list),GTK_LIST_BOX_ROW(row));
    }
    if(!selected(p)) { GtkListBoxRow *first=gtk_list_box_get_row_at_index(GTK_LIST_BOX(p->list),0); if(first) gtk_list_box_select_row(GTK_LIST_BOX(p->list),first); }
    if(w->action!=LIST) g_clear_pointer(&p->notice,g_free);
    gtk_label_set_text(GTK_LABEL(p->status),p->notice ?: w->action==EXPORT ? _("Saved attachment operation record"):p->entries->len ? _("Select a record to review its outcome"):_("No attachment operations need review."));
  } else {
    g_free(p->notice); p->notice=g_strdup(error->message); gtk_label_set_text(GTK_LABEL(p->status),p->notice);
  }
  select_row(NULL,NULL,p);
  if(p->dirty && !p->child) { p->dirty=FALSE; refresh(p,LIST,NULL,NULL,NULL); }
}
static void refresh(Pending *p,Action action,const gchar *key,const gchar *fingerprint,GFile *file) {
  if(p->destroyed) return;
  if(p->busy || p->child) { p->dirty=TRUE; return; }
  Work *w=g_new0(Work,1); w->action=action; w->key=g_strdup(key); w->fingerprint=g_strdup(fingerprint); w->file=file ? g_object_ref(file):NULL;
  p->busy=TRUE; controls(p); GTask *task=g_task_new(p->dialog,p->cancel,finished,NULL); g_task_set_task_data(task,w,free_work); g_task_run_in_thread(task,worker); g_object_unref(task);
}
static void changed(CwcPendingWatch *watch G_GNUC_UNUSED,Pending *p) { refresh(p,LIST,NULL,NULL,NULL); }
static void reload(GtkButton *button G_GNUC_UNUSED,Pending *p) { g_clear_pointer(&p->notice,g_free); refresh(p,LIST,NULL,NULL,NULL); }
static void review_closed(GtkWidget *child G_GNUC_UNUSED,GtkWidget *dialog) { Pending *p=g_object_get_data(G_OBJECT(dialog),"managed-pending"); if(!p || p->destroyed || gtk_widget_in_destruction(dialog)) return; p->child=NULL; refresh(p,LIST,NULL,NULL,NULL); }
static void review(GtkButton *button G_GNUC_UNUSED,Pending *p) {
  CwcManagedEntry *entry=selected(p); if(p->busy || p->child || !entry || entry->problem) return;
  p->child=cwc_managed_editor_open_for_kind(GTK_WINDOW(p->dialog),entry->source,entry->uid,entry->kind); g_signal_connect_object(p->child,"destroy",G_CALLBACK(review_closed),p->dialog,0); controls(p);
}
static void export_record(GtkButton *button G_GNUC_UNUSED,Pending *p) {
  CwcManagedEntry *entry=selected(p); if(p->busy || p->child || !entry || !entry->fingerprint) return;
  g_autoptr(GtkWidget) hold=g_object_ref(p->dialog); g_autofree gchar *key=g_strdup(entry->key),*fingerprint=g_strdup(entry->fingerprint),*name=g_strdup_printf("%s.ini",entry->key);
  p->busy=TRUE; controls(p); GtkWidget *dialog=gtk_file_chooser_dialog_new(_("Save attachment operation record"),GTK_WINDOW(p->dialog),GTK_FILE_CHOOSER_ACTION_SAVE,_("Cancel"),GTK_RESPONSE_CANCEL,_("Save"),GTK_RESPONSE_ACCEPT,NULL); gtk_window_set_destroy_with_parent(GTK_WINDOW(dialog),TRUE); gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(dialog),TRUE); gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog),name);
  gint response=gtk_dialog_run(GTK_DIALOG(dialog)); g_autoptr(GFile) file=response==GTK_RESPONSE_ACCEPT ? gtk_file_chooser_get_file(GTK_FILE_CHOOSER(dialog)):NULL; gtk_widget_destroy(dialog); p->busy=FALSE;
  if(p->destroyed) return;
  if(file) refresh(p,EXPORT,key,fingerprint,file); else { controls(p); if(p->dirty) { p->dirty=FALSE; refresh(p,LIST,NULL,NULL,NULL); } }
}
static void forget(GtkButton *button G_GNUC_UNUSED,Pending *p) {
  CwcManagedEntry *entry=selected(p); if(p->busy || p->child || !entry || !entry->fingerprint) return;
  g_autoptr(GtkWidget) hold=g_object_ref(p->dialog); g_autofree gchar *key=g_strdup(entry->key),*fingerprint=g_strdup(entry->fingerprint);
  p->busy=TRUE; controls(p); GtkWidget *dialog=gtk_message_dialog_new(GTK_WINDOW(p->dialog),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,GTK_MESSAGE_QUESTION,GTK_BUTTONS_OK_CANCEL,"%s",_("Forget this local attachment operation record after checking the outcome? You can save a copy before clearing it."));
  gint answer=gtk_dialog_run(GTK_DIALOG(dialog)); gtk_widget_destroy(dialog); p->busy=FALSE; if(p->destroyed) return;
  if(answer==GTK_RESPONSE_OK) refresh(p,FORGET,key,fingerprint,NULL); else { controls(p); if(p->dirty) { p->dirty=FALSE; refresh(p,LIST,NULL,NULL,NULL); } }
}
static void response(GtkDialog *dialog,gint id G_GNUC_UNUSED,Pending *p G_GNUC_UNUSED) { gtk_widget_destroy(GTK_WIDGET(dialog)); }
static void destroyed(GtkWidget *dialog G_GNUC_UNUSED,Pending *p) { p->destroyed=TRUE; g_cancellable_cancel(p->cancel); g_clear_object(&p->watch); }
static GtkWidget *button(Pending *p,GtkWidget *box,const gchar *label,const gchar *name,GCallback callback) { GtkWidget *w=gtk_button_new_with_label(label); gtk_widget_set_name(w,name); gtk_box_pack_start(GTK_BOX(box),w,FALSE,FALSE,0); g_signal_connect(w,"clicked",callback,p); return w; }
GtkWidget *cwc_managed_pending_open(GtkWindow *parent) {
  Pending *p=g_new0(Pending,1); p->cancel=g_cancellable_new(); p->dialog=gtk_dialog_new_with_buttons(_("Attachment operations"),parent,GTK_DIALOG_DESTROY_WITH_PARENT,_("Close"),GTK_RESPONSE_CLOSE,NULL); gtk_widget_set_name(p->dialog,"managed-pending"); gtk_window_set_default_size(GTK_WINDOW(p->dialog),760,600); g_object_set_data_full(G_OBJECT(p->dialog),"managed-pending",p,free_pending);
  GtkWidget *box=gtk_dialog_get_content_area(GTK_DIALOG(p->dialog)); gtk_container_set_border_width(GTK_CONTAINER(box),12); gtk_box_set_spacing(GTK_BOX(box),8);
  GtkWidget *hint=gtk_label_new(_("These records track server attachment requests that need review. You can save a copy and clear a local record after checking the outcome.")); gtk_label_set_xalign(GTK_LABEL(hint),0); gtk_label_set_line_wrap(GTK_LABEL(hint),TRUE); gtk_box_pack_start(GTK_BOX(box),hint,FALSE,FALSE,0);
  GtkWidget *bar=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6); gtk_box_pack_start(GTK_BOX(box),bar,FALSE,FALSE,0); p->review=button(p,bar,_("Review server result…"),"managed-pending-review",G_CALLBACK(review)); p->save=button(p,bar,_("Save record…"),"managed-pending-save",G_CALLBACK(export_record)); p->forget=button(p,bar,_("Forget local record…"),"managed-pending-forget",G_CALLBACK(forget)); p->reload=button(p,bar,_("Reload"),"managed-pending-reload",G_CALLBACK(reload));
  p->list=gtk_list_box_new(); gtk_widget_set_name(p->list,"managed-pending-list"); GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL); gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll),180); gtk_container_add(GTK_CONTAINER(scroll),p->list); gtk_box_pack_start(GTK_BOX(box),scroll,TRUE,TRUE,0);
  p->details=gtk_text_view_new(); gtk_widget_set_name(p->details,"managed-pending-details"); gtk_text_view_set_editable(GTK_TEXT_VIEW(p->details),FALSE); gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(p->details),GTK_WRAP_WORD_CHAR); GtkWidget *details=gtk_scrolled_window_new(NULL,NULL); gtk_widget_set_size_request(details,-1,160); gtk_container_add(GTK_CONTAINER(details),p->details); gtk_box_pack_start(GTK_BOX(box),details,TRUE,TRUE,0);
  p->status=gtk_label_new(""); gtk_widget_set_name(p->status,"managed-pending-status"); gtk_label_set_xalign(GTK_LABEL(p->status),0); gtk_label_set_line_wrap(GTK_LABEL(p->status),TRUE); gtk_box_pack_start(GTK_BOX(box),p->status,FALSE,FALSE,0);
  g_signal_connect(p->list,"row-selected",G_CALLBACK(select_row),p); g_signal_connect(p->dialog,"response",G_CALLBACK(response),p); g_signal_connect(p->dialog,"destroy",G_CALLBACK(destroyed),p);
  g_autofree gchar *directory=cwc_managed_attempt_directory(); p->watch=cwc_pending_watch_new_for_directory(directory); g_signal_connect(p->watch,"changed",G_CALLBACK(changed),p); gtk_widget_show_all(p->dialog); refresh(p,LIST,NULL,NULL,NULL); return p->dialog;
}
