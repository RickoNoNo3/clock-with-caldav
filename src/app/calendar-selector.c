/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/calendar-selector.h"
#include "i18n.h"
struct _CwcCalendarSelector {
  GtkMenuButton parent;
  GtkWidget *popover,*list,*scroll,*error,*heading,*accounts;
  CwcSnapshot *snapshot;
  GCancellable *cancel;
  gboolean destroyed;
};
G_DEFINE_TYPE(CwcCalendarSelector,cwc_calendar_selector,GTK_TYPE_MENU_BUTTON)
typedef struct {GWeakRef selector;GtkWidget *button;gchar *uid;gboolean selected,previous;} Selection;
static void selection_free(gpointer data) {
  Selection *work=data;g_weak_ref_clear(&work->selector);g_object_unref(work->button);g_free(work->uid);g_free(work);
}
static void save_selection(GTask *task,gpointer object G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Selection *work=data;g_autoptr(GError) error=NULL;
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,&error);
  g_autoptr(ESource) source=registry ? e_source_registry_ref_source(registry,work->uid):NULL;
  if(registry && (!source || !e_source_has_extension(source,E_SOURCE_EXTENSION_CALENDAR) || !e_source_registry_check_enabled(registry,source)))
    g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("The calendar is no longer available"));
  if(!error) {
    ESourceSelectable *selectable=e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR);
    e_source_selectable_set_selected(selectable,work->selected);
    e_source_write_sync(source,cancel,&error);
  }
  if(error) g_task_return_error(task,g_steal_pointer(&error));else g_task_return_boolean(task,TRUE);
}
static void toggled(GtkToggleButton *,CwcCalendarSelector *);
static void saved(GObject *object G_GNUC_UNUSED,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  GTask *task=G_TASK(result);Selection *work=g_task_get_task_data(task);
  g_autoptr(GError) error=NULL;gboolean success=g_task_propagate_boolean(task,&error);
  g_autoptr(CwcCalendarSelector) self=g_weak_ref_get(&work->selector);
  if(!self || self->destroyed) return;
  g_clear_object(&self->cancel);
  if(!success) {
    g_signal_handlers_block_by_func(work->button,toggled,self);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(work->button),work->previous);
    g_signal_handlers_unblock_by_func(work->button,toggled,self);
    gtk_label_set_text(GTK_LABEL(self->error),error->message);gtk_widget_show(self->error);
  } else {
    CwcCalendar *calendar=cwc_snapshot_calendar(self->snapshot,work->uid);if(calendar) calendar->selected=work->selected;
    g_object_set_data(G_OBJECT(work->button),"calendar-selected",GINT_TO_POINTER(work->selected));
  }
  gtk_widget_set_sensitive(self->list,TRUE);
  /* Reload on either outcome so concurrent source removal or external changes
   * are reflected by the owner without replacing an active popover row. */
  g_signal_emit_by_name(self,"selection-changed");
}
static void toggled(GtkToggleButton *button,CwcCalendarSelector *self) {
  if(self->cancel || self->destroyed) return;
  Selection *work=g_new0(Selection,1);g_weak_ref_init(&work->selector,self);work->button=g_object_ref(GTK_WIDGET(button));
  work->uid=g_strdup(g_object_get_data(G_OBJECT(button),"calendar-uid"));work->selected=gtk_toggle_button_get_active(button);
  work->previous=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button),"calendar-selected"));
  gtk_widget_hide(self->error);gtk_widget_set_sensitive(self->list,FALSE);
  self->cancel=g_cancellable_new();GTask *task=g_task_new(NULL,self->cancel,saved,NULL);g_task_set_task_data(task,work,selection_free);g_task_run_in_thread(task,save_selection);g_object_unref(task);
}
static gboolean draw_color(GtkWidget *widget,cairo_t *cr,gpointer data) {
  GdkRGBA *color=data;gdk_cairo_set_source_rgba(cr,color);cairo_rectangle(cr,0,0,gtk_widget_get_allocated_width(widget),gtk_widget_get_allocated_height(widget));cairo_fill(cr);return FALSE;
}
static void remove_row(GtkWidget *widget,gpointer data G_GNUC_UNUSED) {gtk_widget_destroy(widget);}
static void shown(GtkWidget *popover,CwcCalendarSelector *self) {
  /* Keep the same rows through asynchronous snapshots and source notifications.
   * Reopening takes the newest committed snapshot. */
  if(!self->cancel) {
    gtk_container_foreach(GTK_CONTAINER(self->list),remove_row,NULL);
    for(guint i=0;self->snapshot && i<self->snapshot->calendars->len;i++) {
      CwcCalendar *calendar=self->snapshot->calendars->pdata[i];GtkWidget *button=gtk_check_button_new(),*row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6),*label=gtk_label_new(calendar->name),*swatch=gtk_drawing_area_new();
      GdkRGBA *color=g_new(GdkRGBA,1);if(!gdk_rgba_parse(color,calendar->color ?: "")) gdk_rgba_parse(color,"#3584e4");
      g_object_set_data_full(G_OBJECT(swatch),"calendar-color",color,g_free);g_signal_connect(swatch,"draw",G_CALLBACK(draw_color),color);gtk_widget_set_size_request(swatch,12,12);gtk_widget_set_valign(swatch,GTK_ALIGN_CENTER);
      gtk_box_pack_start(GTK_BOX(row),swatch,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(row),label,TRUE,TRUE,0);gtk_container_add(GTK_CONTAINER(button),row);
      atk_object_set_name(gtk_widget_get_accessible(button),calendar->name);gtk_label_set_xalign(GTK_LABEL(label),0);
      gtk_widget_set_name(button,"calendar-selection-item");gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(button),calendar->selected);
      g_object_set_data_full(G_OBJECT(button),"calendar-uid",g_strdup(calendar->uid),g_free);g_object_set_data(G_OBJECT(button),"calendar-selected",GINT_TO_POINTER(calendar->selected));
      gtk_label_set_ellipsize(GTK_LABEL(label),PANGO_ELLIPSIZE_END);gtk_widget_set_tooltip_text(button,calendar->name);
      g_signal_connect(button,"toggled",G_CALLBACK(toggled),self);gtk_box_pack_start(GTK_BOX(self->list),button,FALSE,FALSE,0);
    }
    if(!self->snapshot || !self->snapshot->calendars->len) gtk_box_pack_start(GTK_BOX(self->list),gtk_label_new(self->snapshot ? _("No calendars available") : _("Loading calendars…")),FALSE,FALSE,0);
    gtk_widget_show_all(self->list);
  }
  GtkWidget *window=gtk_widget_get_toplevel(GTK_WIDGET(self));
  gint height=gtk_widget_get_allocated_height(window),fixed=0;
  gtk_widget_set_size_request(self->scroll,MAX(1,MIN(320,gtk_widget_get_allocated_width(window)-64)),-1);
  GtkWidget *box=gtk_bin_get_child(GTK_BIN(popover));GList *children=gtk_container_get_children(GTK_CONTAINER(box));
  for(GList *it=children;it;it=it->next) if(it->data!=self->scroll && gtk_widget_get_visible(it->data)) {gint minimum=0;gtk_widget_get_preferred_height(it->data,&minimum,NULL);fixed+=minimum+6;}
  g_list_free(children);gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(self->scroll),MAX(1,MIN(360,height-fixed-100)));
}
static void manage(GtkButton *button G_GNUC_UNUSED,CwcCalendarSelector *self) {gtk_popover_popdown(GTK_POPOVER(self->popover));g_signal_emit_by_name(self,"manage-accounts");}
void cwc_calendar_selector_set_snapshot(CwcCalendarSelector *self,const CwcSnapshot *snapshot) {
  g_clear_pointer(&self->snapshot,cwc_snapshot_free);self->snapshot=cwc_snapshot_copy_calendars(snapshot);
}
static void destroyed(GtkWidget *widget) {
  CwcCalendarSelector *self=CWC_CALENDAR_SELECTOR(widget);self->destroyed=TRUE;if(self->cancel) g_cancellable_cancel(self->cancel);
  GTK_WIDGET_CLASS(cwc_calendar_selector_parent_class)->destroy(widget);
}
static void finalize(GObject *object) {
  CwcCalendarSelector *self=CWC_CALENDAR_SELECTOR(object);g_clear_pointer(&self->snapshot,cwc_snapshot_free);g_clear_object(&self->cancel);
  G_OBJECT_CLASS(cwc_calendar_selector_parent_class)->finalize(object);
}
static void cwc_calendar_selector_class_init(CwcCalendarSelectorClass *klass) {
  GTK_WIDGET_CLASS(klass)->destroy=destroyed;G_OBJECT_CLASS(klass)->finalize=finalize;
  g_signal_new("selection-changed",G_TYPE_FROM_CLASS(klass),G_SIGNAL_RUN_LAST,0,NULL,NULL,NULL,G_TYPE_NONE,0);
  g_signal_new("manage-accounts",G_TYPE_FROM_CLASS(klass),G_SIGNAL_RUN_LAST,0,NULL,NULL,NULL,G_TYPE_NONE,0);
}
static void cwc_calendar_selector_init(CwcCalendarSelector *self) {
  gtk_widget_set_name(GTK_WIDGET(self),"calendar-selection");gtk_button_set_image(GTK_BUTTON(self),gtk_image_new_from_icon_name("x-office-calendar-symbolic",GTK_ICON_SIZE_BUTTON));
  gtk_widget_set_tooltip_text(GTK_WIDGET(self),_("Calendars"));atk_object_set_name(gtk_widget_get_accessible(GTK_WIDGET(self)),_("Calendars"));
  self->popover=gtk_popover_new(GTK_WIDGET(self));GtkWidget *box=gtk_box_new(GTK_ORIENTATION_VERTICAL,6);gtk_container_set_border_width(GTK_CONTAINER(box),12);
  GtkWidget *heading=self->heading=gtk_label_new(_("Visible calendars"));gtk_label_set_xalign(GTK_LABEL(heading),0);gtk_box_pack_start(GTK_BOX(box),heading,FALSE,FALSE,0);
  self->scroll=gtk_scrolled_window_new(NULL,NULL);gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(self->scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(self->scroll),220);gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(self->scroll),TRUE);
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(self->scroll),360);self->list=gtk_box_new(GTK_ORIENTATION_VERTICAL,2);gtk_widget_set_name(self->list,"calendar-selection-list");
  gtk_container_add(GTK_CONTAINER(self->scroll),self->list);gtk_box_pack_start(GTK_BOX(box),self->scroll,TRUE,TRUE,0);
  self->error=gtk_label_new(NULL);gtk_widget_set_name(self->error,"calendar-selection-error");gtk_label_set_line_wrap(GTK_LABEL(self->error),TRUE);gtk_label_set_max_width_chars(GTK_LABEL(self->error),32);gtk_box_pack_start(GTK_BOX(box),self->error,FALSE,FALSE,0);
  gtk_widget_set_no_show_all(self->error,TRUE);
  GtkWidget *accounts=self->accounts=gtk_button_new_with_label(_("Accounts"));gtk_widget_set_name(accounts,"calendar-selection-accounts");g_signal_connect(accounts,"clicked",G_CALLBACK(manage),self);gtk_box_pack_start(GTK_BOX(box),accounts,FALSE,FALSE,0);
  gtk_container_add(GTK_CONTAINER(self->popover),box);gtk_widget_show_all(box);gtk_menu_button_set_popover(GTK_MENU_BUTTON(self),self->popover);g_signal_connect(self->popover,"show",G_CALLBACK(shown),self);
}
GtkWidget *cwc_calendar_selector_new(void) {return g_object_new(CWC_TYPE_CALENDAR_SELECTOR,NULL);}

void cwc_calendar_selector_language_changed(CwcCalendarSelector *self) {
  gtk_widget_set_tooltip_text(GTK_WIDGET(self),_("Calendars"));atk_object_set_name(gtk_widget_get_accessible(GTK_WIDGET(self)),_("Calendars"));
  gtk_label_set_text(GTK_LABEL(self->heading),_("Visible calendars"));gtk_button_set_label(GTK_BUTTON(self->accounts),_("Accounts"));
}
