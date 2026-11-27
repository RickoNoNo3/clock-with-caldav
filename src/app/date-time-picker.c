/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/date-calendar.h"
#include "app/date-time-picker.h"
#include "i18n.h"
#include <stdio.h>

typedef struct {
  GtkWidget *entry, *popover, *calendar, *time, *clock[3];
  gboolean date_only;
  gint hour, minute, second;
} Picker;

static void name_widget(GtkWidget *widget, Picker *self, const gchar *suffix) {
  g_autofree gchar *name=g_strconcat(gtk_widget_get_name(self->entry),suffix,NULL);
  gtk_widget_set_name(widget,name);
}
static void apply(GtkButton *button G_GNUC_UNUSED, Picker *self) {
  if(!gtk_widget_is_sensitive(self->entry) || !gtk_editable_get_editable(GTK_EDITABLE(self->entry))) return;
  guint y,m,d;cwc_date_calendar_get_date(CWC_DATE_CALENDAR(self->calendar),&y,&m,&d);
  for(guint i=0;i<3;i++) gtk_spin_button_update(GTK_SPIN_BUTTON(self->clock[i]));
  self->hour=gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(self->clock[0]));
  self->minute=gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(self->clock[1]));
  self->second=gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(self->clock[2]));
  g_autofree gchar *text=self->date_only ? g_strdup_printf("%04u-%02u-%02u",y,m+1,d):
    g_strdup_printf("%04u-%02u-%02u %02d:%02d:%02d",y,m+1,d,self->hour,self->minute,self->second);
  gtk_entry_set_text(GTK_ENTRY(self->entry),text);
  gtk_popover_popdown(GTK_POPOVER(self->popover));gtk_widget_grab_focus(self->entry);
}
static void cancel(GtkButton *button G_GNUC_UNUSED, Picker *self) {
  gtk_popover_popdown(GTK_POPOVER(self->popover));gtk_widget_grab_focus(self->entry);
}
static gboolean padded_clock(GtkSpinButton *spin) {
  g_autofree gchar *text=g_strdup_printf("%02d",gtk_spin_button_get_value_as_int(spin));
  gtk_entry_set_text(GTK_ENTRY(spin),text);return TRUE;
}
static gboolean accept_key(GtkWidget *widget G_GNUC_UNUSED,GdkEventKey *event,Picker *self) {
  if(event->keyval==GDK_KEY_Return || event->keyval==GDK_KEY_KP_Enter) {apply(NULL,self);return TRUE;}
  return FALSE;
}
static void show(Picker *self) {
  if(!gtk_widget_is_sensitive(self->entry) || !gtk_editable_get_editable(GTK_EDITABLE(self->entry))) return;
  gint y=0,m=0,d=0,h=self->hour,min=self->minute,s=self->second;
  gint fields=sscanf(gtk_entry_get_text(GTK_ENTRY(self->entry)),"%d-%d-%d %d:%d:%d",&y,&m,&d,&h,&min,&s);
  if(fields<3 || !g_date_valid_dmy(d,m,y)) {
    g_autoptr(GDateTime) now=g_date_time_new_now_local();
    y=g_date_time_get_year(now);m=g_date_time_get_month(now);d=g_date_time_get_day_of_month(now);
  }
  if(fields>=5) {self->hour=CLAMP(h,0,23);self->minute=CLAMP(min,0,59);self->second=fields>=6 ? CLAMP(s,0,59):0;}
  cwc_date_calendar_select_month(CWC_DATE_CALENDAR(self->calendar),m-1,y);cwc_date_calendar_select_day(CWC_DATE_CALENDAR(self->calendar),d);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(self->clock[0]),self->hour);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(self->clock[1]),self->minute);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(self->clock[2]),self->second);
  gtk_popover_popup(GTK_POPOVER(self->popover));gtk_widget_grab_focus(self->calendar);
}
static void icon_pressed(GtkEntry *entry G_GNUC_UNUSED,GtkEntryIconPosition position,GdkEvent *event G_GNUC_UNUSED,Picker *self) {
  if(position==GTK_ENTRY_ICON_SECONDARY) show(self);
}
static gboolean entry_key(GtkWidget *entry G_GNUC_UNUSED,GdkEventKey *event,Picker *self) {
  if((event->state&GDK_MOD1_MASK) && (event->keyval==GDK_KEY_Down || event->keyval==GDK_KEY_KP_Down)) {show(self);return TRUE;}
  return FALSE;
}
static void owner_closed(GtkWidget *owner G_GNUC_UNUSED,GtkWidget *entry) {
  Picker *self=g_object_get_data(G_OBJECT(entry),"date-time-picker");
  if(self) gtk_widget_hide(self->popover);
}
static void owner_changed(GtkWidget *entry,GtkWidget *previous,gpointer data G_GNUC_UNUSED) {
  if(GTK_IS_WINDOW(previous)) g_signal_handlers_disconnect_by_func(previous,owner_closed,entry);
  GtkWidget *owner=gtk_widget_get_toplevel(entry);
  if(GTK_IS_WINDOW(owner)) {
    /* Release the popover grab while the dialog's focus/default widgets live. */
    g_signal_connect_object(owner,"unmap",G_CALLBACK(owner_closed),entry,0);
    g_signal_connect_object(owner,"destroy",G_CALLBACK(owner_closed),entry,0);
  }
}
void cwc_date_time_picker_attach(GtkWidget *entry,const gchar *caption) {
  Picker *self=g_new0(Picker,1);self->entry=entry;self->hour=9;
  g_object_set_data_full(G_OBJECT(entry),"date-time-picker",self,g_free);
  gtk_entry_set_icon_from_icon_name(GTK_ENTRY(entry),GTK_ENTRY_ICON_SECONDARY,"x-office-calendar-symbolic");
  gtk_entry_set_icon_activatable(GTK_ENTRY(entry),GTK_ENTRY_ICON_SECONDARY,TRUE);
  gtk_entry_set_icon_tooltip_text(GTK_ENTRY(entry),GTK_ENTRY_ICON_SECONDARY,_("Choose date and time (Alt+Down)"));
  self->popover=gtk_popover_new(entry);name_widget(self->popover,self,"-picker");
  g_object_set_data(G_OBJECT(entry),"date-time-popover",self->popover);
  atk_object_set_name(gtk_widget_get_accessible(self->popover),caption);
  GtkWidget *box=gtk_box_new(GTK_ORIENTATION_VERTICAL,12);gtk_container_set_border_width(GTK_CONTAINER(box),12);
  self->calendar=cwc_date_calendar_new();name_widget(self->calendar,self,"-calendar");
  atk_object_set_name(gtk_widget_get_accessible(self->calendar),_("Date"));
  gtk_box_pack_start(GTK_BOX(box),self->calendar,FALSE,FALSE,0);
  self->time=gtk_grid_new();name_widget(self->time,self,"-time");gtk_grid_set_column_spacing(GTK_GRID(self->time),8);gtk_grid_set_row_spacing(GTK_GRID(self->time),4);
  gtk_widget_set_halign(self->time,GTK_ALIGN_CENTER);
  const gchar *labels[]={_("Hours"),_("Minutes"),_("Seconds")},*suffixes[]={"-hour","-minute","-second"};
  for(guint i=0;i<3;i++) {
    GtkWidget *spin=gtk_spin_button_new_with_range(0,i ? 59:23,1),*label=gtk_label_new(labels[i]);self->clock[i]=spin;
    name_widget(spin,self,suffixes[i]);gtk_spin_button_set_wrap(GTK_SPIN_BUTTON(spin),TRUE);gtk_spin_button_set_numeric(GTK_SPIN_BUTTON(spin),TRUE);
    gtk_spin_button_set_update_policy(GTK_SPIN_BUTTON(spin),GTK_UPDATE_IF_VALID);gtk_entry_set_width_chars(GTK_ENTRY(spin),2);gtk_entry_set_max_width_chars(GTK_ENTRY(spin),2);
    gtk_entry_set_input_purpose(GTK_ENTRY(spin),GTK_INPUT_PURPOSE_DIGITS);gtk_entry_set_activates_default(GTK_ENTRY(spin),FALSE);
    gtk_label_set_mnemonic_widget(GTK_LABEL(label),spin);atk_object_set_name(gtk_widget_get_accessible(spin),labels[i]);
    g_signal_connect(spin,"output",G_CALLBACK(padded_clock),NULL);g_signal_connect(spin,"key-press-event",G_CALLBACK(accept_key),self);
    gtk_grid_attach(GTK_GRID(self->time),label,i,0,1,1);gtk_grid_attach(GTK_GRID(self->time),spin,i,1,1,1);
  }
  gtk_box_pack_start(GTK_BOX(box),self->time,FALSE,FALSE,0);
  GtkWidget *actions=gtk_button_box_new(GTK_ORIENTATION_HORIZONTAL),*close=gtk_button_new_with_label(_("Cancel")),*use=gtk_button_new_with_label(_("Apply"));
  gtk_button_box_set_layout(GTK_BUTTON_BOX(actions),GTK_BUTTONBOX_END);gtk_box_set_spacing(GTK_BOX(actions),6);
  gtk_style_context_add_class(gtk_widget_get_style_context(use),"suggested-action");name_widget(use,self,"-pick");name_widget(close,self,"-pick-cancel");
  gtk_container_add(GTK_CONTAINER(actions),close);gtk_container_add(GTK_CONTAINER(actions),use);gtk_box_pack_start(GTK_BOX(box),actions,FALSE,FALSE,0);
  gtk_container_add(GTK_CONTAINER(self->popover),box);gtk_widget_show_all(box);gtk_widget_set_no_show_all(self->time,TRUE);
  g_signal_connect(close,"clicked",G_CALLBACK(cancel),self);g_signal_connect(use,"clicked",G_CALLBACK(apply),self);
  g_signal_connect(self->calendar,"key-press-event",G_CALLBACK(accept_key),self);
  g_signal_connect(entry,"hierarchy-changed",G_CALLBACK(owner_changed),NULL);owner_changed(entry,NULL,NULL);
  g_signal_connect(entry,"icon-press",G_CALLBACK(icon_pressed),self);g_signal_connect(entry,"key-press-event",G_CALLBACK(entry_key),self);
}
void cwc_date_time_picker_set_date_only(GtkWidget *entry,gboolean date_only) {
  Picker *self=g_object_get_data(G_OBJECT(entry),"date-time-picker");g_return_if_fail(self);
  self->date_only=date_only;gtk_widget_set_visible(self->time,!date_only);
  gtk_entry_set_icon_tooltip_text(GTK_ENTRY(entry),GTK_ENTRY_ICON_SECONDARY,date_only ? _("Choose a date"):_("Choose date and time (Alt+Down)"));
}
void cwc_date_time_picker_set_writable(GtkWidget *entry,gboolean writable) {
  gtk_editable_set_editable(GTK_EDITABLE(entry),writable);gtk_entry_set_icon_sensitive(GTK_ENTRY(entry),GTK_ENTRY_ICON_SECONDARY,writable);
}
