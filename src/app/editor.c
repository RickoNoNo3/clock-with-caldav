/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/people.h"
#include "app/managed-attachments.h"
#include "app/editor.h"
#include "app/date-time-picker.h"
#include "app/availability-review.h"
#include "app/export.h"
#include "app/transfer.h"
#include "app/import.h"
#include "app/alarm-editor.h"
#include "calendar/preferences.h"
#include "app/repeat-editor.h"
#include "app/details-editor.h"
#include "app/attachment-editor.h"
#include "calendar/placement.h"
#include "backends/edit.h"
#include "backends/replay.h"
#include "backends/future.h"
#include "calendar/revision.h"
#include <glib/gi18n-lib.h>
#include <stdio.h>
#include <string.h>

/* GTK dimensions are logical pixels; reserve space for window decorations. */
static void fit_dialog(GtkWidget *dialog,GtkWindow *parent,gint width,gint height) {
  /* Grow the initial size with the current font while keeping the entries
   * free to shrink inside a smaller work area. */
  g_autofree gchar *font_name=NULL;g_object_get(gtk_widget_get_settings(dialog),"gtk-font-name",&font_name,NULL);
  PangoFontDescription *font=pango_font_description_from_string(font_name ?: "Sans 10");
  double size=(double)pango_font_description_get_size(font)/PANGO_SCALE;
  double scale=MAX(1,size/(pango_font_description_get_size_is_absolute(font) ? 40.0/3:10.0));
  pango_font_description_free(font);width=width*scale;height=height*scale;
  GdkDisplay *display=gtk_widget_get_display(dialog);GdkMonitor *monitor=NULL;
  if(parent && gtk_widget_get_realized(GTK_WIDGET(parent))) monitor=gdk_display_get_monitor_at_window(display,gtk_widget_get_window(GTK_WIDGET(parent)));
  if(!monitor) {GdkSeat *seat=gdk_display_get_default_seat(display);GdkDevice *pointer=seat ? gdk_seat_get_pointer(seat):NULL;gint x=0,y=0;if(pointer) gdk_device_get_position(pointer,NULL,&x,&y);monitor=gdk_display_get_monitor_at_point(display,x,y);}
  if(monitor) {GdkRectangle area;gdk_monitor_get_workarea(monitor,&area);width=MIN(width,MAX(1,area.width-32));height=MIN(height,MAX(1,area.height-32));}
  gtk_window_set_default_size(GTK_WINDOW(dialog),width,height);
}

typedef struct {
  GtkWidget *dialog, *notebook, *title, *start, *end, *zone, *end_zone_entry, *all_day, *export_button;
  GtkWidget *location, *description, *url, *repeat, *repeat_button, *calendars, *scope, *error, *alarms, *details, *attachments;
  GtkWidget *copy_button,*move_button,*managed_button;
  CwcSnapshot *transfer_calendars;
  GtkTextBuffer *raw;
  ICalComponent *draft, *base, *occurrence,*default_alarm;
  ICalTimezone *repeat_zone,*end_zone;
  GCancellable *cancel;
  gchar *saved_calendar, *uid, *revision, *pending_id, *split_plan, *repeat_zone_id;
  gchar *auto_start, *auto_end;
  guint64 pending_generation;
  guint default_alarm_generation,default_timed,default_all_day;
  CwcOutboxLease *lease;
  GtkWidget *conflict;
  ICalComponent *pending;
  CwcEditVersion *latest;
  gint page, scope_index;
  gboolean create, destroyed, setting_scope, busy, writable, setting_times, same_zone, end_edited;
} Editor;
enum { EXPORT_SAVED = 1100 };
static void export_saved(GtkButton *, Editor *);
static const ECalObjModType scopes[] = {E_CAL_OBJ_MOD_THIS, E_CAL_OBJ_MOD_ALL, E_CAL_OBJ_MOD_THIS_AND_FUTURE};
static void editor_free(gpointer data) {
  Editor *e = data;
  cwc_snapshot_free(e->transfer_calendars);
  g_clear_object(&e->draft); g_clear_object(&e->base); g_clear_object(&e->occurrence);
  g_clear_object(&e->default_alarm);
  g_free(e->auto_start);g_free(e->auto_end);
  g_clear_object(&e->end_zone); g_clear_object(&e->repeat_zone); g_free(e->repeat_zone_id);
  g_clear_object(&e->pending); cwc_edit_version_free(e->latest);
  g_clear_object(&e->cancel); g_free(e->saved_calendar); g_free(e->uid); g_free(e->revision); g_free(e->pending_id); g_free(e->split_plan); g_clear_pointer(&e->lease, cwc_outbox_lease_unref); g_free(e);
}
static const gchar *entry(GtkWidget *widget) { return gtk_entry_get_text(GTK_ENTRY(widget)); }
static GtkWidget *field(GtkGrid *grid, gint row, const gchar *label, const gchar *name) {
  GtkWidget *widget = gtk_entry_new(), *caption = gtk_label_new(label);
  gtk_label_set_mnemonic_widget(GTK_LABEL(caption),widget);atk_object_set_name(gtk_widget_get_accessible(widget),label);
  gtk_widget_set_name(widget, name); gtk_label_set_xalign(GTK_LABEL(caption), 0);
  gtk_widget_set_hexpand(widget, TRUE);
  gtk_grid_attach(grid, caption, 0, row, 1, 1); gtk_grid_attach(grid, widget, 1, row, 1, 1);
  return widget;
}
static GtkWidget *time_zone_field(GtkGrid *grid,GtkWidget *time,gint row,const gchar *name,const gchar *caption) {
  GtkWidget *box=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6),*zone=gtk_entry_new();
  g_object_ref(time);gtk_container_remove(GTK_CONTAINER(grid),time);gtk_box_pack_start(GTK_BOX(box),time,TRUE,TRUE,0);g_object_unref(time);
  gtk_entry_set_width_chars(GTK_ENTRY(time),12);gtk_entry_set_max_width_chars(GTK_ENTRY(time),19);
  gtk_entry_set_width_chars(GTK_ENTRY(zone),8);gtk_entry_set_max_width_chars(GTK_ENTRY(zone),18);gtk_widget_set_hexpand(zone,TRUE);
  gtk_widget_set_name(zone,name);gtk_widget_set_tooltip_text(zone,caption);atk_object_set_name(gtk_widget_get_accessible(zone),caption);
  gtk_entry_set_placeholder_text(GTK_ENTRY(zone),"Europe/Berlin, UTC, floating");
  gtk_box_pack_start(GTK_BOX(box),zone,TRUE,TRUE,0);gtk_grid_attach(grid,box,1,row,1,1);return zone;
}
/* Complete wall values are interpreted with the same libical rules as saved
 * events. Partial keyboard input leaves the last valid automatic pair intact. */
static ICalTime *editor_time(Editor *e,const gchar *text,const gchar *id,gboolean date,gboolean allow_date,ICalTimezone **resolved) {
  gsize length=strlen(text);
  if(length!=19 && !(allow_date && length==10)) return NULL;
  for(guint i=0;i<length;i++) {
    if(i==4 || i==7) {if(text[i]!='-') return NULL;}
    else if(i==10) {if(text[i]!=' ') return NULL;}
    else if(i==13 || i==16) {if(text[i]!=':') return NULL;}
    else if(!g_ascii_isdigit(text[i])) return NULL;
  }
  gint y,m,d,h=0,min=0,sec=0;
  gint fields=sscanf(text,"%d-%d-%d %d:%d:%d",&y,&m,&d,&h,&min,&sec);
  if((fields!=6 && fields!=3) || y<1 || y>9999 || !g_date_valid_dmy(d,m,y) || h>23 || min>59 || sec>59) return NULL;
  ICalTimezone *zone=i_cal_timezone_get_utc_timezone();
  if(!date && g_strcmp0(id,"UTC") && g_strcmp0(id,"floating")) {
    zone=NULL;ICalTimezone *known[]={e->repeat_zone,e->end_zone};
    for(guint i=0;i<G_N_ELEMENTS(known);i++) if(known[i] &&
      (!g_strcmp0(i_cal_timezone_get_tzid(known[i]),id) || !g_strcmp0(i_cal_timezone_get_location(known[i]),id))) {zone=known[i];break;}
    if(!zone) zone=i_cal_timezone_get_builtin_timezone(id);
    if(!zone) zone=i_cal_timezone_get_builtin_timezone_from_tzid(id);
    if(!zone) return NULL;
  }
  g_autofree gchar *value=date ? g_strdup_printf("%04d%02d%02d",y,m,d):g_strdup_printf("%04d%02d%02dT%02d%02d%02d",y,m,d,h,min,sec);
  ICalTime *time=i_cal_time_new_from_string(value);if(resolved) *resolved=zone;return time;
}
static void remember_times(Editor *e) {
  g_free(e->auto_start);e->auto_start=g_strdup(entry(e->start));
  g_free(e->auto_end);e->auto_end=g_strdup(entry(e->end));
}
static void end_changed(GtkEditable *changed G_GNUC_UNUSED,Editor *e) {
  if(e->setting_times || e->busy || !e->writable) return;
  if(g_strcmp0(e->auto_end,entry(e->end))) e->end_edited=TRUE;
  g_free(e->auto_end);e->auto_end=g_strdup(entry(e->end));
}
static void start_changed(GtkEditable *changed G_GNUC_UNUSED,Editor *e) {
  if(e->setting_times || e->busy || !e->writable || e->end_edited || !e->auto_start || !e->auto_end || !g_strcmp0(e->auto_start,entry(e->start))) return;
  gboolean date=gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(e->all_day));
  ICalTimezone *start_zone=NULL,*end_zone=NULL;
  g_autoptr(ICalTime) before=editor_time(e,e->auto_start,entry(e->zone),date,TRUE,&start_zone);
  g_autoptr(ICalTime) after=editor_time(e,entry(e->start),entry(e->zone),date,date,NULL);
  g_autoptr(ICalTime) end=editor_time(e,entry(e->end),entry(e->end_zone_entry),date,TRUE,&end_zone);
  if(!before || !after || !end) return;
  gint64 shift=cwc_time_as_unix(after,start_zone)-cwc_time_as_unix(before,start_zone);
  g_autoptr(ICalTime) moved=cwc_time_from_unix(cwc_time_as_unix(end,end_zone)+shift,date,end_zone);
  if(!moved) return;
  gint y=i_cal_time_get_year(moved);if(y<1 || y>9999) return;
  g_autofree gchar *text=date ? g_strdup_printf("%04d-%02d-%02d",y,i_cal_time_get_month(moved),i_cal_time_get_day(moved)):
    g_strdup_printf("%04d-%02d-%02d %02d:%02d:%02d",y,i_cal_time_get_month(moved),i_cal_time_get_day(moved),i_cal_time_get_hour(moved),i_cal_time_get_minute(moved),i_cal_time_get_second(moved));
  e->setting_times=TRUE;
  /* A repeated clock value's second occurrence uses UTC to retain its instant. */
  if(!date && i_cal_time_is_utc(moved)) gtk_entry_set_text(GTK_ENTRY(e->end_zone_entry),"UTC");
  gtk_entry_set_text(GTK_ENTRY(e->end),text);
  e->same_zone=!g_strcmp0(entry(e->zone),entry(e->end_zone_entry));e->setting_times=FALSE;remember_times(e);
}
static void zone_changed(GtkEditable *changed,Editor *e) {
  if(e->setting_times) return;
  if(GTK_WIDGET(changed)==e->zone && e->same_zone) {e->setting_times=TRUE;gtk_entry_set_text(GTK_ENTRY(e->end_zone_entry),entry(e->zone));e->setting_times=FALSE;}
  e->same_zone=!g_strcmp0(entry(e->zone),entry(e->end_zone_entry));
}
static void date_type_changed(GtkToggleButton *button,Editor *e) {
  gboolean date_only=gtk_toggle_button_get_active(button);
  cwc_date_time_picker_set_date_only(e->start,date_only);cwc_date_time_picker_set_date_only(e->end,date_only);
  gboolean timed=e->writable && !date_only;
  gtk_widget_set_sensitive(e->zone,timed);gtk_widget_set_sensitive(e->end_zone_entry,timed);
  if(!e->setting_times) {
    e->setting_times=TRUE;
    if(date_only && !e->end_edited) {
      g_autoptr(ICalTime) start=editor_time(e,entry(e->start),"UTC",TRUE,TRUE,NULL),end=editor_time(e,entry(e->end),"UTC",TRUE,TRUE,NULL);
      if(start && end && i_cal_time_compare_date_only(end,start)<=0) {
        g_autoptr(ICalTime) next=cwc_time_from_unix(cwc_time_as_unix(start,i_cal_timezone_get_utc_timezone())+86400,TRUE,i_cal_timezone_get_utc_timezone());
        g_autofree gchar *text=g_strdup_printf("%04d-%02d-%02d",i_cal_time_get_year(next),i_cal_time_get_month(next),i_cal_time_get_day(next));gtk_entry_set_text(GTK_ENTRY(e->end),text);
      }
    } else if(!date_only) {
      GtkWidget *fields[]={e->start,e->end};for(guint i=0;i<2;i++)if(strlen(entry(fields[i]))==10) {g_autofree gchar *text=g_strconcat(entry(fields[i])," 00:00:00",NULL);gtk_entry_set_text(GTK_ENTRY(fields[i]),text);}
    }
    remember_times(e);e->setting_times=FALSE;
  }
  if(e->create && e->default_alarm && !e->setting_times && e->alarms &&
     cwc_alarm_editor_generation(CWC_ALARM_EDITOR(e->alarms))==e->default_alarm_generation) {
    g_autoptr(ICalComponent) component=cwc_component_clone(e->draft),alarm=cwc_alarm_default(date_only,e->default_timed,e->default_all_day);
    ICalComponent *old;
    while((old=i_cal_component_get_first_component(component,I_CAL_VALARM_COMPONENT))) {i_cal_component_remove_component(component,old);g_object_unref(old);}
    i_cal_component_add_component(component,alarm);cwc_alarm_editor_set_component(CWC_ALARM_EDITOR(e->alarms),component);
    g_set_object(&e->default_alarm,alarm);
    e->default_alarm_generation=cwc_alarm_editor_generation(CWC_ALARM_EDITOR(e->alarms));
  }
}
static gchar *description(Editor *e) {
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(e->description));
  GtkTextIter begin, end; gtk_text_buffer_get_bounds(buffer, &begin, &end);
  return gtk_text_buffer_get_text(buffer, &begin, &end, FALSE);
}
static gchar *repeat_text(ICalComponent *comp) {
  g_autoptr(ICalProperty) property = i_cal_component_get_first_property(comp, I_CAL_RRULE_PROPERTY);
  return property ? i_cal_property_get_value_as_string(property) : g_strdup("");
}
static gchar *url_text(ICalComponent *comp) {
  g_autoptr(ICalProperty) property = i_cal_component_get_first_property(comp, I_CAL_URL_PROPERTY);
  return property ? g_strdup(i_cal_property_get_url(property)) : g_strdup("");
}
static void fill(Editor *e) {
  gboolean defaulting=e->create && e->default_alarm && cwc_alarm_editor_generation(CWC_ALARM_EDITOR(e->alarms))==e->default_alarm_generation;
  e->setting_times=TRUE;
  gtk_entry_set_text(GTK_ENTRY(e->title), i_cal_component_get_summary(e->draft) ?: "");
  gtk_entry_set_text(GTK_ENTRY(e->location), i_cal_component_get_location(e->draft) ?: "");
  g_autofree gchar *url = url_text(e->draft);
  gtk_entry_set_text(GTK_ENTRY(e->url), url);
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(e->description)), i_cal_component_get_description(e->draft) ?: "", -1);
  g_autofree gchar *start = cwc_component_time_text(e->draft, FALSE), *end = cwc_component_time_text(e->draft, TRUE);
  g_autofree gchar *zone = cwc_component_timezone(e->draft), *end_zone = cwc_component_end_timezone(e->draft), *repeat = repeat_text(e->draft);
  gtk_entry_set_text(GTK_ENTRY(e->start), start); gtk_entry_set_text(GTK_ENTRY(e->end), end);
  e->setting_times=TRUE;gtk_entry_set_text(GTK_ENTRY(e->zone),zone);gtk_entry_set_text(GTK_ENTRY(e->end_zone_entry),end_zone);e->same_zone=!g_strcmp0(zone,end_zone);gtk_entry_set_text(GTK_ENTRY(e->repeat),repeat);
  gtk_widget_set_sensitive(e->repeat_button, e->scope_index != 0 && e->writable);
  g_autoptr(ICalTime) dt = i_cal_component_get_dtstart(e->draft);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(e->all_day), dt && i_cal_time_is_date(dt));
  date_type_changed(GTK_TOGGLE_BUTTON(e->all_day),e);
  cwc_date_time_picker_set_writable(e->start,e->writable);cwc_date_time_picker_set_writable(e->end,e->writable);
  cwc_alarm_editor_set_component(CWC_ALARM_EDITOR(e->alarms), e->draft); gtk_widget_set_sensitive(e->alarms, e->writable);
  if(defaulting) {
    g_autoptr(ICalComponent) alarm=i_cal_component_get_first_component(e->draft,I_CAL_VALARM_COMPONENT);
    e->default_alarm_generation=alarm && i_cal_component_count_components(e->draft,I_CAL_VALARM_COMPONENT)==1 && cwc_component_content_equal(alarm,e->default_alarm) ? cwc_alarm_editor_generation(CWC_ALARM_EDITOR(e->alarms)):G_MAXUINT;
  }
  cwc_details_editor_set_component(CWC_DETAILS_EDITOR(e->details), e->draft); gtk_widget_set_sensitive(e->details, e->writable);
  cwc_attachment_editor_set_component(CWC_ATTACHMENT_EDITOR(e->attachments),e->draft); cwc_attachment_editor_set_writable(CWC_ATTACHMENT_EDITOR(e->attachments),e->writable); cwc_attachment_editor_set_source(CWC_ATTACHMENT_EDITOR(e->attachments),gtk_combo_box_get_active_id(GTK_COMBO_BOX(e->calendars)));
  g_autofree gchar *raw = cwc_component_serialize(e->draft);
  gtk_text_buffer_set_text(e->raw, raw, -1);
  remember_times(e);e->setting_times=FALSE;
}
static ICalComponent *form_draft(Editor *e, GError **error) {
  g_autoptr(ICalComponent) comp = cwc_component_clone(e->draft);
  if (g_strcmp0(entry(e->title), i_cal_component_get_summary(comp) ?: "")) {
    if (*entry(e->title)) i_cal_component_set_summary(comp, entry(e->title)); else cwc_component_remove_properties(comp, I_CAL_SUMMARY_PROPERTY);
  }
  if (g_strcmp0(entry(e->location), i_cal_component_get_location(comp) ?: "")) {
    if (*entry(e->location)) i_cal_component_set_location(comp, entry(e->location)); else cwc_component_remove_properties(comp, I_CAL_LOCATION_PROPERTY);
  }
  g_autofree gchar *old_url = url_text(comp);
  if (g_strcmp0(entry(e->url), old_url)) {
    cwc_component_remove_properties(comp, I_CAL_URL_PROPERTY);
    if (*entry(e->url)) {
      g_autoptr(ICalProperty) property = i_cal_property_new_url(entry(e->url));
      i_cal_component_add_property(comp, property);
    }
  }
  g_autofree gchar *body = description(e);
  if (g_strcmp0(body, i_cal_component_get_description(comp) ?: "")) {
    if (*body) i_cal_component_set_description(comp, body); else cwc_component_remove_properties(comp, I_CAL_DESCRIPTION_PROPERTY);
  }
  g_autofree gchar *old_start = cwc_component_time_text(comp, FALSE), *old_end = cwc_component_time_text(comp, TRUE);
  g_autofree gchar *old_zone = cwc_component_timezone(comp), *old_end_zone = cwc_component_end_timezone(comp);
  g_autoptr(ICalTime) dt = i_cal_component_get_dtstart(comp);
  gboolean all_day = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(e->all_day));
  if (g_strcmp0(old_start, entry(e->start)) || g_strcmp0(old_end, entry(e->end)) ||
      g_strcmp0(old_zone, entry(e->zone)) || g_strcmp0(old_end_zone,entry(e->end_zone_entry)) || all_day != i_cal_time_is_date(dt)) {
    if (!cwc_component_set_zoned_times(comp,entry(e->start),entry(e->end),entry(e->zone),entry(e->end_zone_entry),all_day,e->repeat_zone,e->end_zone,error)) return NULL;
  }
  g_autofree gchar *old_repeat = repeat_text(comp);
  if (g_strcmp0(old_repeat, entry(e->repeat))) {
    if (!cwc_repeat_set_rule(comp, entry(e->repeat), error)) return NULL;
  }
  cwc_alarm_editor_apply(CWC_ALARM_EDITOR(e->alarms), comp);
  if (!cwc_details_editor_apply(CWC_DETAILS_EDITOR(e->details), comp, error)) return NULL;
  if(!cwc_attachment_editor_apply(CWC_ATTACHMENT_EDITOR(e->attachments),comp,error)) return NULL;
  if (!cwc_component_validate_with_zones(comp,e->repeat_zone,e->end_zone,error)) return NULL;
  return g_steal_pointer(&comp);
}
static ICalComponent *raw_draft(Editor *e, GError **error) {
  GtkTextIter a, b; gtk_text_buffer_get_bounds(e->raw, &a, &b);
  g_autofree gchar *text = gtk_text_buffer_get_text(e->raw, &a, &b, FALSE);
  g_autoptr(ICalComponent) comp = i_cal_component_new_from_string(text);
  if(comp) { cwc_people_restore_text(comp,text); cwc_people_restore_local(comp); }
  if (!cwc_component_validate_with_zones(comp,e->repeat_zone,e->end_zone,error)) return NULL;
  if (!e->create && g_strcmp0(i_cal_component_get_uid(comp), e->uid)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("An existing event keeps its UID")); return NULL;
  }
  g_autoptr(ICalProperty) rid_prop = i_cal_component_get_first_property(comp, I_CAL_RECURRENCEID_PROPERTY), base_prop = i_cal_component_get_first_property(e->base, I_CAL_RECURRENCEID_PROPERTY);
  g_autofree gchar *rid = rid_prop ? i_cal_property_as_ical_string(rid_prop) : NULL, *base_rid = base_prop ? i_cal_property_as_ical_string(base_prop) : NULL;
  if (!e->create && g_strcmp0(rid, base_rid)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("An occurrence keeps its recurrence identifier")); return NULL;
  }
  return g_steal_pointer(&comp);
}
static ICalComponent *current_draft(Editor *e, GError **error) { return e->page ? raw_draft(e, error) : form_draft(e, error); }

static gboolean repeat_applied(CwcRepeatEditor *dialog, ICalComponent *proposal, GtkWidget *parent) {
  Editor *e = g_object_get_data(G_OBJECT(parent), "editor"); if (!e || e->destroyed || e->busy || !e->writable || e->scope_index == 0) return FALSE;
  g_autoptr(GError) error = NULL; g_autoptr(ICalComponent) current = current_draft(e, &error);
  if (!current || !cwc_component_content_equal(current, cwc_repeat_editor_base(dialog))) return FALSE;
  g_clear_object(&e->draft); e->draft = cwc_component_clone(proposal); fill(e); gtk_label_set_text(GTK_LABEL(e->error), ""); return TRUE;
}
static void edit_repeat(GtkButton *button G_GNUC_UNUSED, Editor *e) {
  if (e->busy || !e->writable || e->scope_index == 0) return;
  g_autoptr(GError) error = NULL; g_autoptr(ICalComponent) current = current_draft(e, &error);
  if (!current) { gtk_label_set_text(GTK_LABEL(e->error), error->message); return; }
  g_autofree gchar *zone = cwc_component_timezone(current);
  GtkWidget *dialog = cwc_repeat_editor_new(GTK_WINDOW(e->dialog), current, !g_strcmp0(zone, e->repeat_zone_id) ? e->repeat_zone : NULL);
  g_signal_connect_object(dialog, "applied", G_CALLBACK(repeat_applied), e->dialog, 0);
}
static void page_changed(GtkNotebook *notebook, GtkWidget *page G_GNUC_UNUSED, guint index, Editor *e) {
  if (index == (guint)e->page || !e->draft) return;
  g_autoptr(GError) error = NULL;
  ICalComponent *draft = current_draft(e, &error);
  if (!draft) {
    gtk_label_set_text(GTK_LABEL(e->error), error->message); g_signal_stop_emission_by_name(notebook, "switch-page"); return;
  }
  g_clear_object(&e->draft); e->draft = draft; e->page = index; fill(e);
  gtk_label_set_text(GTK_LABEL(e->error), "");
}
static void busy(Editor *e, gboolean state) {
  e->busy = state; gtk_widget_set_sensitive(e->notebook, !state);
  GtkWidget *close=gtk_dialog_get_widget_for_response(GTK_DIALOG(e->dialog),GTK_RESPONSE_CANCEL);
  if(close) gtk_button_set_label(GTK_BUTTON(close),state || e->pending_id || !e->writable ? _("Close"):_("Cancel"));
  gtk_widget_set_sensitive(e->export_button, !state && !e->create);
  gtk_widget_set_sensitive(e->copy_button,!state && !e->create && !e->pending_id);
  gtk_widget_set_sensitive(e->move_button,!state && !e->create && !e->pending_id && e->writable);
  gtk_widget_set_sensitive(e->managed_button,!state && !e->create && !e->pending_id);
  gtk_dialog_set_response_sensitive(GTK_DIALOG(e->dialog), GTK_RESPONSE_ACCEPT, !state && e->writable);
  gtk_dialog_set_response_sensitive(GTK_DIALOG(e->dialog), GTK_RESPONSE_REJECT, !state && e->writable && (!e->split_plan || !*e->split_plan));
  if (e->split_plan && *e->split_plan) gtk_widget_set_sensitive(e->scope, FALSE);
}
typedef struct {
  gchar *calendar, *revision; ICalComponent *comp; gboolean create, remove, load, conflict;
  CwcEditVersion *latest; ICalComponent *proposal; gboolean merge_loaded;
  CwcPending *pending;
  gboolean retained, stored, placement;
  CwcOutboxLease *lease;
  ECalObjModType scope; gint scope_index;
} Mutation;
static void mutation_free(gpointer data) { Mutation *m = data; g_free(m->calendar); g_free(m->revision); g_object_unref(m->comp); g_clear_object(&m->proposal); cwc_edit_version_free(m->latest); cwc_pending_free(m->pending); g_clear_pointer(&m->lease, cwc_outbox_lease_unref); g_free(m); }
static void show_conflict(Editor *, Mutation *);
static void mutate(GTask *task, gpointer source G_GNUC_UNUSED, gpointer data, GCancellable *cancel) {
  Mutation *m = data;
  g_autoptr(GError) error = NULL;
  if (m->pending && !m->lease) {
    m->lease = cwc_outbox_claim(NULL, m->pending->id, &error);
    if (!m->lease) { g_task_return_error(task, g_steal_pointer(&error)); return; }
  }
  if (m->pending && !cwc_outbox_store(NULL, m->pending, &error)) { g_task_return_error(task, g_steal_pointer(&error)); return; }
  m->stored = m->pending != NULL;
  m->retained = m->pending != NULL;
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(cancel, &error);
  g_autoptr(ESource) src = registry ? e_source_registry_ref_source(registry, m->calendar) : NULL;
  if (!src && !error) g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("Calendar is unavailable"));
  if (src && !e_source_registry_check_enabled(registry, src)) g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED, _("Enable the calendar account before saving changes"));
  g_autoptr(ECalClient) client = src && !error ? cwc_calendar_connect(src, cancel, &error) : NULL;
  ICalComponent *loaded = NULL;
  if (client) {
    if (m->load) {
      if (cwc_calendar_refresh_for_edit(client, cancel, &error)) m->latest = cwc_calendar_edit_version(client, m->comp, m->scope, cancel, &error);
      if (m->latest && m->latest->component) loaded = cwc_component_clone(m->latest->component);
    }
    else if (m->remove) cwc_calendar_remove_revision(client, m->comp, m->scope, m->revision, cancel, &error);
    else if (m->scope == E_CAL_OBJ_MOD_THIS_AND_FUTURE && !m->create) cwc_future_apply(client, m->pending, NULL, cancel, &error);
    else {
      e_cal_util_component_set_x_property(m->comp, "X-CWC-OPERATION-ID", m->pending->id);
      cwc_calendar_save_revision(client, m->comp, m->create, m->scope, m->revision, cancel, &error);
    }
    if (!m->load && !error) cwc_pending_confirm(client, m->pending, cancel, &error);
    if (!m->load && cwc_calendar_is_conflict(error)) {
      g_clear_error(&error);
      if (cwc_calendar_refresh_for_edit(client, cancel, &error)) m->latest = cwc_calendar_edit_version(client, m->comp, m->scope, cancel, &error);
      m->conflict = m->latest != NULL;
    }
  }
  if (m->load && !loaded && !error) g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("The event could not be loaded"));
  if (m->pending) {
    if (!error && !m->conflict) {
      if (cwc_outbox_remove(NULL, m->pending->id, m->pending->generation, &error)) m->retained = FALSE;
    } else {
      g_autoptr(GError) persistence_error = NULL;
      if (error) cwc_pending_set_failure(m->pending, error);
      else { m->pending->blocked = TRUE; g_free(m->pending->last_error); m->pending->last_error = g_strdup(_("Review conflicting changes before retrying")); }
      if (!cwc_outbox_store(NULL, m->pending, &persistence_error)) {
        g_autofree gchar *message = g_strdup_printf("%s\n%s", error ? error->message : m->pending->last_error, persistence_error->message);
        g_clear_error(&error); g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_FAILED, message);
      }
    }
  }
  if (error) { g_clear_object(&loaded); g_task_return_error(task, g_steal_pointer(&error)); }
  else g_task_return_pointer(task, loaded, loaded ? g_object_unref : NULL);
}
static void scope_set(Editor *e, gint index) {
  e->setting_scope = TRUE; gtk_combo_box_set_active(GTK_COMBO_BOX(e->scope), index); e->setting_scope = FALSE;
}
/* Copy the wall-clock displacement of an occurrence onto the loaded scope.
 * The series start stays anchored to its own date; recurrence and exceptions
 * come from the revision fetched for that scope. */
static ICalComponent *placed_scope(ICalComponent *scope,ICalComponent *occurrence,ICalComponent *proposal) {
  ICalComponent *result=cwc_component_clone(scope);
  const ICalPropertyKind kinds[]={I_CAL_DTSTART_PROPERTY,I_CAL_DTEND_PROPERTY};
  for(guint i=0;i<G_N_ELEMENTS(kinds);i++) {
    g_autoptr(ICalProperty) property=i_cal_component_get_first_property(proposal,kinds[i]);if(!property) continue;
    g_autoptr(ICalProperty) copy=cwc_property_clone(property);
    g_autoptr(ICalTime) value=i ? i_cal_property_get_dtend(copy):i_cal_property_get_dtstart(copy);
    g_autoptr(ICalTime) origin=i ? i_cal_component_get_dtend(occurrence):i_cal_component_get_dtstart(occurrence);
    g_autoptr(ICalTime) anchor=i ? i_cal_component_get_dtend(scope):i_cal_component_get_dtstart(scope);
    if(!origin || i_cal_time_is_null_time(origin) || !anchor || i_cal_time_is_null_time(anchor)) {
      g_clear_object(&origin);g_clear_object(&anchor);origin=i_cal_component_get_dtstart(occurrence);anchor=i_cal_component_get_dtstart(scope);
    }
    g_autoptr(GDateTime) a=g_date_time_new_utc(i_cal_time_get_year(origin),i_cal_time_get_month(origin),i_cal_time_get_day(origin),0,0,0);
    g_autoptr(GDateTime) b=g_date_time_new_utc(i_cal_time_get_year(anchor),i_cal_time_get_month(anchor),i_cal_time_get_day(anchor),0,0,0);
    gint days=g_date_time_difference(b,a)/G_TIME_SPAN_DAY;
    i_cal_time_adjust(value,days,i_cal_time_get_hour(anchor)-i_cal_time_get_hour(origin),i_cal_time_get_minute(anchor)-i_cal_time_get_minute(origin),i_cal_time_get_second(anchor)-i_cal_time_get_second(origin));
    if(i) i_cal_property_set_dtend(copy,value);else i_cal_property_set_dtstart(copy,value);
    cwc_component_remove_properties(result,kinds[i]);i_cal_component_add_property(result,copy);
  }
  cwc_component_remove_properties(result,I_CAL_DURATION_PROPERTY);return result;
}
static void saved(GObject *dialog, GAsyncResult *result, gpointer data G_GNUC_UNUSED) {
  Editor *e = g_object_get_data(dialog, "editor"); Mutation *m = g_task_get_task_data(G_TASK(result));
  g_autoptr(GError) error = NULL;
  g_autoptr(ICalComponent) loaded = g_task_propagate_pointer(G_TASK(result), &error);
  if (e->destroyed) return;
  if (m->stored) {
    g_free(e->pending_id); e->pending_id = m->retained ? g_strdup(m->pending->id) : NULL;
    e->pending_generation = m->retained ? m->pending->generation : 0;
    g_free(e->split_plan); e->split_plan = m->retained ? g_strdup(m->pending->split_plan) : NULL;
    g_clear_pointer(&e->lease, cwc_outbox_lease_unref);
    if (m->retained && m->lease) e->lease = cwc_outbox_lease_ref(m->lease);
  }
  busy(e, FALSE);
  if (error) {
    if (m->load) scope_set(e, e->scope_index);
    g_autofree gchar *message = m->retained ? g_strdup_printf("%s\n%s", error->message, _("Your draft is saved in Pending changes.")) : g_strdup(error->message);
    gtk_label_set_text(GTK_LABEL(e->error), message); return;
  }
  if (m->conflict) { show_conflict(e, m); return; }
  if (m->load) {
    if(m->merge_loaded && cwc_component_changes_conflict(e->base,m->proposal,loaded)) { g_set_object(&m->comp,m->proposal); show_conflict(e,m); return; }
    g_autoptr(ICalComponent) proposal=m->placement ? placed_scope(loaded,m->comp,m->proposal):m->merge_loaded ? cwc_component_merge_changes(e->base,m->proposal,loaded):cwc_component_clone(loaded);
    g_set_object(&e->base,loaded); g_set_object(&e->draft,proposal);
    g_free(e->revision); e->revision = g_strdup(m->latest->revision);
    e->scope_index = m->scope_index;scope_set(e,e->scope_index);
    gtk_widget_set_sensitive(e->repeat, e->scope_index != 0);
    fill(e); gtk_label_set_text(GTK_LABEL(e->error), ""); return;
  }
  GCallback cb = g_object_get_data(dialog, "saved-callback");
  if (cb) ((void (*)(gpointer))cb)(g_object_get_data(dialog, "saved-data"));
  gtk_widget_destroy(e->dialog);
}
static void submit(Editor *e, Mutation *m) {
  if (!m->revision) m->revision = g_strdup(e->revision);
  if (!m->load) {
    m->pending = g_new0(CwcPending, 1);
    gboolean copy_split = m->create && e->split_plan && *e->split_plan;
    m->pending->id = e->pending_id && !copy_split ? g_strdup(e->pending_id) : g_uuid_string_random(); m->pending->generation = copy_split ? 0 : e->pending_generation;
    if (e->lease && !copy_split) m->lease = cwc_outbox_lease_ref(e->lease);
    if (!copy_split) m->pending->split_plan = g_strdup(e->split_plan);
    m->pending->calendar_uid = g_strdup(m->calendar); m->pending->revision = g_strdup(m->revision);
    m->pending->base = m->create ? NULL : cwc_component_clone(e->base); m->pending->draft = cwc_component_clone(m->comp);
    m->pending->create = m->create; m->pending->remove = m->remove; m->pending->scope = m->scope;
  }
  busy(e, TRUE);
  gtk_label_set_text(GTK_LABEL(e->error),m->load ? _("Loading event…") : m->remove ? _("Deleting event…"):_("Saving changes…"));
  GTask *task = g_task_new(e->dialog, e->cancel, saved, NULL);
  g_task_set_task_data(task, m, mutation_free); g_task_run_in_thread(task, mutate); g_object_unref(task);
}
enum { CONFLICT_RELOAD = 1001, CONFLICT_APPLY, CONFLICT_COPY, CONFLICT_DELETE };
static void conflict_destroyed(GtkWidget *widget G_GNUC_UNUSED, Editor *e) {
  e->conflict = NULL; g_clear_object(&e->pending); g_clear_pointer(&e->latest, cwc_edit_version_free);
}
static void set_version(Editor *e, ICalComponent *comp, const gchar *revision, gboolean create) {
  g_clear_object(&e->base); e->base = cwc_component_clone(comp);
  g_clear_object(&e->draft); e->draft = cwc_component_clone(comp);
  g_clear_object(&e->occurrence); e->occurrence = cwc_component_clone(comp);
  g_free(e->revision); e->revision = g_strdup(revision);
  g_free(e->uid); e->uid = g_strdup(i_cal_component_get_uid(comp)); e->create = create;
  gtk_window_set_title(GTK_WINDOW(e->dialog), create ? _("New event") : _("Edit event"));
  gtk_widget_set_sensitive(e->calendars, create);
  gtk_widget_set_sensitive(e->scope, !create && e_cal_util_component_is_instance(comp));
  gtk_widget_set_sensitive(e->repeat, e->scope_index != 0);
  if (!create && !gtk_dialog_get_widget_for_response(GTK_DIALOG(e->dialog), GTK_RESPONSE_REJECT)) gtk_dialog_add_button(GTK_DIALOG(e->dialog), _("Delete"), GTK_RESPONSE_REJECT);
  fill(e); busy(e, FALSE);
}
static void conflict_response(GtkDialog *dialog, gint id, Editor *e) {
  if (e->destroyed) { gtk_widget_destroy(GTK_WIDGET(dialog)); return; }
  if (id == CONFLICT_RELOAD && e->latest->component) {
    set_version(e, e->latest->component, e->latest->revision, FALSE); gtk_label_set_text(GTK_LABEL(e->error), "");
  } else if (id == CONFLICT_APPLY && e->latest->component) {
    g_autoptr(ICalComponent) merged = cwc_component_merge_changes(e->base, e->pending, e->latest->component);
    set_version(e, e->latest->component, e->latest->revision, FALSE);
    g_clear_object(&e->draft); e->draft = cwc_component_clone(merged); fill(e);
    Mutation *m = g_new0(Mutation, 1); m->comp = g_steal_pointer(&merged); m->scope = scopes[e->scope_index];
    m->calendar = g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(e->calendars))); submit(e, m);
  } else if (id == CONFLICT_COPY) {
    g_autoptr(ICalComponent) copy = cwc_component_single_instance(e->pending);
    cwc_component_remove_properties(copy, I_CAL_RECURRENCEID_PROPERTY);
    const ICalPropertyKind metadata[] = {I_CAL_CREATED_PROPERTY, I_CAL_LASTMODIFIED_PROPERTY, I_CAL_DTSTAMP_PROPERTY, I_CAL_SEQUENCE_PROPERTY};
    for (guint i = 0; i < G_N_ELEMENTS(metadata); i++) cwc_component_remove_properties(copy, metadata[i]);
    e_cal_util_component_remove_x_property(copy, "X-EVOLUTION-CALDAV-ETAG");
    g_autofree gchar *uid = g_uuid_string_random(); i_cal_component_set_uid(copy, uid);
    e->scope_index = 1; scope_set(e, 1); set_version(e, copy, NULL, TRUE);
    Mutation *m = g_new0(Mutation, 1); m->comp = g_steal_pointer(&copy); m->scope = E_CAL_OBJ_MOD_ALL; m->create = TRUE;
    m->calendar = g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(e->calendars))); submit(e, m);
  } else if (id == CONFLICT_DELETE) {
    if (e->latest->component) {
      Mutation *m = g_new0(Mutation, 1); m->comp = cwc_component_clone(e->latest->component); m->remove = TRUE; m->scope = scopes[e->scope_index];
      m->calendar = g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(e->calendars))); m->revision = g_strdup(e->latest->revision); submit(e, m);
    } else {
      GCallback cb = g_object_get_data(G_OBJECT(e->dialog), "saved-callback");
      if (cb) ((void (*)(gpointer))cb)(g_object_get_data(G_OBJECT(e->dialog), "saved-data"));
      gtk_widget_destroy(e->dialog); return;
    }
  }
  gtk_widget_destroy(GTK_WIDGET(dialog));
}
static void conflict_button(Editor *e, const gchar *label, const gchar *name, gint id) {
  GtkWidget *button = gtk_dialog_add_button(GTK_DIALOG(e->conflict), label, id); gtk_widget_set_name(button, name);
}
static gchar *field_summary(ICalComponent *comp) {
  if (!comp) return g_strdup(_("This event or occurrence has been removed from the calendar."));
  g_autofree gchar *start = cwc_component_time_text(comp, FALSE), *end = cwc_component_time_text(comp, TRUE), *zone = cwc_component_timezone(comp), *end_zone = cwc_component_end_timezone(comp);
  g_autofree gchar *repeat = repeat_text(comp), *url = url_text(comp);
  GString *text = g_string_new(NULL);
  g_string_append_printf(text, "%s: %s\n\n%s: %s (%s)\n%s: %s (%s)\n\n%s: %s\n\n%s: %s\n\n%s: %s\n\n%s:\n%s",
    _("Title"), i_cal_component_get_summary(comp) ?: "", _("Start"), start, zone, _("End (exclusive for all-day)"), end, end_zone,
    _("Location"), i_cal_component_get_location(comp) ?: "", _("Recurrence rule"), *repeat ? repeat : _("Does not repeat"),
    _("URL"), url, _("Description"), i_cal_component_get_description(comp) ?: "");
  g_autoptr(ICalTime) dt = i_cal_component_get_dtstart(comp);
  if (dt && i_cal_time_is_date(dt)) {
    g_autofree gchar *prefix = g_strdup_printf("%s\n\n", _("All day"));
    g_string_prepend(text, prefix);
  }
  return g_string_free(text, FALSE);
}
static void fit_conflict_actions(GtkWidget *dialog) {
  GtkWidget *actions=gtk_widget_get_parent(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL));
  gint width,minimum;gtk_window_get_default_size(GTK_WINDOW(dialog),&width,NULL);
  gtk_widget_show_all(actions);gtk_widget_get_preferred_width(actions,&minimum,NULL);
  /* The work area also bounds the action buttons under wide fonts and themes. */
  if(minimum>MAX(1,width-24)) gtk_orientable_set_orientation(GTK_ORIENTABLE(actions),GTK_ORIENTATION_VERTICAL);
}
static void show_conflict(Editor *e, Mutation *m) {
  e->pending = cwc_component_clone(m->comp); e->latest = g_steal_pointer(&m->latest);
  e->conflict = gtk_dialog_new_with_buttons(_("Review calendar changes"), GTK_WINDOW(e->dialog), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, NULL, NULL);
  gtk_widget_set_name(e->conflict, "event-conflict"); fit_dialog(e->conflict,GTK_WINDOW(e->dialog),1080,620);
  conflict_button(e, _("Keep editing"), "conflict-keep", GTK_RESPONSE_CANCEL);
  if (e->latest->component) conflict_button(e, _("Load latest version"), "conflict-reload", CONFLICT_RELOAD);
  if (m->remove) conflict_button(e, e->latest->component ? _("Delete latest version") : _("Finish deletion"), "conflict-delete", CONFLICT_DELETE);
  else {
    conflict_button(e, _("Save this draft as a copy"), "conflict-copy", CONFLICT_COPY);
    if (e->latest->component) conflict_button(e, _("Apply my field changes"), "conflict-apply", CONFLICT_APPLY);
  }
  GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(e->conflict)); gtk_container_set_border_width(GTK_CONTAINER(content), 12);
  GtkWidget *notice = gtk_label_new(m->remove ? _("The calendar changed after this event was opened. Review the latest version before deleting.") :
    _("The calendar changed after this event was opened. Applying your field changes preserves unrelated changes from the latest version."));
  gtk_label_set_line_wrap(GTK_LABEL(notice), TRUE); gtk_box_pack_start(GTK_BOX(content), notice, FALSE, FALSE, 8);
  GtkWidget *pages = gtk_notebook_new(); gtk_widget_set_name(pages, "conflict-pages");
  const gchar *labels[] = {_("Original version"), _("Your draft"), _("Latest calendar version")};
  const gchar *names[] = {"conflict-original", "conflict-draft", "conflict-current"};
  ICalComponent *components[] = {e->base, e->pending, e->latest->component};
  for (guint raw = 0; raw < 2; raw++) {
    GtkWidget *columns = gtk_grid_new(); gtk_grid_set_column_spacing(GTK_GRID(columns), 8); gtk_grid_set_column_homogeneous(GTK_GRID(columns), TRUE);
    for (guint i = 0; i < G_N_ELEMENTS(components); i++) {
      GtkWidget *view = gtk_text_view_new();
      if (raw) gtk_widget_set_name(view, names[i]);
      gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE); gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), raw);
      gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR); gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 8); gtk_text_view_set_top_margin(GTK_TEXT_VIEW(view), 8);
      g_autofree gchar *text = raw && components[i] ? cwc_component_serialize(components[i]) : field_summary(components[i]);
      gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), text, -1);
      GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL); gtk_container_add(GTK_CONTAINER(scroll), view); gtk_widget_set_vexpand(scroll, TRUE); gtk_widget_set_hexpand(scroll, TRUE);
      gtk_grid_attach(GTK_GRID(columns), gtk_label_new(labels[i]), i, 0, 1, 1); gtk_grid_attach(GTK_GRID(columns), scroll, i, 1, 1, 1);
    }
    gtk_notebook_append_page(GTK_NOTEBOOK(pages), columns, gtk_label_new(raw ? _("iCalendar") : _("Fields")));
  }
  gtk_box_pack_start(GTK_BOX(content), pages, TRUE, TRUE, 0);
  gtk_dialog_set_default_response(GTK_DIALOG(e->conflict), GTK_RESPONSE_CANCEL);
  g_signal_connect(e->conflict, "response", G_CALLBACK(conflict_response), e); g_signal_connect(e->conflict, "destroy", G_CALLBACK(conflict_destroyed), e);
  fit_conflict_actions(e->conflict);gtk_widget_show_all(e->conflict);
}
static void scope_changed(GtkComboBox *combo, Editor *e) {
  gint index = gtk_combo_box_get_active(combo);
  if (e->setting_scope || e->create || index == e->scope_index || index < 0) return;
  if (e->split_plan && *e->split_plan) { scope_set(e, e->scope_index); return; }
  g_autoptr(GError) error = NULL;
  g_autoptr(ICalComponent) draft = current_draft(e, &error);
  if (!draft) { gtk_label_set_text(GTK_LABEL(e->error), error->message); scope_set(e, e->scope_index); return; }
  g_autofree gchar *before = cwc_component_serialize(e->base), *after = cwc_component_serialize(draft);
  if (g_strcmp0(before, after)) {
    GtkWidget *confirm = gtk_message_dialog_new(GTK_WINDOW(e->dialog), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION,
      GTK_BUTTONS_OK_CANCEL, "%s", _("Load this editing scope and discard unsaved changes?"));
    gtk_dialog_set_default_response(GTK_DIALOG(confirm),GTK_RESPONSE_CANCEL);
    gint answer = gtk_dialog_run(GTK_DIALOG(confirm)); gtk_widget_destroy(confirm);
    if (answer != GTK_RESPONSE_OK) { scope_set(e, e->scope_index); return; }
  }
  Mutation *m = g_new0(Mutation, 1); m->load = TRUE; m->scope_index = index; m->scope = scopes[index];
  m->calendar = g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(e->calendars)));
  if (!m->calendar) { gtk_label_set_text(GTK_LABEL(e->error), _("Calendar is unavailable")); g_free(m); scope_set(e, e->scope_index); return; }
  m->comp = cwc_component_clone(e->occurrence); submit(e, m);
}
static void response(GtkDialog *dialog, gint id, Editor *e) {
  if (id == EXPORT_SAVED) { export_saved(NULL, e); return; }
  if (id != GTK_RESPONSE_ACCEPT && id != GTK_RESPONSE_REJECT) { gtk_widget_destroy(GTK_WIDGET(dialog)); return; }
  if (e->busy || e->conflict || !e->writable) return;
  if (id == GTK_RESPONSE_REJECT && e->split_plan && *e->split_plan) return;
  g_autoptr(GError) error = NULL;
  ICalComponent *comp = id == GTK_RESPONSE_REJECT ? cwc_component_clone(e->base) : current_draft(e, &error);
  const gchar *calendar = gtk_combo_box_get_active_id(GTK_COMBO_BOX(e->calendars));
  if (!comp || !calendar) {
    gtk_label_set_text(GTK_LABEL(e->error), error ? error->message : _("Select a writable calendar")); g_clear_object(&comp); return;
  }
  if (id == GTK_RESPONSE_ACCEPT && e->scope_index == 0 && e_cal_util_component_is_instance(comp) &&
      e_cal_util_component_has_recurrences(comp)) {
    gtk_label_set_text(GTK_LABEL(e->error), _("Recurrence rules apply to the series or future scope")); g_object_unref(comp); return;
  }
  if (id == GTK_RESPONSE_REJECT) {
    GtkWidget *confirm = gtk_message_dialog_new(GTK_WINDOW(dialog), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION,
      GTK_BUTTONS_OK_CANCEL, "%s", _("Delete this event in the selected scope?"));
    gtk_dialog_set_default_response(GTK_DIALOG(confirm),GTK_RESPONSE_CANCEL);
    gint answer = gtk_dialog_run(GTK_DIALOG(confirm)); gtk_widget_destroy(confirm);
    if (answer != GTK_RESPONSE_OK) { g_object_unref(comp); return; }
  }
  Mutation *m = g_new0(Mutation, 1); m->calendar = g_strdup(calendar); m->comp = comp;
  m->create = e->create; m->remove = id == GTK_RESPONSE_REJECT; m->scope = scopes[e->scope_index]; submit(e, m);
}
static void export_saved(GtkButton *button G_GNUC_UNUSED, Editor *e) {
  if (!e->busy && !e->create && e->saved_calendar) cwc_export_series_open(GTK_WINDOW(e->dialog), e->saved_calendar, e->uid);
}
static void transfer_saved(GtkButton *button,Editor *e) {
  gboolean move=GTK_WIDGET(button)==e->move_button;
  if(e->busy || e->create || e->pending_id || (move && !e->writable)) return;
  GCallback callback=g_object_get_data(G_OBJECT(e->dialog),"saved-callback"); gpointer data=g_object_get_data(G_OBJECT(e->dialog),"saved-data");
  cwc_transfer_open(GTK_WINDOW(e->dialog),e->transfer_calendars,e->saved_calendar,e->uid,move,callback,data);
}
static void managed_closed(GtkWidget *dialog,GtkWidget *parent) {
  Editor *e=g_object_get_data(G_OBJECT(parent),"editor"); if(!e || e->destroyed || gtk_widget_in_destruction(parent)) return; busy(e,FALSE);
  if(!cwc_managed_editor_changed(dialog)) return;
  g_autoptr(GError) error=NULL; g_autoptr(ICalComponent) proposal=current_draft(e,&error);
  if(!proposal) { gtk_label_set_text(GTK_LABEL(e->error),error->message); return; }
  Mutation *m=g_new0(Mutation,1); m->calendar=g_strdup(e->saved_calendar); m->comp=cwc_component_clone(e->occurrence); m->proposal=g_steal_pointer(&proposal); m->merge_loaded=TRUE; m->load=TRUE; m->scope=scopes[e->scope_index]; m->scope_index=e->scope_index; submit(e,m);
  GCallback callback=g_object_get_data(G_OBJECT(parent),"saved-callback"); if(callback) ((void(*)(gpointer))callback)(g_object_get_data(G_OBJECT(parent),"saved-data"));
}
static void managed_open(GtkButton *button G_GNUC_UNUSED,Editor *e) {
  if(e->busy || e->create || e->pending_id || e->conflict) return;
  g_autoptr(GError) error=NULL; g_autoptr(ICalComponent) proposal=current_draft(e,&error); if(!proposal) { gtk_label_set_text(GTK_LABEL(e->error),error->message); return; }
  GtkWidget *dialog=cwc_managed_editor_open(GTK_WINDOW(e->dialog),e->saved_calendar,e->uid); busy(e,TRUE); g_signal_connect_object(dialog,"destroy",G_CALLBACK(managed_closed),e->dialog,0);
}
static void destroy(GtkWidget *widget G_GNUC_UNUSED, Editor *e) { e->destroyed = TRUE; g_cancellable_cancel(e->cancel); g_clear_pointer(&e->lease, cwc_outbox_lease_unref); }
static void advanced_alarm(CwcAlarmEditor *alarms G_GNUC_UNUSED, Editor *e) { gtk_notebook_set_current_page(GTK_NOTEBOOK(e->notebook), 1); }
static GtkWidget *open_editor(GtkWindow *parent, CwcSnapshot *snapshot, CwcEvent *event, GDateTime *date, ICalComponent *duplicate,
                            GCallback callback, gpointer data) {
  Editor *e = g_new0(Editor, 1); e->transfer_calendars=cwc_snapshot_copy_calendars(snapshot); e->create = !event || duplicate; e->cancel = g_cancellable_new();
  e->revision = !e->create ? g_strdup(event->revision) : NULL;
  e->saved_calendar = !e->create ? g_strdup(event->calendar_uid) : NULL;
  e->end_zone = event ? cwc_timezone_copy(event->end_zone) : NULL;
  e->repeat_zone = event ? cwc_timezone_copy(event->start_zone) : NULL;
  e->repeat_zone_id = event && event->start_zone ? cwc_component_timezone(event->component) : NULL;
  g_autoptr(GDateTime) now = date ? g_date_time_ref(date) : g_date_time_new_now_local(), end = g_date_time_add_hours(now, 1);
  e->occurrence = duplicate ? g_object_ref(duplicate) : event ? cwc_component_clone(event->component) : cwc_event_build("", now, end, FALSE, NULL);
  if(!event) {
    g_autofree gchar *program=g_find_program_in_path("clock-with-caldav");
    g_autoptr(CwcPreferences) preferences=cwc_preferences_new(program ?: "/usr/bin/clock-with-caldav");
    e->default_timed=cwc_preferences_timed_reminder(preferences);e->default_all_day=cwc_preferences_all_day_reminder(preferences);
    g_autoptr(ICalComponent) alarm=cwc_alarm_default(FALSE,e->default_timed,e->default_all_day);
    e->default_alarm=g_object_ref(alarm);
    i_cal_component_add_component(e->occurrence,alarm);
  }
  e->scope_index = e_cal_util_component_is_instance(e->occurrence) ? 0 : 1;
  e->draft = e->scope_index ? cwc_component_clone(e->occurrence) : cwc_component_single_instance(e->occurrence);
  e->base = cwc_component_clone(e->draft); e->uid = g_strdup(i_cal_component_get_uid(e->draft));
  e->dialog = gtk_dialog_new_with_buttons(duplicate ? _("Duplicate event") : event ? _("Edit event") : _("New event"), parent, GTK_DIALOG_DESTROY_WITH_PARENT,
    _("Cancel"), GTK_RESPONSE_CANCEL, _("Save"), GTK_RESPONSE_ACCEPT, NULL);
  GtkAccelGroup *keys=gtk_accel_group_new();gtk_window_add_accel_group(GTK_WINDOW(e->dialog),keys);
  GtkWidget *save_button=gtk_dialog_get_widget_for_response(GTK_DIALOG(e->dialog),GTK_RESPONSE_ACCEPT);
  gtk_widget_add_accelerator(save_button,"clicked",keys,GDK_KEY_s,GDK_CONTROL_MASK,GTK_ACCEL_VISIBLE);
  gtk_widget_set_tooltip_text(save_button,_("Save (Ctrl+S)"));g_object_unref(keys);
  e->export_button = gtk_dialog_add_button(GTK_DIALOG(e->dialog), _("Export saved series…"), EXPORT_SAVED); gtk_widget_set_name(e->export_button, "event-export-series");
  if (!e->create) gtk_dialog_add_button(GTK_DIALOG(e->dialog), _("Delete"), GTK_RESPONSE_REJECT);
  fit_dialog(e->dialog,parent,680,640);
  g_object_set_data_full(G_OBJECT(e->dialog), "editor", e, editor_free);
  g_object_set_data(G_OBJECT(e->dialog), "saved-callback", callback); g_object_set_data(G_OBJECT(e->dialog), "saved-data", data);
  e->notebook = gtk_notebook_new(); atk_object_set_name(gtk_widget_get_accessible(e->notebook), _("Event")); gtk_widget_set_name(e->notebook, "event-pages");
  GtkWidget *grid = gtk_grid_new(); gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
  gtk_grid_set_row_spacing(GTK_GRID(grid), 8); gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
  GtkWidget *transfer_bar=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6);
  e->copy_button=gtk_button_new_with_label(_("Copy saved series…")); gtk_widget_set_name(e->copy_button,"event-copy-series");
  e->move_button=gtk_button_new_with_label(_("Move saved series…")); gtk_widget_set_name(e->move_button,"event-move-series");
  g_signal_connect(e->copy_button,"clicked",G_CALLBACK(transfer_saved),e); g_signal_connect(e->move_button,"clicked",G_CALLBACK(transfer_saved),e);
  e->managed_button=gtk_button_new_with_label(_("Manage server attachments…")); gtk_widget_set_name(e->managed_button,"event-managed-attachments"); g_signal_connect(e->managed_button,"clicked",G_CALLBACK(managed_open),e); gtk_box_pack_start(GTK_BOX(transfer_bar),e->managed_button,FALSE,FALSE,0);
  gtk_box_pack_start(GTK_BOX(transfer_bar),e->copy_button,FALSE,FALSE,0); gtk_box_pack_start(GTK_BOX(transfer_bar),e->move_button,FALSE,FALSE,0);
  gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(e->dialog))),transfer_bar,FALSE,FALSE,6);
  if(e->create) {
    gtk_widget_set_no_show_all(transfer_bar,TRUE);
    gtk_widget_set_no_show_all(e->export_button,TRUE);gtk_widget_hide(e->export_button);
  }
  e->title = field(GTK_GRID(grid), 0, _("Title"), "event-title");
  e->start = field(GTK_GRID(grid), 1, _("Start"), "event-start");
  e->end = field(GTK_GRID(grid), 2, _("End (exclusive for all-day)"), "event-end");
  cwc_date_time_picker_attach(e->start,_("Start"));cwc_date_time_picker_attach(e->end,_("End (exclusive for all-day)"));
  e->zone=time_zone_field(GTK_GRID(grid),e->start,1,"event-zone",_("Start time zone"));
  e->end_zone_entry=time_zone_field(GTK_GRID(grid),e->end,2,"event-end-zone",_("End time zone"));
  g_signal_connect(e->zone,"changed",G_CALLBACK(zone_changed),e);g_signal_connect(e->end_zone_entry,"changed",G_CALLBACK(zone_changed),e);
  g_signal_connect(e->start,"changed",G_CALLBACK(start_changed),e);g_signal_connect(e->end,"changed",G_CALLBACK(end_changed),e);
  e->all_day = gtk_check_button_new_with_label(_("All day")); gtk_widget_set_name(e->all_day, "event-all-day"); gtk_grid_attach(GTK_GRID(grid), e->all_day, 1, 4, 1, 1);g_signal_connect(e->all_day,"toggled",G_CALLBACK(date_type_changed),e);
  e->location = field(GTK_GRID(grid), 5, _("Location"), "event-location");
  e->url = field(GTK_GRID(grid), 6, _("URL"), "event-url");
  GtkWidget *repeat_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6), *repeat_label = gtk_label_new(_("Recurrence rule")); gtk_label_set_xalign(GTK_LABEL(repeat_label), 0);
  e->repeat = gtk_entry_new(); atk_object_set_name(gtk_widget_get_accessible(e->repeat), _("Recurrence rule")); gtk_widget_set_name(e->repeat, "event-repeat"); gtk_widget_set_hexpand(e->repeat, TRUE); gtk_box_pack_start(GTK_BOX(repeat_box), e->repeat, TRUE, TRUE, 0);
  e->scope = gtk_combo_box_text_new(); atk_object_set_name(gtk_widget_get_accessible(e->scope), _("Apply to")); gtk_widget_set_name(e->scope, "event-scope");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(e->scope), _("This occurrence"));
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(e->scope), _("Entire series"));
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(e->scope), _("This and future occurrences"));
  gtk_combo_box_set_active(GTK_COMBO_BOX(e->scope), e->scope_index);
  gtk_widget_set_sensitive(e->scope, event && e_cal_util_component_is_instance(e->occurrence));
  gtk_widget_set_sensitive(e->repeat, e->scope_index != 0);
  GtkWidget *scope_box=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6),*scope_label=gtk_label_new(_("Apply to"));
  gtk_label_set_mnemonic_widget(GTK_LABEL(scope_label),e->scope);
  gtk_box_pack_start(GTK_BOX(scope_box),scope_label,FALSE,FALSE,0);
  gtk_box_pack_start(GTK_BOX(scope_box),e->scope,FALSE,FALSE,0);
  gtk_widget_set_halign(scope_box,GTK_ALIGN_END);
  gtk_grid_attach(GTK_GRID(grid),scope_box,1,7,1,1);
  if(!e_cal_util_component_is_instance(e->occurrence)) gtk_widget_set_no_show_all(scope_box,TRUE);
  e->repeat_button = gtk_button_new_with_label(_("Configure…")); gtk_widget_set_name(e->repeat_button, "event-repeat-configure"); g_signal_connect(e->repeat_button, "clicked", G_CALLBACK(edit_repeat), e); gtk_box_pack_start(GTK_BOX(repeat_box), e->repeat_button, FALSE, FALSE, 0);
  gtk_label_set_mnemonic_widget(GTK_LABEL(repeat_label), e->repeat); gtk_grid_attach(GTK_GRID(grid), repeat_label, 0, 7, 1, 1); gtk_grid_attach(GTK_GRID(grid), repeat_box, 0, 8, 2, 1);
  gtk_entry_set_placeholder_text(GTK_ENTRY(e->repeat), "FREQ=WEEKLY;BYDAY=MO;COUNT=10");
  e->description = gtk_text_view_new();atk_object_set_name(gtk_widget_get_accessible(e->description),_("Description")); gtk_widget_set_name(e->description, "event-description");
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(e->description), GTK_WRAP_WORD_CHAR);
  GtkWidget *body_scroll = gtk_scrolled_window_new(NULL, NULL); gtk_widget_set_size_request(body_scroll, -1, 100); gtk_container_add(GTK_CONTAINER(body_scroll), e->description);
  gtk_grid_attach(GTK_GRID(grid), gtk_label_new(_("Description")), 0, 9, 1, 1); gtk_grid_attach(GTK_GRID(grid), body_scroll, 1, 9, 1, 1);
  e->calendars = gtk_combo_box_text_new();atk_object_set_name(gtk_widget_get_accessible(e->calendars),_("Calendar")); gtk_widget_set_name(e->calendars, "event-calendar"); const gchar *first = NULL, *preferred = NULL;
  for (guint i = 0; snapshot && i < snapshot->calendars->len; i++) {
    CwcCalendar *cal = snapshot->calendars->pdata[i];
    if (!cal->writable && (e->create || g_strcmp0(cal->uid, event->calendar_uid))) continue;
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(e->calendars), cal->uid, cal->name); if (!first) first = cal->uid;
    if (cal->writable && cal->default_calendar) preferred = cal->uid;
    if (!e->create && !g_strcmp0(cal->uid, event->calendar_uid)) e->writable = cal->writable;
    else if (e->create && cal->writable) e->writable = TRUE;
  }
  if(!event || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(e->calendars),event->calendar_uid)) {
    if(e->create && first) gtk_combo_box_set_active_id(GTK_COMBO_BOX(e->calendars),preferred ?: first);
  }
  gtk_widget_set_sensitive(e->calendars,e->create);
  gtk_grid_attach(GTK_GRID(grid), gtk_label_new(_("Calendar")), 0, 10, 1, 1); gtk_grid_attach(GTK_GRID(grid), e->calendars, 1, 10, 1, 1);
  e->alarms = cwc_alarm_editor_new(); gtk_widget_set_name(e->alarms, "event-reminders"); g_signal_connect(e->alarms, "advanced", G_CALLBACK(advanced_alarm), e);
  GtkWidget *reminders = gtk_frame_new(_("Reminders")); gtk_container_add(GTK_CONTAINER(reminders), e->alarms); gtk_grid_attach(GTK_GRID(grid), reminders, 0, 11, 2, 1);
  e->details = cwc_details_editor_new();
  GtkWidget *details = gtk_expander_new(_("Details")); gtk_widget_set_name(details, "event-details"); gtk_container_add(GTK_CONTAINER(details), e->details); gtk_grid_attach(GTK_GRID(grid), details, 0, 12, 2, 1);
  e->attachments=cwc_attachment_editor_new(); GtkWidget *attachments=gtk_expander_new(_("Attachments")); gtk_widget_set_name(attachments,"event-attachments"); gtk_container_add(GTK_CONTAINER(attachments),e->attachments); gtk_grid_attach(GTK_GRID(grid),attachments,0,14,2,1);
  GtkWidget *form_scroll = gtk_scrolled_window_new(NULL, NULL); gtk_container_add(GTK_CONTAINER(form_scroll), grid);
  gtk_notebook_append_page(GTK_NOTEBOOK(e->notebook), form_scroll, gtk_label_new(_("Event")));
  GtkWidget *raw_scroll = gtk_scrolled_window_new(NULL, NULL), *text = gtk_text_view_new();
  atk_object_set_name(gtk_widget_get_accessible(text), _("iCalendar")); gtk_widget_set_name(text, "event-icalendar"); gtk_text_view_set_monospace(GTK_TEXT_VIEW(text), TRUE); e->raw = gtk_text_view_get_buffer(GTK_TEXT_VIEW(text));
  gtk_container_add(GTK_CONTAINER(raw_scroll), text); gtk_notebook_append_page(GTK_NOTEBOOK(e->notebook), raw_scroll, gtk_label_new(_("iCalendar")));
  e->error = gtk_label_new(NULL); gtk_widget_set_name(e->error, "event-error"); gtk_label_set_line_wrap(GTK_LABEL(e->error), TRUE);
  GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(e->dialog)); gtk_box_pack_start(GTK_BOX(content), e->notebook, TRUE, TRUE, 0); gtk_box_pack_start(GTK_BOX(content), e->error, FALSE, FALSE, 8);
  fill(e);
  busy(e, FALSE);
  if(e->default_alarm)e->default_alarm_generation=cwc_alarm_editor_generation(CWC_ALARM_EDITOR(e->alarms));
  g_signal_connect(e->notebook, "switch-page", G_CALLBACK(page_changed), e);
  g_signal_connect(e->scope, "changed", G_CALLBACK(scope_changed), e);
  g_signal_connect(e->dialog, "response", G_CALLBACK(response), e); g_signal_connect(e->dialog, "destroy", G_CALLBACK(destroy), e);
  gtk_widget_show_all(e->dialog); gtk_widget_grab_focus(e->title); return e->dialog;
}
GtkWidget *cwc_editor_open(GtkWindow *parent,CwcSnapshot *snapshot,CwcEvent *event,GDateTime *date,GCallback callback,gpointer data) {
  return open_editor(parent,snapshot,event,date,NULL,callback,data);
}
GtkWidget *cwc_editor_duplicate(GtkWindow *parent,CwcSnapshot *snapshot,CwcEvent *event,ICalComponent *placement,GCallback callback,gpointer data) {
  /* A calendar cell denotes one occurrence. A new personal event owns its
   * identity, reminders and sync state independently of the source series. */
  g_autoptr(ICalComponent) copy=cwc_component_clone(placement ?: event->component);
  const ICalPropertyKind remove[]={I_CAL_RECURRENCEID_PROPERTY,I_CAL_RRULE_PROPERTY,I_CAL_RDATE_PROPERTY,
    I_CAL_EXRULE_PROPERTY,I_CAL_EXDATE_PROPERTY,I_CAL_CREATED_PROPERTY,I_CAL_LASTMODIFIED_PROPERTY,
    I_CAL_SEQUENCE_PROPERTY,I_CAL_ATTENDEE_PROPERTY,I_CAL_ORGANIZER_PROPERTY};
  for(guint i=0;i<G_N_ELEMENTS(remove);i++) cwc_component_remove_properties(copy,remove[i]);
  const gchar *metadata[]={"X-EVOLUTION-CALDAV-ETAG","X-CWC-OPERATION-ID","X-CWC-PENDING-ID","X-CWC-PENDING-STATE"};
  for(guint i=0;i<G_N_ELEMENTS(metadata);i++) e_cal_util_component_remove_x_property(copy,metadata[i]);
  g_autofree gchar *uid=g_uuid_string_random();
  g_autoptr(ICalTime) now=i_cal_time_new_current_with_zone(i_cal_timezone_get_utc_timezone());
  i_cal_component_set_uid(copy,uid);i_cal_component_set_dtstamp(copy,now);
  /* Managed IDs belong to the original server resource. Keep the linked URI. */
  for(ICalProperty *file=i_cal_component_get_first_property(copy,I_CAL_ATTACH_PROPERTY);file;
      file=i_cal_component_get_next_property(copy,I_CAL_ATTACH_PROPERTY)) {
    i_cal_property_remove_parameter_by_kind(file,I_CAL_MANAGEDID_PARAMETER);
    g_object_unref(file);
  }
  for(ICalComponent *alarm=i_cal_component_get_first_component(copy,I_CAL_VALARM_COMPONENT);alarm;
      alarm=i_cal_component_get_next_component(copy,I_CAL_VALARM_COMPONENT)) {
    e_cal_util_component_remove_x_property(alarm,"X-EVOLUTION-ALARM-UID");
    cwc_component_remove_properties(alarm,I_CAL_ACKNOWLEDGED_PROPERTY);
    cwc_component_remove_properties(alarm,I_CAL_UID_PROPERTY);
    g_object_unref(alarm);
  }
  return open_editor(parent,snapshot,event,NULL,copy,callback,data);
}
gboolean cwc_editor_propose_times(GtkWidget *dialog, ICalComponent *proposal, GError **error) {
  Editor *e = g_object_get_data(G_OBJECT(dialog), "editor");
  if (!e || e->busy || !e->writable || !cwc_component_validate(proposal, error)) return FALSE;
  const ICalPropertyKind kinds[] = {I_CAL_DTSTART_PROPERTY, I_CAL_DTEND_PROPERTY, I_CAL_DURATION_PROPERTY};
  for (guint i = 0; i < G_N_ELEMENTS(kinds); i++) {
    cwc_component_remove_properties(e->draft, kinds[i]);
    g_autoptr(ICalProperty) property = i_cal_component_get_first_property(proposal, kinds[i]);
    if (property) { g_autoptr(ICalProperty) copy = cwc_property_clone(property); i_cal_component_add_property(e->draft, copy); }
  }
  fill(e); return TRUE;
}
void cwc_editor_propose_scoped_times(GtkWidget *dialog,ICalComponent *proposal,guint scope) {
  Editor *e=g_object_get_data(G_OBJECT(dialog),"editor");
  if(!e || e->busy || !e->writable || scope>=G_N_ELEMENTS(scopes)) return;
  if(scope==(guint)e->scope_index) {cwc_editor_propose_times(dialog,proposal,NULL);return;}
  Mutation *m=g_new0(Mutation,1);m->load=TRUE;m->placement=TRUE;
  m->scope_index=scope;m->scope=scopes[scope];m->proposal=cwc_component_clone(proposal);
  m->calendar=g_strdup(e->saved_calendar);m->comp=cwc_component_clone(e->occurrence);submit(e,m);
}
GtkWidget *cwc_editor_recover(GtkWindow *parent, CwcSnapshot *snapshot, const CwcPending *pending, GCallback callback, gpointer data) {
  if (pending->availability) return cwc_availability_review_open(parent,pending->id,pending->generation);
  if (pending->move_calendar) return cwc_transfer_review_open(parent,snapshot,pending,callback,data);
  if (pending->resource) return cwc_import_review_open(parent, snapshot, pending, callback, data);
  CwcEvent event = {.calendar_uid=pending->calendar_uid, .component=pending->base ?: pending->draft, .revision=pending->revision};
  GtkWidget *dialog = cwc_editor_open(parent, snapshot, &event, NULL, callback, data);
  Editor *e = g_object_get_data(G_OBJECT(dialog), "editor");
  e->pending_id = g_strdup(pending->id); e->pending_generation = pending->generation;
  gtk_widget_set_sensitive(e->copy_button,FALSE); gtk_widget_set_sensitive(e->move_button,FALSE);
  e->split_plan = g_strdup(pending->split_plan);
  e->scope_index = pending->scope == E_CAL_OBJ_MOD_THIS ? 0 : pending->scope == E_CAL_OBJ_MOD_ALL ? 1 : 2;
  scope_set(e, e->scope_index); set_version(e, pending->base ?: pending->draft, pending->revision, pending->create);
  g_clear_object(&e->draft); e->draft = cwc_component_clone(pending->draft); fill(e);
  gtk_combo_box_set_active_id(GTK_COMBO_BOX(e->calendars), pending->calendar_uid);
  gtk_label_set_text(GTK_LABEL(e->error), e->split_plan && *e->split_plan ? _("A series change is pending. Save to resume it before changing the editing scope or deleting the series.") :
    pending->remove ? _("Pending deletion. Review the event and choose Delete to retry, or Save to retain an edited event.") : _("Recovered draft. Save to retry synchronization."));
  if(!snapshot || !cwc_snapshot_calendar(snapshot,pending->calendar_uid))
    gtk_label_set_text(GTK_LABEL(e->error),_("The original calendar is unavailable. The saved draft can be reviewed and copied from the iCalendar page."));
  g_autoptr(GError) error = NULL; e->lease = cwc_outbox_claim(NULL, pending->id, &error);
  if (e->lease) {
    g_autoptr(CwcPending) current = cwc_outbox_read(NULL, pending->id, &error);
    if (current && current->generation != pending->generation) g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_BUSY, _("Pending operation changed; reload it before editing"));
    if (error) g_clear_pointer(&e->lease, cwc_outbox_lease_unref);
  }
  if (!e->lease) { busy(e, TRUE); gtk_label_set_text(GTK_LABEL(e->error), error->message); }
  return dialog;
}
GtkWidget *cwc_editor_open_pending(GtkWindow *parent, CwcSnapshot *snapshot, const gchar *id, GCallback callback, gpointer data) {
  g_autoptr(GError) error = NULL; g_autoptr(CwcPending) pending = cwc_outbox_read(NULL, id, &error);
  if (pending) return cwc_editor_recover(parent, snapshot, pending, callback, data);
  gboolean completed = g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT);
  GtkWidget *dialog = gtk_message_dialog_new(parent, GTK_DIALOG_DESTROY_WITH_PARENT, completed ? GTK_MESSAGE_INFO : GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s",
    completed ? _("This pending change has been completed or discarded. Refresh the calendar to view its current state.") : error->message);
  if (completed && callback) ((void (*)(gpointer))callback)(data);
  g_signal_connect_swapped(dialog, "response", G_CALLBACK(gtk_widget_destroy), dialog); gtk_widget_show(dialog); return dialog;
}
