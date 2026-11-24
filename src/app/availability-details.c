/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/availability-details.h"
#include <glib/gi18n-lib.h>
typedef struct {
  GtkWidget *dialog,*choices,*remove,*status,*summary,*description,*location,*url,*classification,*busy,*priority,*start,*end,*start_zone,*end_zone,*duration,*rule,*recurrence,*recurrence_zone,*recurrence_range,*dates,*exception;
  ICalComponent *calendar;
  CwcAvailabilityFlags flags;
  gint selected;
  gboolean filling;
} Form;
static void rebuild(Form *,gint);
static const gchar *entry_text(GtkWidget *w) {return gtk_entry_get_text(GTK_ENTRY(w));}
static gchar *description(Form *f) {GtkTextIter a,b;GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(f->description));gtk_text_buffer_get_bounds(buffer,&a,&b);return gtk_text_buffer_get_text(buffer,&a,&b,FALSE);}
static gboolean apply(Form *f,GError **error) {
  g_autofree gchar *body=description(f);
  CwcAvailabilityFields fields={.summary=(gchar *)entry_text(f->summary),.description=body,.location=(gchar *)entry_text(f->location),.url=(gchar *)entry_text(f->url),.classification=(gchar *)entry_text(f->classification),.busy=(gchar *)entry_text(f->busy),.priority=gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(f->priority)),.start=(gchar *)entry_text(f->start),.end=(gchar *)entry_text(f->end),.start_zone=(gchar *)entry_text(f->start_zone),.end_zone=(gchar *)entry_text(f->end_zone),.duration=(gchar *)entry_text(f->duration),.rule=(gchar *)entry_text(f->rule),.recurrence=(gchar *)entry_text(f->recurrence),.recurrence_zone=(gchar *)entry_text(f->recurrence_zone),.recurrence_range=(gchar *)entry_text(f->recurrence_range)};
  ICalComponent *next=cwc_availability_fields_apply(f->calendar,f->selected,&fields,f->flags,error);if(!next) return FALSE;g_object_unref(f->calendar);f->calendar=next;return TRUE;
}
static void populate(Form *f,gint selected) {
  g_autoptr(GError) error=NULL;g_autoptr(CwcAvailabilityFields) fields=cwc_availability_fields_read(f->calendar,selected,f->flags,&error);
  if(!fields) {gtk_label_set_text(GTK_LABEL(f->status),error->message);return;}
  f->selected=selected;
  GtkWidget *widgets[]={f->summary,f->location,f->url,f->classification,f->busy,f->start,f->end,f->start_zone,f->end_zone,f->duration,f->rule,f->recurrence,f->recurrence_zone,f->recurrence_range};
  const gchar *values[]={fields->summary,fields->location,fields->url,fields->classification,fields->busy,fields->start,fields->end,fields->start_zone,fields->end_zone,fields->duration,fields->rule,fields->recurrence,fields->recurrence_zone,fields->recurrence_range};
  for(guint i=0;i<G_N_ELEMENTS(widgets);i++) gtk_entry_set_text(GTK_ENTRY(widgets[i]),values[i] ?: "");
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(f->description)),fields->description ?: "",-1);gtk_spin_button_set_value(GTK_SPIN_BUTTON(f->priority),fields->priority);
  gtk_widget_set_sensitive(f->remove,selected>=0);GtkWidget *recurrence[]={f->dates,f->exception,f->recurrence,f->recurrence_zone,f->recurrence_range};for(guint i=0;i<G_N_ELEMENTS(recurrence);i++) gtk_widget_set_sensitive(recurrence[i],selected>=0);
  gtk_widget_set_sensitive(f->priority,selected<0);gtk_widget_set_sensitive(f->busy,selected<0);gtk_widget_set_sensitive(f->rule,selected>=0);gtk_label_set_text(GTK_LABEL(f->status),"");
}
static void selected(GtkComboBox *combo,Form *f) {
  if(f->filling) return;
  gint index=gtk_combo_box_get_active(combo)-1;g_autoptr(GError) error=NULL;
  if(!apply(f,&error)) {f->filling=TRUE;gtk_combo_box_set_active(combo,f->selected+1);f->filling=FALSE;gtk_label_set_text(GTK_LABEL(f->status),error->message);return;}
  rebuild(f,index);
}
static void rebuild(Form *f,gint active) {
  f->filling=TRUE;gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(f->choices));gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(f->choices),_("Complete availability profile"));
  g_autoptr(ICalComponent) profile=i_cal_component_get_first_component(f->calendar,I_CAL_VAVAILABILITY_COMPONENT);ICalComponent *part=i_cal_component_get_first_component(profile,I_CAL_XAVAILABLE_COMPONENT);guint count=0;
  while(part) {
    g_autoptr(ICalTime) start=i_cal_component_get_dtstart(part);g_autofree gchar *when=g_strdup_printf("%04d-%02d-%02d %02d:%02d",i_cal_time_get_year(start),i_cal_time_get_month(start),i_cal_time_get_day(start),i_cal_time_get_hour(start),i_cal_time_get_minute(start));
    g_autoptr(ICalProperty) recurrence=i_cal_component_get_first_property(part,I_CAL_RECURRENCEID_PROPERTY);g_autofree gchar *rid=recurrence ? i_cal_property_get_value_as_string(recurrence):NULL;const gchar *summary=i_cal_component_get_summary(part);g_autofree gchar *label=g_strdup_printf(_("Available period %u: %s%s%s"),++count,summary && *summary ? summary:when,rid ? " · ":"",rid ?: "");gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(f->choices),label);g_object_unref(part);part=i_cal_component_get_next_component(profile,I_CAL_XAVAILABLE_COMPONENT);
  }
  active=MIN(active,(gint)count-1);gtk_combo_box_set_active(GTK_COMBO_BOX(f->choices),active+1);f->filling=FALSE;populate(f,active);
}
static void add_period(GtkButton *button G_GNUC_UNUSED,Form *f) {
  g_autoptr(GError) error=NULL;gint index=-1;
  if(!apply(f,&error)) {gtk_label_set_text(GTK_LABEL(f->status),error->message);return;}
  ICalComponent *next=cwc_availability_fields_insert(f->calendar,&index,f->flags,&error);
  if(!next) {gtk_label_set_text(GTK_LABEL(f->status),error->message);return;}
  g_object_unref(f->calendar);f->calendar=next;rebuild(f,index);
}
static void remove_period(GtkButton *button G_GNUC_UNUSED,Form *f) {
  if(f->selected<0) return;
  GtkWidget *question=gtk_message_dialog_new(GTK_WINDOW(f->dialog),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,GTK_MESSAGE_QUESTION,GTK_BUTTONS_OK_CANCEL,"%s",_("Remove this available period? Removing a recurring master also removes its exceptions."));g_object_ref_sink(question);gint answer=gtk_dialog_run(GTK_DIALOG(question));gtk_widget_destroy(question);g_object_unref(question);if(answer!=GTK_RESPONSE_OK) return;
  g_autoptr(GError) error=NULL;ICalComponent *next=cwc_availability_fields_remove(f->calendar,f->selected,f->flags,&error);
  if(!next) {gtk_label_set_text(GTK_LABEL(f->status),error->message);return;}
  g_object_unref(f->calendar);f->calendar=next;rebuild(f,f->selected);
}
static GtkWidget *entry(GtkGrid *grid,gint row,const gchar *title,const gchar *name,const gchar *hint) {
  GtkWidget *label=gtk_label_new(title),*input=gtk_entry_new();gtk_label_set_xalign(GTK_LABEL(label),0);gtk_label_set_mnemonic_widget(GTK_LABEL(label),input);gtk_widget_set_name(input,name);gtk_widget_set_hexpand(input,TRUE);if(hint) gtk_entry_set_placeholder_text(GTK_ENTRY(input),hint);gtk_grid_attach(grid,label,0,row,1,1);gtk_grid_attach(grid,input,1,row,1,1);atk_object_set_name(gtk_widget_get_accessible(input),title);return input;
}
typedef struct {GtkWidget *dialog,*rows,*kind,*start,*zone,*end,*duration,*status;ICalComponent *calendar;gint component;CwcAvailabilityFlags flags;gboolean filling;gchar *baseline;gint selected;GPtrArray *values;} Dates;
static const gchar *date_kinds[]={N_("Additional date"),N_("Excluded date"),N_("Additional period with end"),N_("Additional period with duration"),N_("Advanced date value")};
static gchar *date_input(Dates *d) {return g_strdup_printf("%d\n%s\n%s\n%s\n%s",gtk_combo_box_get_active(GTK_COMBO_BOX(d->kind)),entry_text(d->start),entry_text(d->zone),entry_text(d->end),entry_text(d->duration));}
static void date_kind_changed(GtkComboBox *combo,Dates *d) {gint kind=gtk_combo_box_get_active(combo);gtk_widget_set_sensitive(d->end,kind==CWC_AVAIL_PERIOD_END);gtk_widget_set_sensitive(d->duration,kind==CWC_AVAIL_PERIOD_DURATION);}
static void date_selected(GtkComboBox *combo,Dates *d) {
  if(d->filling) return;
  gint row=gtk_combo_box_get_active(combo);if(row<0) return;g_autofree gchar *entered=date_input(d);if(d->baseline && g_strcmp0(entered,d->baseline)) {d->filling=TRUE;gtk_combo_box_set_active(combo,d->selected);d->filling=FALSE;gtk_label_set_text(GTK_LABEL(d->status),_("Add or replace the edited date before applying the list"));return;}d->selected=row;if(!d->values || (guint)row>=d->values->len) return;CwcAvailabilityDate *item=d->values->pdata[row];gtk_combo_box_set_active(GTK_COMBO_BOX(d->kind),MIN(item->kind,CWC_AVAIL_DATE_ADVANCED));gtk_entry_set_text(GTK_ENTRY(d->start),item->start ?: "");gtk_entry_set_text(GTK_ENTRY(d->zone),item->zone ?: "UTC");gtk_entry_set_text(GTK_ENTRY(d->end),item->end ?: "");gtk_entry_set_text(GTK_ENTRY(d->duration),item->duration ?: "");gtk_label_set_text(GTK_LABEL(d->status),item->kind==CWC_AVAIL_DATE_ADVANCED ? item->wire:"");g_free(d->baseline);d->baseline=date_input(d);
}
static void dates_rebuild(Dates *d,gint active) {
  g_autoptr(GError) error=NULL;g_clear_pointer(&d->values,g_ptr_array_unref);d->values=cwc_availability_dates_read(d->calendar,d->component,d->flags,&error);GPtrArray *dates=d->values;if(!dates) {gtk_label_set_text(GTK_LABEL(d->status),error->message);return;}d->filling=TRUE;gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(d->rows));for(guint i=0;i<dates->len;i++) {CwcAvailabilityDate *date=dates->pdata[i];g_autofree gchar *label=g_strdup_printf("%s · %s · %s",_(date_kinds[date->kind]),date->start ?: date->wire,date->zone ?: "UTC");gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d->rows),label);}gtk_combo_box_set_active(GTK_COMBO_BOX(d->rows),dates->len ? (active<0 ? (gint)dates->len-1:MIN(active,(gint)dates->len-1)):-1);d->filling=FALSE;g_clear_pointer(&d->baseline,g_free);date_selected(GTK_COMBO_BOX(d->rows),d);g_free(d->baseline);d->baseline=date_input(d);
}
static void date_change(GtkButton *button,Dates *d) {
  gint row=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button),"date-action"));if(row!=-1) row=gtk_combo_box_get_active(GTK_COMBO_BOX(d->rows));gboolean remove=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button),"date-remove"));
  if((remove || GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button),"date-action"))!=-1) && row<0) {gtk_label_set_text(GTK_LABEL(d->status),_("Select a recurrence date to edit or remove"));return;}
  CwcAvailabilityDate value={.kind=gtk_combo_box_get_active(GTK_COMBO_BOX(d->kind)),.start=(gchar *)entry_text(d->start),.zone=(gchar *)entry_text(d->zone),.end=(gchar *)entry_text(d->end),.duration=(gchar *)entry_text(d->duration)};g_autoptr(GError) error=NULL;ICalComponent *next=cwc_availability_dates_apply(d->calendar,d->component,row,remove ? NULL:&value,d->flags,&error);if(!next) {gtk_label_set_text(GTK_LABEL(d->status),error->message);return;}g_object_unref(d->calendar);d->calendar=next;gtk_label_set_text(GTK_LABEL(d->status),"");dates_rebuild(d,remove ? row:-1);
}
static void dates_clicked(GtkButton *button G_GNUC_UNUSED,Form *f) {
  g_autoptr(GError) error=NULL;if(f->selected<0 || !apply(f,&error)) {if(error) gtk_label_set_text(GTK_LABEL(f->status),error->message);return;}
  Dates d={.calendar=cwc_component_clone(f->calendar),.component=f->selected,.flags=f->flags};d.dialog=gtk_dialog_new_with_buttons(_("Recurrence dates"),GTK_WINDOW(f->dialog),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,_("Cancel"),GTK_RESPONSE_CANCEL,_("Apply to draft"),GTK_RESPONSE_APPLY,NULL);g_object_ref_sink(d.dialog);gtk_widget_set_name(d.dialog,"availability-dates");gtk_window_set_default_size(GTK_WINDOW(d.dialog),760,460);GtkWidget *box=gtk_dialog_get_content_area(GTK_DIALOG(d.dialog));gtk_container_set_border_width(GTK_CONTAINER(box),12);gtk_box_set_spacing(GTK_BOX(box),8);
  d.rows=gtk_combo_box_text_new();gtk_widget_set_name(d.rows,"availability-dates-rows");atk_object_set_name(gtk_widget_get_accessible(d.rows),_("Recurrence dates"));gtk_box_pack_start(GTK_BOX(box),d.rows,FALSE,FALSE,0);GtkWidget *grid_widget=gtk_grid_new();GtkGrid *grid=GTK_GRID(grid_widget);gtk_grid_set_row_spacing(grid,8);gtk_grid_set_column_spacing(grid,12);gtk_box_pack_start(GTK_BOX(box),grid_widget,FALSE,FALSE,0);
  d.kind=gtk_combo_box_text_new();gtk_widget_set_name(d.kind,"availability-dates-kind");for(guint i=0;i<G_N_ELEMENTS(date_kinds);i++) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d.kind),_(date_kinds[i]));gtk_grid_attach(grid,gtk_label_new(_("Date type")),0,0,1,1);gtk_grid_attach(grid,d.kind,1,0,1,1);atk_object_set_name(gtk_widget_get_accessible(d.kind),_("Date type"));
  d.start=entry(grid,1,_("Date and time"),"availability-dates-start","YYYY-MM-DD HH:MM:SS");d.zone=entry(grid,2,_("Time zone"),"availability-dates-zone","UTC");d.end=entry(grid,3,_("End date and time"),"availability-dates-end","YYYY-MM-DD HH:MM:SS");d.duration=entry(grid,4,_("Duration"),"availability-dates-duration","PT1H");GtkWidget *buttons=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6);const gchar *captions[]={N_("Add date"),N_("Replace selected date"),N_("Remove selected date")},*names[]={"availability-dates-add","availability-dates-replace","availability-dates-remove"};for(guint i=0;i<3;i++) {GtkWidget *action=gtk_button_new_with_label(_(captions[i]));gtk_widget_set_name(action,names[i]);g_object_set_data(G_OBJECT(action),"date-action",GINT_TO_POINTER(i==0 ? -1:0));g_object_set_data(G_OBJECT(action),"date-remove",GINT_TO_POINTER(i==2));g_signal_connect(action,"clicked",G_CALLBACK(date_change),&d);gtk_box_pack_start(GTK_BOX(buttons),action,FALSE,FALSE,0);}gtk_box_pack_start(GTK_BOX(box),buttons,FALSE,FALSE,0);
  d.status=gtk_label_new(NULL);gtk_widget_set_name(d.status,"availability-dates-status");gtk_label_set_line_wrap(GTK_LABEL(d.status),TRUE);gtk_label_set_line_wrap_mode(GTK_LABEL(d.status),PANGO_WRAP_WORD_CHAR);gtk_label_set_max_width_chars(GTK_LABEL(d.status),80);gtk_box_pack_start(GTK_BOX(box),d.status,FALSE,FALSE,0);g_signal_connect(d.rows,"changed",G_CALLBACK(date_selected),&d);g_signal_connect(d.kind,"changed",G_CALLBACK(date_kind_changed),&d);gtk_combo_box_set_active(GTK_COMBO_BOX(d.kind),0);gtk_entry_set_text(GTK_ENTRY(d.zone),"UTC");dates_rebuild(&d,0);gtk_widget_show_all(d.dialog);
  while(gtk_dialog_run(GTK_DIALOG(d.dialog))==GTK_RESPONSE_APPLY) {g_autofree gchar *current=date_input(&d);if(g_strcmp0(current,d.baseline)) {gtk_label_set_text(GTK_LABEL(d.status),_("Add or replace the edited date before applying the list"));continue;}g_set_object(&f->calendar,d.calendar);rebuild(f,f->selected);break;}gtk_widget_destroy(d.dialog);g_object_unref(d.dialog);g_object_unref(d.calendar);g_free(d.baseline);g_clear_pointer(&d.values,g_ptr_array_unref);
}
static void exception_clicked(GtkButton *button G_GNUC_UNUSED,Form *f) {
  g_autoptr(GError) error=NULL;if(f->selected<0 || !apply(f,&error)) {if(error) gtk_label_set_text(GTK_LABEL(f->status),error->message);return;}g_autoptr(CwcAvailabilityFields) fields=cwc_availability_fields_read(f->calendar,f->selected,f->flags,&error);if(!fields) return;
  GtkWidget *dialog=gtk_dialog_new_with_buttons(_("Add recurrence exception"),GTK_WINDOW(f->dialog),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,_("Cancel"),GTK_RESPONSE_CANCEL,_("Add exception"),GTK_RESPONSE_APPLY,NULL);g_object_ref_sink(dialog);gtk_widget_set_name(dialog,"availability-exception");GtkWidget *grid_widget=gtk_grid_new();GtkGrid *grid=GTK_GRID(grid_widget);gtk_container_set_border_width(GTK_CONTAINER(grid),12);gtk_grid_set_row_spacing(grid,8);gtk_grid_set_column_spacing(grid,12);gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))),grid_widget,TRUE,TRUE,0);GtkWidget *when=entry(grid,0,_("Original occurrence date and time"),"availability-exception-date","YYYY-MM-DD HH:MM:SS"),*zone=entry(grid,1,_("Time zone"),"availability-exception-zone","UTC"),*range=entry(grid,2,_("Recurrence range"),"availability-exception-range","THISANDFUTURE"),*status=gtk_label_new(NULL);gtk_label_set_line_wrap(GTK_LABEL(status),TRUE);gtk_label_set_max_width_chars(GTK_LABEL(status),70);gtk_grid_attach(grid,status,0,3,2,1);gtk_widget_set_name(status,"availability-exception-status");gtk_entry_set_text(GTK_ENTRY(when),fields->start);gtk_entry_set_text(GTK_ENTRY(zone),fields->start_zone);gtk_widget_show_all(dialog);
  while(gtk_dialog_run(GTK_DIALOG(dialog))==GTK_RESPONSE_APPLY) {g_clear_error(&error);gint index=-1;g_autoptr(ICalComponent) next=cwc_availability_exception_insert(f->calendar,f->selected,entry_text(when),entry_text(zone),entry_text(range),&index,f->flags,&error);if(next) {g_set_object(&f->calendar,next);rebuild(f,index);break;}gtk_label_set_text(GTK_LABEL(status),error->message);}gtk_widget_destroy(dialog);g_object_unref(dialog);
}
gchar *cwc_availability_details_edit(GtkWindow *parent,const gchar *wire,CwcAvailabilityFlags flags,GError **error) {
  Form f={.flags=flags,.selected=-1};f.calendar=i_cal_component_new_from_string(wire ?: "");
  if(!cwc_availability_validate(f.calendar,flags | CWC_AVAILABILITY_SINGLE,error)) {g_clear_object(&f.calendar);return NULL;}
  f.dialog=gtk_dialog_new_with_buttons(_("Edit availability details"),parent,GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,_("Cancel"),GTK_RESPONSE_CANCEL,_("Apply to draft"),GTK_RESPONSE_APPLY,NULL);g_object_ref_sink(f.dialog);gtk_widget_set_name(f.dialog,"availability-details");gtk_window_set_default_size(GTK_WINDOW(f.dialog),760,720);
  GtkWidget *content=gtk_dialog_get_content_area(GTK_DIALOG(f.dialog));gtk_container_set_border_width(GTK_CONTAINER(content),12);gtk_box_set_spacing(GTK_BOX(content),8);
  f.choices=gtk_combo_box_text_new();gtk_widget_set_name(f.choices,"availability-details-component");atk_object_set_name(gtk_widget_get_accessible(f.choices),_("Availability component"));
  GtkWidget *periods=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6),*add=gtk_button_new_with_label(_("Add available period"));gtk_widget_set_name(add,"availability-details-add");f.remove=gtk_button_new_with_label(_("Remove available period"));gtk_widget_set_name(f.remove,"availability-details-remove");gtk_box_pack_start(GTK_BOX(periods),add,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(periods),f.remove,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(content),periods,FALSE,FALSE,0);g_signal_connect(add,"clicked",G_CALLBACK(add_period),&f);g_signal_connect(f.remove,"clicked",G_CALLBACK(remove_period),&f);
  gtk_box_pack_start(GTK_BOX(content),f.choices,FALSE,FALSE,0);
  GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL),*grid_widget=gtk_grid_new();GtkGrid *grid=GTK_GRID(grid_widget);gtk_grid_set_row_spacing(grid,8);gtk_grid_set_column_spacing(grid,12);gtk_container_set_border_width(GTK_CONTAINER(grid),6);gtk_container_add(GTK_CONTAINER(scroll),grid_widget);gtk_box_pack_start(GTK_BOX(content),scroll,TRUE,TRUE,0);
  f.summary=entry(grid,0,_("Title"),"availability-details-title",NULL);f.location=entry(grid,1,_("Location"),"availability-details-location",NULL);f.url=entry(grid,2,_("URL"),"availability-details-url",NULL);f.classification=entry(grid,3,_("Classification"),"availability-details-class",_("PUBLIC, PRIVATE or CONFIDENTIAL"));
  f.start=entry(grid,4,_("Start date and time"),"availability-details-start","YYYY-MM-DD HH:MM:SS");f.start_zone=entry(grid,5,_("Start time zone"),"availability-details-start-zone","UTC");f.end=entry(grid,6,_("End date and time"),"availability-details-end","YYYY-MM-DD HH:MM:SS");f.end_zone=entry(grid,7,_("End time zone"),"availability-details-end-zone","UTC");f.duration=entry(grid,8,_("Duration (instead of end)"),"availability-details-duration","PT8H");f.rule=entry(grid,9,_("Recurrence rule"),"availability-details-rule","FREQ=WEEKLY;BYDAY=MO,TU,WE,TH,FR");f.busy=entry(grid,10,_("Busy type"),"availability-details-busy","BUSY-UNAVAILABLE");
  GtkWidget *label=gtk_label_new(_("Priority (0–9)"));gtk_label_set_xalign(GTK_LABEL(label),0);f.priority=gtk_spin_button_new_with_range(0,9,1);gtk_widget_set_name(f.priority,"availability-details-priority");atk_object_set_name(gtk_widget_get_accessible(f.priority),_("Priority (0–9)"));gtk_grid_attach(grid,label,0,11,1,1);gtk_grid_attach(grid,f.priority,1,11,1,1);
  label=gtk_label_new(_("Description"));gtk_label_set_xalign(GTK_LABEL(label),0);gtk_grid_attach(grid,label,0,12,1,1);GtkWidget *body=gtk_scrolled_window_new(NULL,NULL);gtk_widget_set_size_request(body,-1,110);f.description=gtk_text_view_new();gtk_widget_set_name(f.description,"availability-details-description");atk_object_set_name(gtk_widget_get_accessible(f.description),_("Description"));gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(f.description),GTK_WRAP_WORD_CHAR);gtk_container_add(GTK_CONTAINER(body),f.description);gtk_grid_attach(grid,body,1,12,1,1);
  f.recurrence=entry(grid,13,_("Original occurrence date and time"),"availability-details-recurrence","YYYY-MM-DD HH:MM:SS");f.recurrence_zone=entry(grid,14,_("Recurrence identifier time zone"),"availability-details-recurrence-zone","UTC");f.recurrence_range=entry(grid,15,_("Recurrence range"),"availability-details-recurrence-range","THISANDFUTURE");f.dates=gtk_button_new_with_label(_("Recurrence dates…"));gtk_widget_set_name(f.dates,"availability-details-dates");gtk_grid_attach(grid,f.dates,1,16,1,1);g_signal_connect(f.dates,"clicked",G_CALLBACK(dates_clicked),&f);f.exception=gtk_button_new_with_label(_("Add recurrence exception…"));gtk_widget_set_name(f.exception,"availability-details-exception");gtk_box_pack_start(GTK_BOX(periods),f.exception,FALSE,FALSE,0);g_signal_connect(f.exception,"clicked",G_CALLBACK(exception_clicked),&f);
  f.status=gtk_label_new(NULL);gtk_widget_set_name(f.status,"availability-details-status");gtk_label_set_xalign(GTK_LABEL(f.status),0);gtk_label_set_line_wrap(GTK_LABEL(f.status),TRUE);gtk_box_pack_start(GTK_BOX(content),f.status,FALSE,FALSE,0);rebuild(&f,-1);g_signal_connect(f.choices,"changed",G_CALLBACK(selected),&f);gtk_widget_show_all(f.dialog);
  gchar *result=NULL;
  while(gtk_dialog_run(GTK_DIALOG(f.dialog))==GTK_RESPONSE_APPLY) {g_autoptr(GError) problem=NULL;if(apply(&f,&problem)) {result=cwc_component_serialize(f.calendar);break;}gtk_label_set_text(GTK_LABEL(f.status),problem->message);}
  gtk_widget_destroy(f.dialog);g_object_unref(f.dialog);g_object_unref(f.calendar);return result;
}
