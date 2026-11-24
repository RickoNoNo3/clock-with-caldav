/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/free-busy.h"
#include "backends/free-busy.h"
#include <glib/gi18n-lib.h>
typedef struct { gchar *calendar; GtkTextBuffer *people_buffer; GtkWidget *mode,*start,*end,*identity,*people,*results,*status,*slots,*slot_start,*slot_end,*apply; ICalComponent *opened; GArray *common; CwcFreeBusySelected selected; GCancellable *cancel; gboolean busy,destroyed; } Availability;
typedef struct { gchar *calendar,*identity; gchar **users; gint64 start,end; GWeakRef dialog; } Work;
static void state_free(gpointer data) { Availability *a=data; g_free(a->calendar); g_clear_object(&a->people_buffer); g_clear_object(&a->opened); g_clear_pointer(&a->common,g_array_unref); g_clear_object(&a->cancel); g_free(a); }
static void clear_slots(Availability *a) {
  g_clear_pointer(&a->common,g_array_unref);gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(a->slots));gtk_widget_set_sensitive(a->apply,FALSE);gtk_widget_set_sensitive(a->slots,FALSE);gtk_widget_set_sensitive(a->slot_start,FALSE);gtk_widget_set_sensitive(a->slot_end,FALSE);
}
static void slot_changed(GtkComboBox *combo,Availability *a) {
  gint index=gtk_combo_box_get_active(combo);if(!a->common || index<0 || (guint)index>=a->common->len) return;
  CwcBusyPeriod p=g_array_index(a->common,CwcBusyPeriod,index);g_autoptr(GDateTime) start=g_date_time_new_from_unix_utc(p.start),end=g_date_time_new_from_unix_utc(p.end);g_autofree gchar *from=g_date_time_format_iso8601(start),*to=g_date_time_format_iso8601(end);gtk_entry_set_text(GTK_ENTRY(a->slot_start),from);gtk_entry_set_text(GTK_ENTRY(a->slot_end),to);
}
static void apply_slot(GtkButton *button G_GNUC_UNUSED,Availability *a) {
  if(a->destroyed || a->busy || !a->selected || !a->common) return;
  g_autoptr(GTimeZone) utc=g_time_zone_new_utc();g_autoptr(GDateTime) start=g_date_time_new_from_iso8601(gtk_entry_get_text(GTK_ENTRY(a->slot_start)),utc),end=g_date_time_new_from_iso8601(gtk_entry_get_text(GTK_ENTRY(a->slot_end)),utc);gboolean covered=FALSE;
  if(start && end && g_date_time_to_unix(start)<g_date_time_to_unix(end)) for(guint k=0;k<a->common->len;k++) {CwcBusyPeriod p=g_array_index(a->common,CwcBusyPeriod,k);if(p.start<=g_date_time_to_unix(start) && p.end>=g_date_time_to_unix(end)) covered=TRUE;}
  if(!covered) {gtk_label_set_text(GTK_LABEL(a->status),_("Choose a time range inside one common free period"));return;}
  GtkWidget *dialog=gtk_widget_get_toplevel(a->apply);GtkWindow *parent=gtk_window_get_transient_for(GTK_WINDOW(dialog));g_autoptr(GError) error=NULL;
  if(parent && a->selected(dialog,a->opened,g_date_time_to_unix(start),g_date_time_to_unix(end),GTK_WIDGET(parent),&error)) gtk_widget_destroy(dialog);
  else gtk_label_set_text(GTK_LABEL(a->status),error ? error->message:_("The event draft changed. Close this query and check availability again."));
}
static void work_free(gpointer data) { Work *w=data; g_free(w->calendar); g_free(w->identity); g_strfreev(w->users); g_weak_ref_clear(&w->dialog); g_free(w); }
static void worker(GTask *task,gpointer source G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Work *w=data; g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,&error); g_autoptr(ESource) calendar=registry ? e_source_registry_ref_source(registry,w->calendar):NULL;
  if(registry && !calendar) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Calendar is unavailable"));
  g_autoptr(ECalClient) client=calendar ? cwc_calendar_connect(calendar,cancel,&error):NULL; GPtrArray *results=NULL;
  if(client && w->users) results=cwc_participants_free_busy_as(client,w->identity,(const gchar *const *)w->users,w->start,w->end,cancel,&error);
  else if(client) { CwcFreeBusy *result=cwc_calendar_free_busy(client,w->start,w->end,cancel,&error); if(result) { results=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_free_busy_free); g_ptr_array_add(results,result); } }
  if(results) g_task_return_pointer(task,results,(GDestroyNotify)g_ptr_array_unref); else g_task_return_error(task,g_steal_pointer(&error));
}
static void set_busy(GtkWidget *dialog,Availability *a,gboolean busy) {
  a->busy=busy; GtkWidget *inputs[]={a->mode,a->start,a->end,a->identity,a->people}; for(guint k=0;k<G_N_ELEMENTS(inputs);k++) gtk_widget_set_sensitive(inputs[k],!busy);
  gtk_widget_set_sensitive(a->people,!busy && gtk_combo_box_get_active(GTK_COMBO_BOX(a->mode))==1); gtk_widget_set_sensitive(a->identity,!busy && gtk_combo_box_get_active(GTK_COMBO_BOX(a->mode))==1);
  gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT,!busy); gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog),1001,busy);
}
static void periods(GString *text,GArray *values) {
  const gchar *labels[]={N_("Free"),N_("Tentative"),N_("Busy"),N_("Unavailable"),N_("Busy (server extension)")};
  for(guint k=0;k<values->len;k++) { CwcBusyPeriod p=g_array_index(values,CwcBusyPeriod,k); g_autoptr(GDateTime) start=g_date_time_new_from_unix_utc(p.start),end=g_date_time_new_from_unix_utc(p.end); g_autofree gchar *from=g_date_time_format(start,"%Y-%m-%d %H:%M"),*to=g_date_time_format(end,"%Y-%m-%d %H:%M"); g_string_append_printf(text,"  %s — %s  %s\n",from,to,_(labels[p.kind])); }
}
static void finished(GObject *source G_GNUC_UNUSED,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  GTask *task=G_TASK(result); Work *w=g_task_get_task_data(task); g_autoptr(GtkWidget) dialog=g_weak_ref_get(&w->dialog); g_autoptr(GError) error=NULL; g_autoptr(GPtrArray) results=g_task_propagate_pointer(task,&error); if(!dialog) return;
  Availability *a=g_object_get_data(G_OBJECT(dialog),"availability"); if(a->destroyed) return; set_busy(dialog,a,FALSE);
  if(!results) { gtk_label_set_text(GTK_LABEL(a->status),error->message); return; }
  g_autoptr(GString) text=g_string_new(""); gboolean complete=TRUE;
  for(guint k=0;k<results->len;k++) { CwcFreeBusy *fb=results->pdata[k]; g_string_append_printf(text,"%s\n%s\n",fb->address ?: _("Selected calendar"),fb->complete ? _("Complete availability") : _("Availability unknown or incomplete")); if(fb->message) g_string_append_printf(text,"%s\n",fb->message); periods(text,fb->periods); g_string_append_c(text,'\n'); complete&=fb->complete; }
  if(complete) { g_autoptr(GArray) common=cwc_free_busy_common(results,&error); if(common) { g_autoptr(GString) summary=g_string_new(NULL); g_string_append_printf(summary,"%s\n",_("Common free periods (UTC)")); periods(summary,common); if(!common->len) g_string_append_printf(summary,"%s\n",_("No common free period in this range")); g_string_append_c(summary,'\n'); g_string_prepend(text,summary->str);
    if(a->selected && common->len) {a->common=g_array_ref(common);for(guint k=0;k<common->len;k++) {CwcBusyPeriod p=g_array_index(common,CwcBusyPeriod,k);g_autoptr(GDateTime) start=g_date_time_new_from_unix_utc(p.start),end=g_date_time_new_from_unix_utc(p.end);g_autofree gchar *from=g_date_time_format(start,"%Y-%m-%d %H:%M"),*to=g_date_time_format(end,"%Y-%m-%d %H:%M"),*label=g_strdup_printf("%s — %s",from,to);gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(a->slots),label);}gtk_widget_set_sensitive(a->slots,TRUE);gtk_widget_set_sensitive(a->slot_start,TRUE);gtk_widget_set_sensitive(a->slot_end,TRUE);gtk_combo_box_set_active(GTK_COMBO_BOX(a->slots),0);gtk_widget_set_sensitive(a->apply,TRUE);}
  } }
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(a->results)),text->str,-1); gtk_label_set_text(GTK_LABEL(a->status),complete ? _("Availability loaded. All times are UTC.") : _("Some availability is unknown. Adjust the query or try again."));
}
static void changed(GtkWidget *widget G_GNUC_UNUSED,Availability *a) { if(!a->busy && !a->destroyed) { gtk_widget_set_sensitive(a->people,gtk_combo_box_get_active(GTK_COMBO_BOX(a->mode))==1); gtk_widget_set_sensitive(a->identity,gtk_combo_box_get_active(GTK_COMBO_BOX(a->mode))==1); clear_slots(a); gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(a->results)),"",0); gtk_label_set_text(GTK_LABEL(a->status),_("Query to load availability for these settings")); } }
static gchar **users(Availability *a) {
  GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(a->people)); GtkTextIter from,to; gtk_text_buffer_get_bounds(buffer,&from,&to); g_autofree gchar *text=gtk_text_buffer_get_text(buffer,&from,&to,FALSE); g_auto(GStrv) lines=g_strsplit(text,"\n",-1); GPtrArray *out=g_ptr_array_new_with_free_func(g_free);
  for(guint k=0;lines[k];k++) { gchar *line=g_strstrip(lines[k]); if(*line) g_ptr_array_add(out,g_strdup(line)); } g_ptr_array_add(out,NULL); return (gchar **)g_ptr_array_free(out,FALSE);
}
static void response(GtkDialog *dialog,gint id,Availability *a) {
  if(id==1001) { g_cancellable_cancel(a->cancel); return; }
  if(id!=GTK_RESPONSE_ACCEPT) { gtk_widget_destroy(GTK_WIDGET(dialog)); return; } if(a->busy) return;
  g_autoptr(GTimeZone) utc=g_time_zone_new_utc(); g_autoptr(GDateTime) start=g_date_time_new_from_iso8601(gtk_entry_get_text(GTK_ENTRY(a->start)),utc),end=g_date_time_new_from_iso8601(gtk_entry_get_text(GTK_ENTRY(a->end)),utc);
  if(!start || !end || g_date_time_compare(start,end)>=0) { gtk_label_set_text(GTK_LABEL(a->status),_("Choose a valid free/busy time range")); return; }
  Work *w=g_new0(Work,1); w->calendar=g_strdup(a->calendar); w->identity=g_strdup(gtk_entry_get_text(GTK_ENTRY(a->identity))); w->start=g_date_time_to_unix(start); w->end=g_date_time_to_unix(end); g_weak_ref_init(&w->dialog,dialog);
  if(gtk_combo_box_get_active(GTK_COMBO_BOX(a->mode))==1) w->users=users(a);
  clear_slots(a); g_clear_object(&a->cancel); a->cancel=g_cancellable_new(); set_busy(GTK_WIDGET(dialog),a,TRUE); gtk_label_set_text(GTK_LABEL(a->status),_("Querying availability…")); gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(a->results)),"",0);
  g_autoptr(GTask) task=g_task_new(NULL,a->cancel,finished,NULL); g_task_set_task_data(task,w,work_free); g_task_run_in_thread(task,worker);
}
static void destroyed(GtkWidget *dialog G_GNUC_UNUSED,Availability *a) { a->destroyed=TRUE; g_cancellable_cancel(a->cancel);g_signal_handlers_disconnect_by_data(a->people_buffer,a); }
static GtkWidget *entry(GtkGrid *grid,gint row,const gchar *label,const gchar *name) {
  GtkWidget *input=gtk_entry_new(),*caption=gtk_label_new(label); gtk_widget_set_name(input,name); gtk_widget_set_hexpand(input,TRUE); gtk_label_set_xalign(GTK_LABEL(caption),0); atk_object_set_name(gtk_widget_get_accessible(input),label); gtk_grid_attach(grid,caption,0,row,1,1); gtk_grid_attach(grid,input,1,row,1,1); return input;
}
GtkWidget *cwc_free_busy_open_select(GtkWindow *parent,const gchar *calendar,ICalComponent *component,CwcFreeBusySelected selected) {
  GtkWidget *dialog=gtk_dialog_new_with_buttons(_("Check availability"),parent,GTK_DIALOG_DESTROY_WITH_PARENT,_("Close"),GTK_RESPONSE_CLOSE,_("Cancel query"),1001,_("Query"),GTK_RESPONSE_ACCEPT,NULL); gtk_widget_set_name(dialog,"free-busy-dialog"); gtk_window_set_default_size(GTK_WINDOW(dialog),740,650); gtk_window_set_modal(GTK_WINDOW(dialog),TRUE);
  Availability *a=g_new0(Availability,1); a->calendar=g_strdup(calendar); a->selected=selected; a->opened=cwc_component_clone(component); a->cancel=g_cancellable_new(); g_object_set_data_full(G_OBJECT(dialog),"availability",a,state_free);
  GtkWidget *box=gtk_dialog_get_content_area(GTK_DIALOG(dialog)),*grid=gtk_grid_new(); gtk_container_set_border_width(GTK_CONTAINER(box),12); gtk_grid_set_row_spacing(GTK_GRID(grid),8); gtk_grid_set_column_spacing(GTK_GRID(grid),10); gtk_box_pack_start(GTK_BOX(box),grid,FALSE,FALSE,0);
  a->mode=gtk_combo_box_text_new(); gtk_widget_set_name(a->mode,"free-busy-mode"); gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(a->mode),_("Selected calendar")); gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(a->mode),_("Participants")); gtk_grid_attach(GTK_GRID(grid),gtk_label_new(_("Query")),0,0,1,1); gtk_grid_attach(GTK_GRID(grid),a->mode,1,0,1,1);
  a->start=entry(GTK_GRID(grid),1,_("Start (UTC)"),"free-busy-start"); a->end=entry(GTK_GRID(grid),2,_("End (UTC)"),"free-busy-end");
  a->identity=entry(GTK_GRID(grid),3,_("Your scheduling address"),"free-busy-identity"); gtk_entry_set_placeholder_text(GTK_ENTRY(a->identity),_("Automatic for accounts with one address"));
  g_autoptr(ICalTime) dt=i_cal_component_get_dtstart(component); g_autoptr(GDateTime) begin=dt ? g_date_time_new_utc(i_cal_time_get_year(dt),i_cal_time_get_month(dt),i_cal_time_get_day(dt),0,0,0):NULL; if(!begin) begin=g_date_time_new_now_utc(); g_autoptr(GDateTime) finish=g_date_time_add_days(begin,1); if(!finish) finish=g_date_time_add_seconds(begin,86399); g_autofree gchar *from=g_date_time_format_iso8601(begin),*to=g_date_time_format_iso8601(finish); gtk_entry_set_text(GTK_ENTRY(a->start),from); gtk_entry_set_text(GTK_ENTRY(a->end),to);
  GtkWidget *hint=gtk_label_new(_("Participant email addresses, one per line. Queries use the selected calendar account.")); gtk_label_set_line_wrap(GTK_LABEL(hint),TRUE); gtk_label_set_xalign(GTK_LABEL(hint),0); gtk_label_set_max_width_chars(GTK_LABEL(hint),70); gtk_box_pack_start(GTK_BOX(box),hint,FALSE,FALSE,6);
  a->people=gtk_text_view_new(); gtk_widget_set_name(a->people,"free-busy-people"); gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(a->people),GTK_WRAP_WORD_CHAR); atk_object_set_name(gtk_widget_get_accessible(a->people),_("Participant email addresses")); GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL); gtk_widget_set_size_request(scroll,-1,80); gtk_container_add(GTK_CONTAINER(scroll),a->people); gtk_box_pack_start(GTK_BOX(box),scroll,FALSE,FALSE,0);
  g_autoptr(GString) addresses=g_string_new(NULL); const ICalPropertyKind kinds[]={I_CAL_ORGANIZER_PROPERTY,I_CAL_ATTENDEE_PROPERTY};
  for(guint k=0;k<2;k++) { ICalProperty *person=i_cal_component_get_first_property(component,kinds[k]); while(person) { const gchar *value=k ? i_cal_property_get_attendee(person):i_cal_property_get_organizer(person); if(value) { if(addresses->len) g_string_append_c(addresses,'\n'); g_string_append(addresses,value); } g_object_unref(person); person=i_cal_component_get_next_property(component,kinds[k]); } }
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(a->people)),addresses->str,-1); gtk_combo_box_set_active(GTK_COMBO_BOX(a->mode),addresses->len ? 1:0);
  a->status=gtk_label_new(_("Query to load availability for these settings")); gtk_widget_set_name(a->status,"free-busy-status"); gtk_label_set_line_wrap(GTK_LABEL(a->status),TRUE); gtk_label_set_line_wrap_mode(GTK_LABEL(a->status),PANGO_WRAP_WORD_CHAR); gtk_label_set_max_width_chars(GTK_LABEL(a->status),80); gtk_label_set_xalign(GTK_LABEL(a->status),0); gtk_box_pack_start(GTK_BOX(box),a->status,FALSE,FALSE,8);
  a->results=gtk_text_view_new(); gtk_widget_set_name(a->results,"free-busy-results"); gtk_text_view_set_editable(GTK_TEXT_VIEW(a->results),FALSE); gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(a->results),FALSE); gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(a->results),GTK_WRAP_WORD_CHAR); atk_object_set_name(gtk_widget_get_accessible(a->results),_("Availability results (UTC)")); scroll=gtk_scrolled_window_new(NULL,NULL); gtk_container_add(GTK_CONTAINER(scroll),a->results); gtk_box_pack_start(GTK_BOX(box),scroll,TRUE,TRUE,0);
  GtkWidget *selection=gtk_grid_new();gtk_grid_set_row_spacing(GTK_GRID(selection),6);gtk_grid_set_column_spacing(GTK_GRID(selection),10);gtk_box_pack_start(GTK_BOX(box),selection,FALSE,FALSE,8);
  a->slots=gtk_combo_box_text_new();gtk_widget_set_name(a->slots,"free-busy-slots");gtk_widget_set_hexpand(a->slots,TRUE);atk_object_set_name(gtk_widget_get_accessible(a->slots),_("Common free period (UTC)"));gtk_grid_attach(GTK_GRID(selection),gtk_label_new(_("Common free period (UTC)")),0,0,1,1);gtk_grid_attach(GTK_GRID(selection),a->slots,1,0,1,1);
  a->slot_start=entry(GTK_GRID(selection),1,_("Event start (UTC)"),"free-busy-slot-start");a->slot_end=entry(GTK_GRID(selection),2,_("Event end (UTC)"),"free-busy-slot-end");a->apply=gtk_button_new_with_label(_("Apply time to draft"));gtk_widget_set_name(a->apply,"free-busy-apply");gtk_grid_attach(GTK_GRID(selection),a->apply,1,3,1,1);clear_slots(a);g_signal_connect(a->slots,"changed",G_CALLBACK(slot_changed),a);g_signal_connect(a->apply,"clicked",G_CALLBACK(apply_slot),a);
  gtk_widget_set_no_show_all(selection,!selected);if(selected) gtk_widget_show_all(selection);
  g_signal_connect(a->mode,"changed",G_CALLBACK(changed),a); g_signal_connect(a->start,"changed",G_CALLBACK(changed),a); g_signal_connect(a->end,"changed",G_CALLBACK(changed),a); g_signal_connect(a->identity,"changed",G_CALLBACK(changed),a); a->people_buffer=g_object_ref(gtk_text_view_get_buffer(GTK_TEXT_VIEW(a->people)));g_signal_connect(a->people_buffer,"changed",G_CALLBACK(changed),a);
  g_signal_connect(dialog,"response",G_CALLBACK(response),a); g_signal_connect(dialog,"destroy",G_CALLBACK(destroyed),a); set_busy(dialog,a,FALSE); gtk_widget_show_all(dialog); return dialog;
}

GtkWidget *cwc_free_busy_open(GtkWindow *parent,const gchar *calendar,ICalComponent *component) {return cwc_free_busy_open_select(parent,calendar,component,NULL);}
