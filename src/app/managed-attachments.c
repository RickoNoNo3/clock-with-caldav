/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/managed-attachments.h"
#include "backends/managed-attempt.h"
#include "backends/records.h"
#include "backends/dav-collections.h"
#include "backends/source-settings.h"
#include "calendar/attachment.h"
#include <glib/gi18n-lib.h>
typedef enum { LOAD,ADD,UPDATE,REMOVE,ACK } Action;
typedef struct {
  GtkWidget *dialog,*list,*scope,*upload,*replace,*remove,*refresh,*ack,*cancel_button,*status,*before,*current,*details;
  ICalComponentKind kind;
  gchar *source,*uid; GCancellable *cancel; CwcManagedAttachments *caps; CwcFamily *family; CwcManagedAttempt *attempt;
  gboolean busy,destroyed,writable,changed;
} Managed;
typedef struct {
  ICalComponentKind kind;
  Action action; gchar *source,*uid,*revision,*managed_id,*rid,*attempt_id; GFile *file;
  CwcManagedAttachments *caps; CwcFamily *family; CwcManagedAttempt *attempt; GError *error;
  gboolean writable;
} Work;
static void free_work(gpointer data) {
  Work *w=data; g_free(w->source); g_free(w->uid); g_free(w->revision); g_free(w->managed_id); g_free(w->rid); g_free(w->attempt_id); g_clear_object(&w->file); cwc_managed_attachments_free(w->caps); cwc_family_free(w->family); cwc_managed_attempt_free(w->attempt); g_clear_error(&w->error); g_free(w);
}
static void free_managed(gpointer data) {
  Managed *m=data; g_free(m->source); g_free(m->uid); g_object_unref(m->cancel); cwc_managed_attachments_free(m->caps); cwc_family_free(m->family); cwc_managed_attempt_free(m->attempt); g_free(m);
}
static const gchar *selected(Managed *m) { GtkListBoxRow *row=gtk_list_box_get_selected_row(GTK_LIST_BOX(m->list)); return row ? g_object_get_data(G_OBJECT(row),"managed-id"):NULL; }
static void controls(Managed *m) {
  gboolean available=!m->busy && m->caps && m->caps->supported && m->family && m->family->family->len && !m->attempt && m->writable;
  gtk_widget_set_sensitive(m->upload,available); gtk_widget_set_sensitive(m->replace,available && selected(m)); gtk_widget_set_sensitive(m->remove,available && selected(m));
  gtk_widget_set_sensitive(m->scope,!m->busy && m->caps && m->caps->per_instance && !m->attempt);
  gtk_widget_set_sensitive(m->refresh,!m->busy); gtk_widget_set_sensitive(m->ack,!m->busy && m->attempt && m->family);
  gtk_widget_set_sensitive(m->cancel_button,m->busy); gtk_dialog_set_response_sensitive(GTK_DIALOG(m->dialog),GTK_RESPONSE_CLOSE,!m->busy);
}
static void text(GtkWidget *view,const gchar *value) { gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)),value ?: "",-1); }
static gchar *resource_text(ICalComponent *calendar) {
  if(!calendar) return NULL;
  GString *view=g_string_new("");
  ICalComponentKind kind=cwc_managed_calendar_kind(calendar);
  for(ICalComponent *event=i_cal_component_get_first_component(calendar,kind);event;) {
    g_autofree gchar *rid=cwc_component_rid(event); g_string_append_printf(view,kind==I_CAL_VEVENT_COMPONENT ? _("Event: %s\nInstance: %s\n"):_("Entry: %s\nInstance: %s\n"),i_cal_component_get_summary(event) ?: "",rid ?: _("Master component"));
    for(ICalProperty *p=i_cal_component_get_first_property(event,I_CAL_ATTACH_PROPERTY);p;) { g_autofree gchar *name=cwc_attachment_name(p),*id=cwc_attachment_parameter(p,I_CAL_MANAGEDID_PARAMETER); g_string_append_printf(view,"%s%s%s\n",name,id ? " · ":"",id ?: ""); g_object_unref(p); p=i_cal_component_get_next_property(event,I_CAL_ATTACH_PROPERTY); }
    g_string_append_c(view,'\n'); g_object_unref(event); event=i_cal_component_get_next_component(calendar,kind);
  }
  g_autofree gchar *raw=cwc_component_serialize(calendar); g_string_append(view,raw); return g_string_free(view,FALSE);
}
static gchar *instance_caption(ICalComponent *component) {
  g_autoptr(ICalTime) time=i_cal_component_get_recurrenceid(component); if(!time || i_cal_time_is_null_time(time)) return g_strdup(_("Master component"));
  g_autoptr(GDateTime) date=g_date_time_new_utc(i_cal_time_get_year(time),i_cal_time_get_month(time),i_cal_time_get_day(time),i_cal_time_get_hour(time),i_cal_time_get_minute(time),i_cal_time_get_second(time));
  g_autofree gchar *value=date ? g_date_time_format(date,i_cal_time_is_date(time) ? "%x":"%x %X"):cwc_component_rid(component);
  if(i_cal_time_is_date(time)) return g_steal_pointer(&value);
  g_autoptr(ICalProperty) property=i_cal_component_get_first_property(component,I_CAL_RECURRENCEID_PROPERTY); g_autoptr(ICalParameter) zone=property ? i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER):NULL;
  const gchar *name=i_cal_time_is_utc(time) ? "UTC":zone ? i_cal_parameter_get_tzid(zone):_("Floating time"); return g_strdup_printf("%s · %s",value,name);
}
static void rows(Managed *m) {
  g_autofree gchar *old=g_strdup(selected(m)); GList *children=gtk_container_get_children(GTK_CONTAINER(m->list)); for(GList *it=children;it;it=it->next) gtk_widget_destroy(it->data); g_list_free(children);
  const gchar *scope=gtk_combo_box_get_active_id(GTK_COMBO_BOX(m->scope)); g_autoptr(GHashTable) seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  for(guint i=0;m->family && i<m->family->family->len;i++) {
    ICalComponent *component=m->family->family->pdata[i]; g_autofree gchar *rid=cwc_component_rid(component); if(scope && g_strcmp0(scope,"*") && g_strcmp0(scope,rid ?: "M")) continue;
    for(ICalProperty *p=i_cal_component_get_first_property(component,I_CAL_ATTACH_PROPERTY);p;) {
      g_autofree gchar *id=cwc_attachment_parameter(p,I_CAL_MANAGEDID_PARAMETER);
      if(id && *id && g_hash_table_add(seen,g_strdup(id))) {
        g_autofree gchar *name=cwc_attachment_name(p),*uri=cwc_attachment_uri(p),*caption=g_strdup_printf("%s\n%s",name,uri ?: ""),*tooltip=g_strdup_printf("%s\n%s",caption,id);
        GtkWidget *row=gtk_list_box_row_new(),*label=gtk_label_new(caption); gtk_label_set_xalign(GTK_LABEL(label),0); gtk_label_set_ellipsize(GTK_LABEL(label),PANGO_ELLIPSIZE_MIDDLE); gtk_widget_set_tooltip_text(label,tooltip); gtk_container_set_border_width(GTK_CONTAINER(row),6); gtk_container_add(GTK_CONTAINER(row),label); g_object_set_data_full(G_OBJECT(row),"managed-id",g_strdup(id),g_free); gtk_container_add(GTK_CONTAINER(m->list),row); gtk_widget_show_all(row);
        if((!old && !gtk_list_box_get_selected_row(GTK_LIST_BOX(m->list))) || !g_strcmp0(old,id)) gtk_list_box_select_row(GTK_LIST_BOX(m->list),GTK_LIST_BOX_ROW(row));
      }
      g_object_unref(p); p=i_cal_component_get_next_property(component,I_CAL_ATTACH_PROPERTY);
    }
  }
  if(!selected(m)) { GtkListBoxRow *first=gtk_list_box_get_row_at_index(GTK_LIST_BOX(m->list),0); if(first) gtk_list_box_select_row(GTK_LIST_BOX(m->list),first); }
  controls(m);
}
static void selected_changed(GtkListBox *list G_GNUC_UNUSED,GtkListBoxRow *row G_GNUC_UNUSED,Managed *m) { controls(m); }
static void scope_changed(GtkComboBox *combo G_GNUC_UNUSED,Managed *m) { rows(m); }
static void worker(GTask *task,gpointer object G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Work *w=data; g_autoptr(ESourceRegistry) registry=NULL; g_autoptr(ESource) source=NULL; g_autoptr(ECalClient) client=NULL; g_autoptr(EWebDAVSession) session=NULL; g_autoptr(CwcSourceSettings) settings=NULL; g_autoptr(CwcManagedChange) change=NULL;
  w->attempt=cwc_managed_attempt_read(w->source,w->uid,&w->error);
  if(w->error && !g_error_matches(w->error,G_FILE_ERROR,G_FILE_ERROR_NOENT)) goto done;
  g_clear_error(&w->error);
  registry=cwc_registry_open(cancel,&w->error); if(!registry) goto done; source=e_source_registry_ref_source(registry,w->source);
  if(!source || !e_source_registry_check_enabled(registry,source)) { g_set_error_literal(&w->error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Calendar is unavailable")); goto done; }
  const gchar *extension=w->kind==I_CAL_VEVENT_COMPONENT ? E_SOURCE_EXTENSION_CALENDAR:cwc_record_extension(w->kind);
  if(!extension || !e_source_has_extension(source,extension) || (w->attempt && w->attempt->kind!=w->kind)) { g_set_error_literal(&w->error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The saved attachment operation does not match this list type")); goto done; }
  client=w->kind==I_CAL_VEVENT_COMPONENT ? cwc_calendar_connect(source,cancel,&w->error):cwc_records_connect(source,w->kind,cancel,&w->error); if(!client) goto done; w->writable=!e_client_is_readonly(E_CLIENT(client));
  if(w->action==ACK) {
    w->family=cwc_managed_family_read(client,w->uid,cancel,&w->error); if(!w->family) goto done;
    if(g_strcmp0(w->family->revision,w->revision)) { g_set_error_literal(&w->error,E_CLIENT_ERROR,E_CLIENT_ERROR_OUT_OF_SYNC,w->kind==I_CAL_VEVENT_COMPONENT ? _("The event changed on the server. Reload it before managing attachments."):_("The calendar resource changed on the server. Reload it before managing attachments.")); goto done; }
    if(!cwc_managed_attempt_acknowledge(w->source,w->uid,w->attempt_id,&w->error)) goto done;
    g_clear_pointer(&w->attempt,cwc_managed_attempt_free);
  }
  w->caps=cwc_managed_attachments_for_source(registry,source,cancel,&w->error); if(!w->caps) goto done;
  settings=cwc_source_settings_read(registry,source); session=cwc_dav_session_open(registry,source,cancel,&w->error); if(!session) goto done;
  if(w->caps->supported && !cwc_managed_attachments_limits(session,w->caps,settings->url,cancel,&w->error)) goto done;
  if(w->action==ADD || w->action==UPDATE || w->action==REMOVE) {
    g_autoptr(GBytes) bytes=NULL; g_autofree gchar *name=NULL,*type=NULL;
    if(w->file) {
      g_autoptr(GFileInfo) info=g_file_query_info(w->file,G_FILE_ATTRIBUTE_STANDARD_SIZE "," G_FILE_ATTRIBUTE_STANDARD_TYPE,G_FILE_QUERY_INFO_NONE,cancel,&w->error); if(!info) goto done;
      if(g_file_info_get_file_type(info)!=G_FILE_TYPE_REGULAR) { g_set_error_literal(&w->error,G_IO_ERROR,G_IO_ERROR_NOT_REGULAR_FILE,_("Select a regular file to upload")); goto done; }
      if(w->caps->max_size_known && (guint64)g_file_info_get_size(info)>w->caps->max_size) { g_set_error_literal(&w->error,G_IO_ERROR,G_IO_ERROR_NO_SPACE,_("The managed attachment exceeds the server's size or count limit")); goto done; }
      bytes=g_file_load_bytes(w->file,cancel,NULL,&w->error); if(!bytes) goto done; name=g_file_get_basename(w->file); gsize size=0; const guint8 *body=g_bytes_get_data(bytes,&size); g_autofree gchar *content=g_content_type_guess(name,body,MIN(size,4096),NULL); type=content ? g_content_type_get_mime_type(content):g_strdup("application/octet-stream");
    }
    change=cwc_managed_attachment_apply(client,w->uid,w->revision,w->action==ADD ? CWC_ATTACHMENT_ADD:w->action==UPDATE ? CWC_ATTACHMENT_UPDATE:CWC_ATTACHMENT_REMOVE,w->managed_id,w->rid,bytes,name,type,cancel,&w->error);
    if(change) {
      w->family=g_steal_pointer(&change->current);
      if(change->problem) w->error=g_error_copy(change->problem);
      else if(change->request->problem) w->error=g_error_copy(change->request->problem);
      else if(change->request->indeterminate || change->request->reload) g_set_error_literal(&w->error,G_IO_ERROR,G_IO_ERROR_PENDING,_("Reload the resource to review the managed attachment result"));
    }
    g_clear_pointer(&w->attempt,cwc_managed_attempt_free); g_autoptr(GError) attempt_error=NULL; w->attempt=cwc_managed_attempt_read(w->source,w->uid,&attempt_error);
    if(attempt_error && !g_error_matches(attempt_error,G_FILE_ERROR,G_FILE_ERROR_NOENT) && !w->error) w->error=g_steal_pointer(&attempt_error);
    if(e_client_check_refresh_supported(E_CLIENT(client))) e_client_refresh_sync(E_CLIENT(client),cancel,NULL);
  }
  if(!w->family) { g_autoptr(GError) read_error=NULL; w->family=cwc_managed_family_read(client,w->uid,cancel,&read_error); if(!w->error) w->error=g_steal_pointer(&read_error); }
  if(w->family && !w->family->family->len && !w->error) g_set_error_literal(&w->error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,w->kind==I_CAL_VEVENT_COMPONENT ? _("This event or occurrence has been removed from the calendar."):_("This entry has been removed from the list."));
done:
  g_task_return_boolean(task,TRUE);
}
static void finished(GObject *dialog,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  Managed *m=g_object_get_data(dialog,"managed-editor"); Work *w=g_task_get_task_data(G_TASK(result)); g_autoptr(GError) error=NULL; g_task_propagate_boolean(G_TASK(result),&error); if(m->destroyed) return;
  m->busy=FALSE; m->writable=w->writable; cwc_managed_attachments_free(m->caps); m->caps=g_steal_pointer(&w->caps); cwc_family_free(m->family); m->family=g_steal_pointer(&w->family); cwc_managed_attempt_free(m->attempt); m->attempt=g_steal_pointer(&w->attempt);
  g_autofree gchar *scope=g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(m->scope))); g_signal_handlers_block_by_func(m->scope,scope_changed,m); gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(m->scope)); gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(m->scope),"*",_("All stored instances"));
  for(guint i=0;m->family && i<m->family->family->len;i++) { g_autofree gchar *rid=cwc_component_rid(m->family->family->pdata[i]),*caption=instance_caption(m->family->family->pdata[i]); gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(m->scope),rid ?: "M",caption); }
  if(!scope || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(m->scope),scope)) gtk_combo_box_set_active(GTK_COMBO_BOX(m->scope),0);
  g_signal_handlers_unblock_by_func(m->scope,scope_changed,m); rows(m);
  g_autofree gchar *before=m->attempt ? resource_text(m->attempt->base):NULL,*current=m->family && m->family->calendar ? resource_text(m->family->calendar):NULL;
  text(m->before,before); text(m->current,current);
  g_autofree gchar *size=m->attempt ? g_strdup_printf("%" G_GUINT64_FORMAT,m->attempt->size):NULL;
  g_autofree gchar *details=m->attempt ? g_strdup_printf(_("Operation: %s\nFile: %s\nSize (bytes): %s\nMedia type: %s\nInstances: %s\nResource: %s\nManaged ID: %s\nSHA-256: %s\nOperation ID: %s"),m->attempt->action==CWC_ATTACHMENT_ADD ? _("Upload"):m->attempt->action==CWC_ATTACHMENT_UPDATE ? _("Replace"):_("Remove"),m->attempt->filename ?: "—",size,m->attempt->type ?: "—",m->attempt->rid ?: _("All stored instances"),m->attempt->href,m->attempt->managed_id ?: "—",m->attempt->digest ?: "—",m->attempt->id):NULL; text(m->details,details);
  const gchar *message=w->error ? w->error->message:error ? error->message:m->attempt ? _("Review the saved managed attachment operation before continuing"):m->caps && !m->caps->supported ? _("This server does not advertise managed attachments"):w->action==LOAD ? _("Select a file or a managed attachment"):_("Managed attachment operation completed"); g_autofree gchar *notice=m->attempt && (w->error || error) ? g_strdup_printf("%s\n%s",_("Review the saved managed attachment operation before continuing"),message):g_strdup(message); gtk_label_set_text(GTK_LABEL(m->status),notice);
  gtk_widget_set_visible(m->ack,m->attempt!=NULL); gtk_widget_set_visible(gtk_widget_get_parent(m->before),m->attempt!=NULL); gtk_widget_set_visible(gtk_widget_get_parent(m->details),m->attempt!=NULL); controls(m);
}
static void start(Managed *m,Action action,GFile *file) {
  if(m->busy || m->destroyed) return;
  if(action!=LOAD && action!=ACK && (!m->caps || !m->caps->supported || m->attempt || !m->writable || !m->family)) return;
  if((action==UPDATE || action==REMOVE) && !selected(m)) return;
  if(action==ACK && (!m->attempt || !m->family)) return;
  Work *w=g_new0(Work,1); w->kind=m->kind; w->action=action; w->source=g_strdup(m->source); w->uid=g_strdup(m->uid); w->revision=m->family ? g_strdup(m->family->revision):NULL; w->attempt_id=m->attempt ? g_strdup(m->attempt->id):NULL;
  w->managed_id=action==UPDATE || action==REMOVE ? g_strdup(selected(m)):NULL;
  const gchar *scope=gtk_combo_box_get_active_id(GTK_COMBO_BOX(m->scope)); w->rid=action!=UPDATE && scope && g_strcmp0(scope,"*") ? g_strdup(scope):NULL; w->file=file ? g_object_ref(file):NULL;
  m->busy=TRUE; if(action==ADD || action==UPDATE || action==REMOVE) m->changed=TRUE; g_cancellable_reset(m->cancel); controls(m); gtk_label_set_text(GTK_LABEL(m->status),_("Working with server attachments…"));
  GTask *task=g_task_new(m->dialog,m->cancel,finished,NULL); g_task_set_task_data(task,w,free_work); g_task_run_in_thread(task,worker); g_object_unref(task);
}
static gboolean confirm(Managed *m,const gchar *question) { GtkWidget *dialog=gtk_message_dialog_new(GTK_WINDOW(m->dialog),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,GTK_MESSAGE_QUESTION,GTK_BUTTONS_OK_CANCEL,"%s",question); gint response=gtk_dialog_run(GTK_DIALOG(dialog)); gtk_widget_destroy(dialog); return response==GTK_RESPONSE_OK && !m->destroyed; }
static void upload(GtkButton *button,Managed *m) {
  if(m->busy || m->destroyed) return;
  Action action=GTK_WIDGET(button)==m->replace ? UPDATE:ADD;
  g_autoptr(GtkWidget) hold=g_object_ref(m->dialog);
  if(action==UPDATE && !confirm(m,_("Replace this attachment in every instance that references it?"))) return;
  GtkWidget *dialog=gtk_file_chooser_dialog_new(_("Upload managed attachment"),GTK_WINDOW(m->dialog),GTK_FILE_CHOOSER_ACTION_OPEN,_("Cancel"),GTK_RESPONSE_CANCEL,_("Upload"),GTK_RESPONSE_ACCEPT,NULL); gtk_window_set_destroy_with_parent(GTK_WINDOW(dialog),TRUE); gtk_file_chooser_set_local_only(GTK_FILE_CHOOSER(dialog),TRUE);
  gint response=gtk_dialog_run(GTK_DIALOG(dialog)); g_autoptr(GFile) file=response==GTK_RESPONSE_ACCEPT ? gtk_file_chooser_get_file(GTK_FILE_CHOOSER(dialog)):NULL; gtk_widget_destroy(dialog); if(file && !m->destroyed) start(m,action,file);
}
static void remove_clicked(GtkButton *button G_GNUC_UNUSED,Managed *m) { g_autoptr(GtkWidget) hold=g_object_ref(m->dialog); if(!m->busy && selected(m) && confirm(m,_("Remove this managed attachment from the selected instances?"))) start(m,REMOVE,NULL); }
static void ack_clicked(GtkButton *button G_GNUC_UNUSED,Managed *m) { g_autoptr(GtkWidget) hold=g_object_ref(m->dialog); if(!m->busy && m->attempt && confirm(m,_("Clear the saved operation record after reviewing the server result?"))) start(m,ACK,NULL); }
static void refresh_clicked(GtkButton *button G_GNUC_UNUSED,Managed *m) { start(m,LOAD,NULL); }
static void cancel_clicked(GtkButton *button G_GNUC_UNUSED,Managed *m) { g_cancellable_cancel(m->cancel); }
static void destroyed(GtkWidget *widget G_GNUC_UNUSED,Managed *m) { m->destroyed=TRUE; g_cancellable_cancel(m->cancel); }
static void response(GtkDialog *dialog,gint id G_GNUC_UNUSED,Managed *m) { if(!m->busy) gtk_widget_destroy(GTK_WIDGET(dialog)); }
static gboolean delete_event(GtkWidget *widget G_GNUC_UNUSED,GdkEvent *event G_GNUC_UNUSED,Managed *m) { return m->busy; }
static GtkWidget *button(Managed *m,GtkWidget *box,const gchar *label,const gchar *name,GCallback callback) { GtkWidget *w=gtk_button_new_with_label(label); gtk_widget_set_name(w,name); gtk_box_pack_start(GTK_BOX(box),w,FALSE,FALSE,0); g_signal_connect(w,"clicked",callback,m); return w; }
static GtkWidget *page(GtkWidget *book,const gchar *label,const gchar *name) { GtkWidget *view=gtk_text_view_new(),*scroll=gtk_scrolled_window_new(NULL,NULL); gtk_widget_set_name(view,name); gtk_text_view_set_editable(GTK_TEXT_VIEW(view),FALSE); gtk_text_view_set_monospace(GTK_TEXT_VIEW(view),TRUE); gtk_container_add(GTK_CONTAINER(scroll),view); gtk_notebook_append_page(GTK_NOTEBOOK(book),scroll,gtk_label_new(label)); return view; }
GtkWidget *cwc_managed_editor_open_for_kind(GtkWindow *parent,const gchar *source,const gchar *uid,ICalComponentKind kind) {
  Managed *m=g_new0(Managed,1); m->kind=kind; m->source=g_strdup(source); m->uid=g_strdup(uid); m->cancel=g_cancellable_new(); m->dialog=gtk_dialog_new_with_buttons(_("Server attachments"),parent,GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,_("Close"),GTK_RESPONSE_CLOSE,NULL); gtk_widget_set_name(m->dialog,"managed-attachments"); gtk_window_set_default_size(GTK_WINDOW(m->dialog),760,640); g_object_set_data_full(G_OBJECT(m->dialog),"managed-editor",m,free_managed);
  GtkWidget *box=gtk_dialog_get_content_area(GTK_DIALOG(m->dialog)); gtk_container_set_border_width(GTK_CONTAINER(box),12); gtk_box_set_spacing(GTK_BOX(box),8);
  GtkWidget *hint=gtk_label_new(kind==I_CAL_VEVENT_COMPONENT ? _("Operations apply to the saved event. Replacing an attachment updates every instance that references it."):_("Operations apply to the saved entry. Replacing an attachment updates every instance that references it.")); gtk_label_set_line_wrap(GTK_LABEL(hint),TRUE); gtk_label_set_xalign(GTK_LABEL(hint),0); gtk_box_pack_start(GTK_BOX(box),hint,FALSE,FALSE,0);
  m->scope=gtk_combo_box_text_new(); gtk_widget_set_name(m->scope,"managed-scope"); gtk_box_pack_start(GTK_BOX(box),m->scope,FALSE,FALSE,0);
  GtkWidget *bar=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6); gtk_box_pack_start(GTK_BOX(box),bar,FALSE,FALSE,0);
  m->upload=button(m,bar,_("Upload…"),"managed-upload",G_CALLBACK(upload)); m->replace=button(m,bar,_("Replace…"),"managed-replace",G_CALLBACK(upload)); m->remove=button(m,bar,_("Remove…"),"managed-remove",G_CALLBACK(remove_clicked)); m->refresh=button(m,bar,_("Reload"),"managed-reload",G_CALLBACK(refresh_clicked)); m->cancel_button=button(m,bar,_("Cancel operation"),"managed-cancel",G_CALLBACK(cancel_clicked));
  m->list=gtk_list_box_new(); gtk_widget_set_name(m->list,"managed-list"); GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL); gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll),140); gtk_container_add(GTK_CONTAINER(scroll),m->list); gtk_box_pack_start(GTK_BOX(box),scroll,TRUE,TRUE,0);
  GtkWidget *book=gtk_notebook_new(); gtk_widget_set_size_request(book,-1,180); gtk_box_pack_start(GTK_BOX(box),book,TRUE,TRUE,0); m->before=page(book,_("Resource before request"),"managed-before"); m->current=page(book,_("Current server resource"),"managed-current"); m->details=page(book,_("Saved operation"),"managed-details");
  m->ack=gtk_button_new_with_label(_("Confirm review…")); gtk_widget_set_name(m->ack,"managed-acknowledge"); gtk_box_pack_start(GTK_BOX(box),m->ack,FALSE,FALSE,0); g_signal_connect(m->ack,"clicked",G_CALLBACK(ack_clicked),m);
  m->status=gtk_label_new(""); gtk_widget_set_name(m->status,"managed-status"); gtk_label_set_xalign(GTK_LABEL(m->status),0); gtk_label_set_line_wrap(GTK_LABEL(m->status),TRUE); gtk_box_pack_start(GTK_BOX(box),m->status,FALSE,FALSE,0);
  g_signal_connect(m->list,"row-selected",G_CALLBACK(selected_changed),m); g_signal_connect(m->scope,"changed",G_CALLBACK(scope_changed),m); g_signal_connect(m->dialog,"destroy",G_CALLBACK(destroyed),m); g_signal_connect(m->dialog,"response",G_CALLBACK(response),m); g_signal_connect(m->dialog,"delete-event",G_CALLBACK(delete_event),m); gtk_widget_show_all(m->dialog); start(m,LOAD,NULL); return m->dialog;
}
gboolean cwc_managed_editor_changed(GtkWidget *dialog) { Managed *m=g_object_get_data(G_OBJECT(dialog),"managed-editor"); return m && m->changed; }

GtkWidget *cwc_managed_editor_open(GtkWindow *parent,const gchar *source,const gchar *uid) { return cwc_managed_editor_open_for_kind(parent,source,uid,I_CAL_VEVENT_COMPONENT); }
