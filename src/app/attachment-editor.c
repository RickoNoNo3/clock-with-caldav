/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/attachment-editor.h"
#include "backends/attachment.h"
#include <glib/gi18n-lib.h>
typedef struct { CwcAttachmentEditor *owner; ICalProperty *property; GtkWidget *box,*save,*replace,*remove; } Row;
struct _CwcAttachmentEditor { GtkBox parent; GtkWidget *rows,*scroll,*uri,*link,*file,*status; GPtrArray *items; GCancellable *cancel; gchar *source; guint serial,generation; gboolean busy,writable,destroyed; };
G_DEFINE_TYPE(CwcAttachmentEditor,cwc_attachment_editor,GTK_TYPE_BOX)
typedef struct { GFile *file; ICalProperty *property; gchar *source; guint generation; gboolean save; } Work;
static void controls(CwcAttachmentEditor *self) {
  gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(self->scroll),self->items->len ? 160:0);
  gtk_widget_set_sensitive(self->uri,self->writable && !self->busy); gtk_widget_set_sensitive(self->link,self->writable && !self->busy); gtk_widget_set_sensitive(self->file,self->writable && !self->busy);
  for(guint i=0;i<self->items->len;i++) { Row *r=self->items->pdata[i]; gtk_widget_set_sensitive(r->save,!self->busy); gtk_widget_set_sensitive(r->replace,self->writable && !self->busy); gtk_widget_set_sensitive(r->remove,self->writable && !self->busy); }
}
static void free_row(gpointer data) { Row *r=data; g_object_unref(r->property); g_free(r); }
static void free_work(gpointer data) { Work *w=data; g_object_unref(w->file); g_clear_object(&w->property); g_free(w->source); g_free(w); }
static void add_row(CwcAttachmentEditor *,ICalProperty *);
static void run(GTask *task,gpointer object G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Work *w=data; g_autoptr(GError) error=NULL; ICalProperty *property=NULL;
  if(w->save) {
    g_autofree gchar *uri=cwc_attachment_uri(w->property); gboolean embedded=!uri || !g_ascii_strncasecmp(uri,"data:",5);
    g_autoptr(ESourceRegistry) registry=!embedded && w->source ? cwc_registry_open(cancel,&error):NULL; g_autoptr(ESource) source=registry ? e_source_registry_ref_source(registry,w->source):NULL;
    if(error || !cwc_attachment_save_file(registry,source,w->property,w->file,cancel,&error)) { g_task_return_error(task,g_steal_pointer(&error)); return; }
  } else property=cwc_attachment_read_file(w->property,w->file,cancel,&error);
  if(error) g_task_return_error(task,g_steal_pointer(&error)); else g_task_return_pointer(task,property,g_object_unref);
}
static void done(GObject *object,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  CwcAttachmentEditor *self=CWC_ATTACHMENT_EDITOR(object); Work *w=g_task_get_task_data(G_TASK(result)); g_autoptr(GError) error=NULL; ICalProperty *property=g_task_propagate_pointer(G_TASK(result),&error);
  if(!self->destroyed && w->generation==self->generation) {
    self->busy=FALSE;
    if(error) gtk_label_set_text(GTK_LABEL(self->status),error->message);
    else if(property) {
      if(w->property) for(guint i=0;i<self->items->len;i++) { Row *row=self->items->pdata[i]; if(row->property==w->property) { gtk_widget_destroy(row->box); g_ptr_array_remove_index(self->items,i); break; } }
      add_row(self,property); gtk_label_set_text(GTK_LABEL(self->status),_("Attachment added to the draft. Save to keep it."));
    } else gtk_label_set_text(GTK_LABEL(self->status),_("Attachment saved"));
    controls(self);
  }
  g_clear_object(&property);
}
static void start(CwcAttachmentEditor *self,GFile *file,ICalProperty *old,gboolean save) {
  if(self->busy || self->destroyed || (!save && !self->writable)) return;
  Work *w=g_new0(Work,1); w->file=g_object_ref(file); w->property=old ? g_object_ref(old):NULL; w->save=save; w->generation=self->generation; w->source=g_strdup(self->source);
  self->busy=TRUE; controls(self); gtk_label_set_text(GTK_LABEL(self->status),save ? _("Saving attachment…"):_("Reading attachment…"));
  GTask *task=g_task_new(self,self->cancel,done,NULL); g_task_set_task_data(task,w,free_work); g_task_run_in_thread(task,run); g_object_unref(task);
}
static void choose(CwcAttachmentEditor *self,ICalProperty *property,gboolean save) {
  if(self->busy || self->destroyed || (!save && !self->writable)) return;
  g_autoptr(CwcAttachmentEditor) hold=g_object_ref(self); g_autoptr(ICalProperty) existing=property ? g_object_ref(property):NULL; guint generation=self->generation; GtkWidget *top=gtk_widget_get_toplevel(GTK_WIDGET(self));
  GtkWidget *dialog=gtk_file_chooser_dialog_new(save ? _("Save attachment"):_("Embed a file"),GTK_IS_WINDOW(top) ? GTK_WINDOW(top):NULL,save ? GTK_FILE_CHOOSER_ACTION_SAVE:GTK_FILE_CHOOSER_ACTION_OPEN,_("Cancel"),GTK_RESPONSE_CANCEL,save ? _("Save"):_("Open"),GTK_RESPONSE_ACCEPT,NULL);
  gtk_window_set_destroy_with_parent(GTK_WINDOW(dialog),TRUE);
  if(save) { gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(dialog),TRUE); g_autofree gchar *name=cwc_attachment_name(property); gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog),name); }
  gint response=gtk_dialog_run(GTK_DIALOG(dialog)); g_autoptr(GFile) file=response==GTK_RESPONSE_ACCEPT ? gtk_file_chooser_get_file(GTK_FILE_CHOOSER(dialog)):NULL; gtk_widget_destroy(dialog);
  if(file && !self->destroyed && generation==self->generation) start(self,file,existing,save);
}
static void remove_clicked(GtkButton *button G_GNUC_UNUSED,Row *row) { CwcAttachmentEditor *self=row->owner; if(!self->writable || self->busy) return; gtk_widget_destroy(row->box); g_ptr_array_remove(self->items,row); gtk_label_set_text(GTK_LABEL(self->status),_("Attachment removed from the draft. Save to keep the change.")); }
static void save_clicked(GtkButton *button G_GNUC_UNUSED,Row *row) { choose(row->owner,row->property,TRUE); }
static void replace_clicked(GtkButton *button G_GNUC_UNUSED,Row *row) { choose(row->owner,row->property,FALSE); }
static void add_row(CwcAttachmentEditor *self,ICalProperty *property) {
  Row *row=g_new0(Row,1); row->owner=self; row->property=cwc_property_clone(property); row->box=gtk_box_new(GTK_ORIENTATION_VERTICAL,4);
  g_autofree gchar *name=cwc_attachment_name(property),*uri=cwc_attachment_uri(property),*id=cwc_attachment_parameter(property,I_CAL_MANAGEDID_PARAMETER),*type=cwc_attachment_parameter(property,I_CAL_FMTTYPE_PARAMETER);
  g_autofree gchar *caption=g_strdup_printf("%s · %s%s%s",name,id ? _("Managed attachment") : !uri || !g_ascii_strncasecmp(uri,"data:",5) ? _("Embedded file"):_("Linked attachment"),type ? " · ":"",type ?: "");
  GtkWidget *label=gtk_label_new(caption); gtk_label_set_xalign(GTK_LABEL(label),0); gtk_label_set_line_wrap(GTK_LABEL(label),TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(label),PANGO_WRAP_WORD_CHAR); gtk_label_set_max_width_chars(GTK_LABEL(label),55); gtk_box_pack_start(GTK_BOX(row->box),label,FALSE,FALSE,0);
  if(uri && g_ascii_strncasecmp(uri,"data:",5)!=0) { GtkWidget *link=gtk_label_new(uri); gtk_label_set_selectable(GTK_LABEL(link),TRUE); gtk_label_set_ellipsize(GTK_LABEL(link),PANGO_ELLIPSIZE_MIDDLE); gtk_label_set_max_width_chars(GTK_LABEL(link),55); gtk_label_set_xalign(GTK_LABEL(link),0); gtk_box_pack_start(GTK_BOX(row->box),link,FALSE,FALSE,0); }
  GtkWidget *actions=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,4); gtk_box_pack_start(GTK_BOX(row->box),actions,FALSE,FALSE,0);
  row->save=gtk_button_new_with_label(_("Save attachment…")); row->replace=gtk_button_new_with_label(_("Replace with file…")); row->remove=gtk_button_new_with_label(_("Remove"));
  GtkWidget *buttons[]={row->save,row->replace,row->remove}; const gchar *suffixes[]={"save","replace","remove"}; GCallback callbacks[]={G_CALLBACK(save_clicked),G_CALLBACK(replace_clicked),G_CALLBACK(remove_clicked)};
  guint serial=self->serial++; for(guint i=0;i<3;i++) { g_autofree gchar *name=g_strdup_printf("attachment-%u-%s",serial,suffixes[i]); gtk_widget_set_name(buttons[i],name); gtk_box_pack_start(GTK_BOX(actions),buttons[i],FALSE,FALSE,0); g_signal_connect(buttons[i],"clicked",callbacks[i],row); }
  gtk_box_pack_start(GTK_BOX(self->rows),row->box,FALSE,FALSE,4); g_ptr_array_add(self->items,row); gtk_widget_show_all(row->box); controls(self);
}
static void link_clicked(GtkButton *button G_GNUC_UNUSED,CwcAttachmentEditor *self) {
  if(self->busy || self->destroyed || !self->writable) return;
  g_autoptr(GError) error=NULL; g_autoptr(ICalProperty) property=cwc_attachment_link(NULL,gtk_entry_get_text(GTK_ENTRY(self->uri)),NULL,NULL,&error);
  if(!property) { gtk_label_set_text(GTK_LABEL(self->status),error->message); return; } add_row(self,property); gtk_entry_set_text(GTK_ENTRY(self->uri),""); gtk_label_set_text(GTK_LABEL(self->status),_("Attachment added to the draft. Save to keep it."));
}
static void file_clicked(GtkButton *button G_GNUC_UNUSED,CwcAttachmentEditor *self) { choose(self,NULL,FALSE); }
static void destroyed(GtkWidget *widget G_GNUC_UNUSED,CwcAttachmentEditor *self) { self->destroyed=TRUE; g_cancellable_cancel(self->cancel); }
static void finalize(GObject *object) { CwcAttachmentEditor *self=CWC_ATTACHMENT_EDITOR(object); g_ptr_array_unref(self->items); g_object_unref(self->cancel); g_free(self->source); G_OBJECT_CLASS(cwc_attachment_editor_parent_class)->finalize(object); }
static void cwc_attachment_editor_class_init(CwcAttachmentEditorClass *klass) { G_OBJECT_CLASS(klass)->finalize=finalize; }
static void cwc_attachment_editor_init(CwcAttachmentEditor *self) {
  self->writable=TRUE; self->items=g_ptr_array_new_with_free_func(free_row); self->cancel=g_cancellable_new(); gtk_orientable_set_orientation(GTK_ORIENTABLE(self),GTK_ORIENTATION_VERTICAL); gtk_box_set_spacing(GTK_BOX(self),6);
  self->uri=gtk_entry_new(); atk_object_set_name(gtk_widget_get_accessible(self->uri),_("Attachment URI")); gtk_widget_set_name(self->uri,"attachment-uri"); gtk_entry_set_placeholder_text(GTK_ENTRY(self->uri),_("Attachment URI")); gtk_box_pack_start(GTK_BOX(self),self->uri,FALSE,FALSE,0);
  GtkWidget *buttons=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,4); self->link=gtk_button_new_with_label(_("Add link")); gtk_widget_set_name(self->link,"attachment-add-link"); self->file=gtk_button_new_with_label(_("Embed file…")); gtk_widget_set_name(self->file,"attachment-add-file"); gtk_box_pack_start(GTK_BOX(buttons),self->link,FALSE,FALSE,0); gtk_box_pack_start(GTK_BOX(buttons),self->file,FALSE,FALSE,0); gtk_box_pack_start(GTK_BOX(self),buttons,FALSE,FALSE,0); g_signal_connect(self->link,"clicked",G_CALLBACK(link_clicked),self); g_signal_connect(self->file,"clicked",G_CALLBACK(file_clicked),self);
  self->rows=gtk_box_new(GTK_ORIENTATION_VERTICAL,4); gtk_widget_set_name(self->rows,"attachment-list"); GtkWidget *scroll=self->scroll=gtk_scrolled_window_new(NULL,NULL); gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC); gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll),0); gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll),220); gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll),TRUE); gtk_container_add(GTK_CONTAINER(scroll),self->rows); gtk_box_pack_start(GTK_BOX(self),scroll,FALSE,FALSE,0); self->status=gtk_label_new(""); gtk_widget_set_name(self->status,"attachment-status"); gtk_label_set_xalign(GTK_LABEL(self->status),0); gtk_label_set_line_wrap(GTK_LABEL(self->status),TRUE); gtk_label_set_max_width_chars(GTK_LABEL(self->status),55); gtk_box_pack_start(GTK_BOX(self),self->status,FALSE,FALSE,0); g_signal_connect(self,"destroy",G_CALLBACK(destroyed),self);
}
GtkWidget *cwc_attachment_editor_new(void) { return g_object_new(CWC_TYPE_ATTACHMENT_EDITOR,NULL); }
void cwc_attachment_editor_set_component(CwcAttachmentEditor *self,ICalComponent *component) {
  self->generation++; g_cancellable_cancel(self->cancel); g_clear_object(&self->cancel); self->cancel=g_cancellable_new(); self->busy=FALSE;
  for(guint i=0;i<self->items->len;i++) gtk_widget_destroy(((Row *)self->items->pdata[i])->box);
  g_ptr_array_set_size(self->items,0); self->serial=0;
  for(ICalProperty *p=i_cal_component_get_first_property(component,I_CAL_ATTACH_PROPERTY);p;) { add_row(self,p); g_object_unref(p); p=i_cal_component_get_next_property(component,I_CAL_ATTACH_PROPERTY); }
  gtk_label_set_text(GTK_LABEL(self->status),""); controls(self);
}
void cwc_attachment_editor_set_source(CwcAttachmentEditor *self,const gchar *source) { g_free(self->source); self->source=g_strdup(source); }
void cwc_attachment_editor_set_writable(CwcAttachmentEditor *self,gboolean writable) { self->writable=writable; controls(self); }
void cwc_attachment_editor_add_file(CwcAttachmentEditor *self,GFile *file) { start(self,file,NULL,FALSE); }
gboolean cwc_attachment_editor_apply(CwcAttachmentEditor *self,ICalComponent *component,GError **error) {
  if(self->busy) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PENDING,_("Wait for the attachment operation to finish")); return FALSE; }
  cwc_component_remove_properties(component,I_CAL_ATTACH_PROPERTY); for(guint i=0;i<self->items->len;i++) { Row *row=self->items->pdata[i]; g_autoptr(ICalProperty) p=cwc_property_clone(row->property); i_cal_component_add_property(component,p); } return TRUE;
}
