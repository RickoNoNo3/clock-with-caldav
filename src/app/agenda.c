/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/agenda.h"
#include "app/event-tooltip.h"
#include "calendar/layout.h"
#include "calendar/preferences.h"
#include "calendar/pending-watch.h"
#include "calendar/watch.h"
#include "i18n.h"
struct _CwcAgenda {
  GtkBox parent;
  GtkWidget *calendar, *list, *heading, *status, *body_scroll, *open;
  gint height_limit;
  guint height_idle;
  CwcSnapshot *snapshot;
  GTimeZone *zone;
  GCancellable *cancel;
  CwcPendingWatch *watch, *sync_watch; CwcCalendarWatch *live;
  guint generation, timer;
  gint64 snapshot_start;
  gchar *snapshot_zone;
  gboolean destroyed, local_zone, loading, load_failed;
  guint today_year, today_month, today_day;
};
G_DEFINE_TYPE(CwcAgenda, cwc_agenda, GTK_TYPE_BOX)
static void refresh(CwcAgenda *self);
static void month_changed(GtkCalendar *, CwcAgenda *);
static void day_changed(GtkCalendar *, CwcAgenda *);
static void update_local_zone(CwcAgenda *self) {
  if (self->local_zone) {
    g_clear_pointer(&self->zone, g_time_zone_unref);
    self->zone = g_time_zone_new_local();
  }
}
/* Deselect in the current month before changing the grid. GtkCalendar keeps
 * the selected day across month changes, including days absent from the target. */
static void select_date(CwcAgenda *self,guint year,guint month,guint day) {
  g_signal_handlers_block_by_func(self->calendar,month_changed,self);
  g_signal_handlers_block_by_func(self->calendar,day_changed,self);
  guint old_year,old_month;gtk_calendar_get_date(GTK_CALENDAR(self->calendar),&old_year,&old_month,NULL);
  if(old_year!=year || old_month!=month) {
    gtk_calendar_select_day(GTK_CALENDAR(self->calendar),0);
    gtk_calendar_select_month(GTK_CALENDAR(self->calendar),month,year);
  }
  gtk_calendar_select_day(GTK_CALENDAR(self->calendar),day);
  g_signal_handlers_unblock_by_func(self->calendar,day_changed,self);
  g_signal_handlers_unblock_by_func(self->calendar,month_changed,self);
}
/* Follow the current day while it remains selected; preserve a browsed date.
 * Block calendar handlers so a boundary change produces one coherent query. */
static void update_current_day(CwcAgenda *self) {
  update_local_zone(self);
  g_autoptr(GDateTime) now = g_date_time_new_now(self->zone);
  guint y, m, d;
  gtk_calendar_get_date(GTK_CALENDAR(self->calendar), &y, &m, &d);
  gboolean follow = self->today_year && y == self->today_year &&
    m == self->today_month && d == self->today_day;
  self->today_year = g_date_time_get_year(now);
  self->today_month = g_date_time_get_month(now) - 1;
  self->today_day = g_date_time_get_day_of_month(now);
  if (follow && (y != self->today_year || m != self->today_month || d != self->today_day)) {
    select_date(self,self->today_year,self->today_month,self->today_day);
  }
}
static GDateTime *selected(CwcAgenda *self, guint day_override) {
  guint y, m, d;
  gtk_calendar_get_date(GTK_CALENDAR(self->calendar), &y, &m, &d);
  if (y < 1 || y > 9999) return NULL;
  guint day = day_override ? day_override : CLAMP(d, 1, g_date_get_days_in_month(m+1, y));
  return g_date_time_new_utc(y, m + 1, day, 0, 0, 0);
}
static GDate date_fields(GDateTime *date) {
  GDate fields;g_date_clear(&fields,1);g_date_set_dmy(&fields,g_date_time_get_day_of_month(date),g_date_time_get_month(date),g_date_time_get_year(date));return fields;
}
static GDateTime *date_midnight(CwcAgenda *self,GDateTime *date) {
  GDate fields=date_fields(date);return cwc_layout_wall_time(self->zone,&fields,0,0,FALSE);
}
static gchar *date_string(CwcAgenda *self) {
  g_autoptr(GDateTime) date = selected(self, 0);
  return date ? g_date_time_format(date, "%Y-%m-%d") : NULL;
}
static gboolean launch(const gchar *date, const gchar *calendar, const gchar *uid,
                    const gchar *rid, const gchar *pending, const gchar *new_zone, GtkWindow *parent) {
  const gchar *argv[17]; guint n = 0;
  argv[n++] = CWC_BINDIR "/clock-with-caldav";
  if (date) { argv[n++] = "--date"; argv[n++] = date; }
  if (calendar) { argv[n++] = "--calendar"; argv[n++] = calendar; }
  if (uid) { argv[n++] = "--event"; argv[n++] = uid; }
  if (rid) { argv[n++] = "--rid"; argv[n++] = rid; }
  if (pending) { argv[n++] = "--pending"; argv[n++] = pending; }
  if (new_zone) { argv[n++] = "--new-event"; argv[n++] = "--timezone"; argv[n++] = new_zone; }
  argv[n] = NULL;
  g_autoptr(GError) error = NULL;
  g_autoptr(GSubprocess) proc = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_NONE, &error);
  if (!proc) {
    GtkWidget *dialog = gtk_message_dialog_new(parent, GTK_DIALOG_DESTROY_WITH_PARENT,
      GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", error->message);
    g_signal_connect_swapped(dialog, "response", G_CALLBACK(gtk_widget_destroy), dialog);
    gtk_widget_show(dialog);
  }
  return proc != NULL;
}
void cwc_launch_calendar(const gchar *date, const gchar *calendar, const gchar *uid, const gchar *rid, GtkWindow *parent) {
  launch(date, calendar, uid, rid, NULL, NULL, parent);
}
static void open_calendar(GtkButton *button G_GNUC_UNUSED, CwcAgenda *self) {
  g_autofree gchar *date = date_string(self);
  if (!date) return;
  if (launch(date, NULL, NULL, NULL, NULL, NULL, GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(self)))))
    g_signal_emit_by_name(self, "calendar-launched");
}
static void new_event(CwcAgenda *self) {
  g_autofree gchar *date = date_string(self);
  if (!date) return;
  if (launch(date, NULL, NULL, NULL, NULL, g_time_zone_get_identifier(self->zone),
      GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(self)))))
    g_signal_emit_by_name(self, "calendar-launched");
}
static void today(CwcAgenda *self) {
  update_local_zone(self);
  g_autoptr(GDateTime) now = g_date_time_new_now(self->zone);
  cwc_agenda_select_date(self,g_date_time_get_year(now),g_date_time_get_month(now)-1,g_date_time_get_day_of_month(now));
}
static void open_event(GtkButton *button, CwcAgenda *self) {
  CwcEvent *event = g_object_get_data(G_OBJECT(button), "event");
  g_autofree gchar *date = date_string(self), *rid = cwc_component_rid(event->component);
  if (launch(date, event->pending_id ? NULL : event->calendar_uid, event->pending_id ? NULL : i_cal_component_get_uid(event->component),
    event->pending_id ? NULL : rid, event->pending_id, NULL, GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(self)))))
    g_signal_emit_by_name(self, "calendar-launched");
}
static void clear_children(GtkWidget *child, gpointer data G_GNUC_UNUSED) { gtk_widget_destroy(child); }
static gchar *event_text(const CwcEvent *event,const GDate *date,GTimeZone *zone,
                         const gchar *summary) {
  g_autoptr(GDateTime) utc_start=g_date_time_new_from_unix_utc(event->start),utc_end=g_date_time_new_from_unix_utc(event->end);
  g_autoptr(GDateTime) start=g_date_time_to_timezone(utc_start,zone),end=g_date_time_to_timezone(utc_end,zone);
  GDate first=date_fields(start),last;
  if(event->all_day && cwc_event_date_range(event,&first,&last)) {
    g_date_subtract_days(&last,1);
    g_clear_pointer(&start,g_date_time_unref);g_clear_pointer(&end,g_date_time_unref);
    start=g_date_time_new_utc(g_date_get_year(&first),g_date_get_month(&first),g_date_get_day(&first),0,0,0);
    end=g_date_time_new_utc(g_date_get_year(&last),g_date_get_month(&last),g_date_get_day(&last),0,0,0);
  } else {
    /* DTEND is exclusive; midnight belongs to the preceding day's range. */
    g_autoptr(GDateTime) exclusive=g_date_time_new_from_unix_utc(event->end>event->start ? event->end-1:event->start);
    g_autoptr(GDateTime) local=g_date_time_to_timezone(exclusive,zone);last=date_fields(local);
  }
  gboolean before=g_date_compare(&first,date)<0,after=g_date_compare(&last,date)>0;
  g_autoptr(GString) notes=g_string_new(NULL);
  if(before) g_string_append(notes,_("From previous day"));
  if(after) {if(notes->len) g_string_append(notes," · ");g_string_append(notes,_("Continues tomorrow"));}
  gchar *time=NULL;
  if(event->all_day) time=g_strdup("");
  else if(before) {
    GDate end_date=date_fields(end);
    if(after) time=g_strdup(_("Continues"));
    else if(g_date_compare(&end_date,date)>0) time=g_strdup(_("Until end of day"));
    else {g_autofree gchar *until=g_date_time_format(end,"%X");time=g_strdup_printf(_("Until %s"),until);}
  } else time=g_date_time_format(start,"%X");
  g_autofree gchar *caption=time;
  return g_strdup_printf("%s%s%s%s%s",caption,*caption ? "  ":"",summary,notes->len ? "\n":"",notes->str);
}
static gboolean same_row(const CwcEvent *a,const CwcEvent *b) {
  if(g_strcmp0(a->calendar_uid,b->calendar_uid) ||
     g_strcmp0(i_cal_component_get_uid(a->component),i_cal_component_get_uid(b->component))) return FALSE;
  g_autofree gchar *ar=cwc_component_rid(a->component),*br=cwc_component_rid(b->component);
  return !g_strcmp0(ar,br) && a->start==b->start;
}
static void render(CwcAgenda *self) {
  GtkWidget *window=gtk_widget_get_toplevel(GTK_WIDGET(self));
  GtkWidget *focus=GTK_IS_WINDOW(window) ? gtk_window_get_focus(GTK_WINDOW(window)):NULL;
  CwcEvent *focused=focus ? g_object_get_data(G_OBJECT(focus),"event"):NULL;
  g_autoptr(CwcEvent) previous=focused ? cwc_event_copy(focused):NULL;
  GtkWidget *restore=NULL,*first=NULL;
  gtk_container_foreach(GTK_CONTAINER(self->list), clear_children, NULL);
  gtk_calendar_clear_marks(GTK_CALENDAR(self->calendar));
  g_autoptr(GDateTime) date = selected(self, 0);
  if (!date) return;
  g_autofree gchar *label = g_date_time_format(date, "%A, %x");
  gtk_label_set_text(GTK_LABEL(self->heading), label);
  g_autofree gchar *calendar_name=g_strdup_printf("%s — %s",_("Calendar"),label);
  AtkObject *accessible=gtk_widget_get_accessible(self->calendar);
  atk_object_set_name(accessible,calendar_name);
  atk_object_set_description(accessible,_("Arrow keys select a date; Page Up and Page Down change month."));
  g_autoptr(GDateTime) month = selected(self, 1);
  if (!self->snapshot || self->snapshot_start != g_date_time_to_unix(month) ||
      g_strcmp0(self->snapshot_zone, g_time_zone_get_identifier(self->zone))) {
    if(previous) gtk_widget_grab_focus(self->calendar);
    return;
  }
  GDate selected_date=date_fields(date);
  guint count = 0;
  for (guint i = 0; i < self->snapshot->events->len; i++) {
    CwcEvent *ev = self->snapshot->events->pdata[i];
    for (guint d = 1; d <= 31; d++) {
      g_autoptr(GDateTime) day = g_date_time_add_days(month, d - 1);
      if (g_date_time_get_month(day) != g_date_time_get_month(month)) break;
      GDate fields=date_fields(day);
      if (cwc_event_on_date(ev, &fields, self->zone))
        gtk_calendar_mark_day(GTK_CALENDAR(self->calendar), d);
    }
    if (!cwc_event_on_date(ev, &selected_date, self->zone)) continue;
    const gchar *summary = i_cal_component_get_summary(ev->component);
    g_autofree gchar *pending_summary = ev->pending_id ? g_strdup_printf("%s · %s", ev->pending_blocked ? _("Needs review") : _("Pending"), summary ?: _("Untitled event")) : NULL;
    if (pending_summary) summary = pending_summary;
    CwcCalendar *calendar = cwc_snapshot_calendar(self->snapshot, ev->calendar_uid);
    g_autofree gchar *text=event_text(ev,&selected_date,self->zone,summary ?: _("Untitled event"));
    GtkWidget *row = gtk_button_new_with_label(text);
    if(!first) first=row;
    if(previous && same_row(previous,ev)) restore=row;
    GdkRGBA color;
    if (!calendar || !gdk_rgba_parse(&color, calendar->color ?: "")) gdk_rgba_parse(&color, "#3584e4");
    g_autofree gchar *rgba = gdk_rgba_to_string(&color);
    g_autofree gchar *css = g_strdup_printf("button { border-%s: 4px solid %s; }",
      gtk_widget_get_direction(GTK_WIDGET(self)) == GTK_TEXT_DIR_RTL ? "right" : "left", rgba);
    g_autoptr(GtkCssProvider) provider = gtk_css_provider_new();
    gtk_css_provider_load_from_data(provider, css, -1, NULL);
    gtk_style_context_add_provider(gtk_widget_get_style_context(row), GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    cwc_event_tooltip_attach(row,ev,calendar,self->zone);
    gtk_label_set_xalign(GTK_LABEL(gtk_bin_get_child(GTK_BIN(row))), 0);
    gtk_label_set_ellipsize(GTK_LABEL(gtk_bin_get_child(GTK_BIN(row))), PANGO_ELLIPSIZE_END);
    g_object_set_data_full(G_OBJECT(row), "event", cwc_event_copy(ev), (GDestroyNotify)cwc_event_free);
    g_signal_connect(row, "clicked", G_CALLBACK(open_event), self);
    gtk_box_pack_start(GTK_BOX(self->list), row, FALSE, FALSE, 0);
    count++;
  }
  if (!count) {
    const gchar *empty=(self->load_failed || self->snapshot->state) ? _("No events available for this day") : self->loading ? _("Loading calendars…") : _("No events on this day");
    GtkWidget *label=gtk_label_new(empty);gtk_widget_set_name(label,"agenda-empty");
    gtk_label_set_line_wrap(GTK_LABEL(label),TRUE);
    gtk_box_pack_start(GTK_BOX(self->list),label,FALSE,FALSE,8);
  }
  g_autofree gchar *count_text=g_strdup_printf(dngettext(GETTEXT_PACKAGE,"%u event on this day","%u events on this day",count),count);
  g_autofree gchar *description=g_strjoin("\n",count_text,_("Arrow keys select a date; Page Up and Page Down change month."),NULL);
  atk_object_set_description(accessible,description);
  gtk_widget_show_all(self->list);
  if(previous) gtk_widget_grab_focus(restore ? restore:first ? first:self->calendar);
  gtk_widget_queue_resize(self->calendar);
}
static gboolean calendar_dots(GtkWidget *widget,cairo_t *cr,gpointer data G_GNUC_UNUSED) {
  /* Native day-number padding reserves a small footer for the indicator.
   * The date input window tracks that row geometry and optional week numbers. */
  GdkRectangle area={0};GdkWindow *window=gtk_widget_get_window(widget);if(!window) return FALSE;
  GList *children=gdk_window_get_children(window);
  for(GList *it=children;it;it=it->next) {
    gpointer owner=NULL;gdk_window_get_user_data(it->data,&owner);if(owner!=widget) continue;
    GdkRectangle candidate;gdk_window_get_geometry(it->data,&candidate.x,&candidate.y,&candidate.width,&candidate.height);
    if(candidate.width*candidate.height>area.width*area.height) area=candidate;
  }
  g_list_free(children);if(area.width<=0 || area.height<=0) return FALSE;
  GtkAllocation allocation;gtk_widget_get_allocation(widget,&allocation);area.x-=allocation.x;area.y-=allocation.y;
  GtkCalendar *calendar=GTK_CALENDAR(widget);GtkCalendarDisplayOptions flags=gtk_calendar_get_display_options(calendar);
  gint horizontal=0,vertical=0;gtk_widget_style_get(widget,"horizontal-separation",&horizontal,"vertical-separation",&vertical,NULL);
  gint gap=(flags & GTK_CALENDAR_SHOW_WEEK_NUMBERS) ? horizontal:0;
  gint width=(area.width-gap)/7,height=(area.height-((flags & GTK_CALENDAR_SHOW_DAY_NAMES) ? vertical:0))/6;
  if(width<=0 || height<=0) return FALSE;
  guint year,month,selected;gtk_calendar_get_date(calendar,&year,&month,&selected);
  GDate first;g_date_clear(&first,1);g_date_set_dmy(&first,1,month+1,year);if(!g_date_valid(&first)) return FALSE;
  guint offset=(g_date_get_weekday(&first)%7+7-cwc_locale_week_start())%7;if(!offset) offset=7;
  gboolean rtl=gtk_widget_get_direction(widget)==GTK_TEXT_DIR_RTL;
  for(guint day=1;day<=g_date_get_days_in_month(month+1,year);day++) if(gtk_calendar_get_day_is_marked(calendar,day)) {
    guint cell=offset+day-1,column=cell%7;if(rtl) column=6-column;
    GdkRGBA color;gtk_style_context_get_color(gtk_widget_get_style_context(widget),day==selected ? GTK_STATE_FLAG_SELECTED:GTK_STATE_FLAG_NORMAL,&color);
    gdk_cairo_set_source_rgba(cr,&color);cairo_arc(cr,(rtl ? 0:area.x)+gap+(column+.5)*width,area.y+(cell/7+1)*height-3.5,2.7,0,2*G_PI);cairo_fill(cr);
  }
  return FALSE;
}
typedef struct { GWeakRef widget; guint generation; gint64 start; gchar *zone; } Callback;
static void loaded(GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data) {
  Callback *cb = data;
  g_autoptr(CwcAgenda) self = g_weak_ref_get(&cb->widget);
  g_autoptr(GError) error = NULL;
  CwcSnapshot *snapshot = cwc_snapshot_load_finish(result, &error);
  g_log(GETTEXT_PACKAGE, G_LOG_LEVEL_DEBUG,
    "Agenda generation %u: result received (current %u, destroyed %d, cancelled %d)",
    cb->generation, self ? self->generation : 0, self ? self->destroyed : TRUE,
    g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED));
  if (self && !self->destroyed && cb->generation == self->generation) {
    self->loading=FALSE;
    self->load_failed=FALSE;
    if (snapshot) {
      g_clear_pointer(&self->snapshot, cwc_snapshot_free);
      self->snapshot = snapshot; snapshot = NULL;
      self->snapshot_start = cb->start;
      g_free(self->snapshot_zone); self->snapshot_zone = g_steal_pointer(&cb->zone);
      g_autofree gchar *status = cwc_snapshot_status(self->snapshot); gtk_label_set_text(GTK_LABEL(self->status), status);
      render(self);
      g_signal_emit_by_name(self, "calendar-loaded");
    } else if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
      self->load_failed=TRUE;
      g_autofree gchar *message=g_strdup_printf("%s\n%s",_("Calendar synchronization failed"),error->message);
      gtk_label_set_text(GTK_LABEL(self->status),message);
      render(self);
    }
  }
  cwc_snapshot_free(snapshot);
  g_weak_ref_clear(&cb->widget); g_free(cb->zone); g_free(cb);
}
static void refresh(CwcAgenda *self) {
  if (self->destroyed) return;
  update_current_day(self);
  if (self->cancel) g_cancellable_cancel(self->cancel);
  g_clear_object(&self->cancel); self->cancel = g_cancellable_new();
  g_autoptr(GDateTime) start = selected(self, 1);
  if (!start) return;
  g_autoptr(GDateTime) end = g_date_time_add_months(start, 1);
  if (!start || !end) return;
  self->loading=TRUE;
  render(self);
  g_autofree gchar *previous=self->snapshot ? cwc_snapshot_status(self->snapshot):NULL;
  g_autofree gchar *message=g_strdup_printf("%s%s%s",_("Loading calendars…"),previous && *previous ? "\n":"",previous ?: "");
  gtk_label_set_text(GTK_LABEL(self->status),message);
  Callback *cb = g_new0(Callback, 1); cb->generation = ++self->generation;
  cb->start = g_date_time_to_unix(start);
  cb->zone = g_strdup(g_time_zone_get_identifier(self->zone));
  g_weak_ref_init(&cb->widget, self);
  g_log(GETTEXT_PACKAGE, G_LOG_LEVEL_DEBUG, "Agenda generation %u: loading", cb->generation);
  g_autoptr(GDateTime) begin=date_midnight(self,start),finish=date_midnight(self,end);
  if(!begin || !finish) {g_weak_ref_clear(&cb->widget);g_free(cb->zone);g_free(cb);return;}
  cwc_snapshot_load_async(g_date_time_to_unix(begin), g_date_time_to_unix(finish),
    g_time_zone_get_identifier(self->zone), self->cancel, loaded, cb);
}
static void month_changed(GtkCalendar *cal, CwcAgenda *self) {
  guint year, month, day; gtk_calendar_get_date(cal, &year, &month, &day);
  if (year >= 1 && year <= 9999) {
    guint last = g_date_get_days_in_month(month+1, year);
    if (day > last) gtk_calendar_select_day(cal, last);
  }
  refresh(self);
}
static void day_changed(GtkCalendar *cal G_GNUC_UNUSED, CwcAgenda *self) { render(self); }
static gboolean periodic(gpointer data) { CwcAgenda *self = data; if (gtk_widget_get_mapped(GTK_WIDGET(self))) refresh(self); return G_SOURCE_CONTINUE; }
static void destroy(GtkWidget *widget) {
  CwcAgenda *self = CWC_AGENDA(widget);
  self->destroyed = TRUE;
  if (self->cancel) g_cancellable_cancel(self->cancel);
  g_clear_object(&self->watch);g_clear_object(&self->sync_watch); if(self->live) g_signal_handlers_disconnect_by_data(self->live,self); g_clear_object(&self->live);
  if (self->timer) { g_source_remove(self->timer); self->timer = 0; }
  if(self->height_idle) {g_source_remove(self->height_idle);self->height_idle=0;}
  GTK_WIDGET_CLASS(cwc_agenda_parent_class)->destroy(widget);
}
static void finalize(GObject *object) {
  CwcAgenda *self = CWC_AGENDA(object);
  g_clear_pointer(&self->snapshot, cwc_snapshot_free);
  g_free(self->snapshot_zone);
  g_clear_pointer(&self->zone, g_time_zone_unref);
  g_clear_object(&self->cancel);
  G_OBJECT_CLASS(cwc_agenda_parent_class)->finalize(object);
}
static void cwc_agenda_class_init(CwcAgendaClass *klass) {
  GTK_WIDGET_CLASS(klass)->destroy = destroy;
  G_OBJECT_CLASS(klass)->finalize = finalize;
  g_signal_new("calendar-loaded", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  g_signal_new("calendar-launched", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}
static void pending_changed(CwcPendingWatch *watch G_GNUC_UNUSED, CwcAgenda *self) { if (gtk_widget_get_mapped(GTK_WIDGET(self))) refresh(self); }
static void live_changed(CwcCalendarWatch *watch G_GNUC_UNUSED,CwcAgenda *self) { if(gtk_widget_get_mapped(GTK_WIDGET(self))) refresh(self); }
static gboolean calendar_key(GtkWidget *calendar,GdkEventKey *event,CwcAgenda *self) {
  GdkModifierType modifiers=event->state & gtk_accelerator_get_default_mod_mask();
  if(modifiers & (GDK_MOD1_MASK|GDK_SUPER_MASK|GDK_META_MASK)) return FALSE;
  if(event->keyval==GDK_KEY_Return || event->keyval==GDK_KEY_KP_Enter) {new_event(self);return TRUE;}
  guint y,m,d;gtk_calendar_get_date(GTK_CALENDAR(calendar),&y,&m,&d);
  if(y<1 || y>9999 || !g_date_valid_dmy(d,m+1,y)) return FALSE;
  GDate date;g_date_clear(&date,1);g_date_set_dmy(&date,d,m+1,y);
  gint days=0,months=0;
  switch(event->keyval) {
    case GDK_KEY_Left:case GDK_KEY_KP_Left:days=gtk_widget_get_direction(calendar)==GTK_TEXT_DIR_RTL ? 1:-1;break;
    case GDK_KEY_Right:case GDK_KEY_KP_Right:days=gtk_widget_get_direction(calendar)==GTK_TEXT_DIR_RTL ? -1:1;break;
    case GDK_KEY_Up:case GDK_KEY_KP_Up:days=-7;break;
    case GDK_KEY_Down:case GDK_KEY_KP_Down:days=7;break;
    case GDK_KEY_Page_Up:case GDK_KEY_KP_Page_Up:months=(modifiers&GDK_CONTROL_MASK) ? -12:-1;break;
    case GDK_KEY_Page_Down:case GDK_KEY_KP_Page_Down:months=(modifiers&GDK_CONTROL_MASK) ? 12:1;break;
    case GDK_KEY_Home:case GDK_KEY_KP_Home:if(modifiers&GDK_CONTROL_MASK) {today(self);return TRUE;}g_date_set_day(&date,1);break;
    case GDK_KEY_End:case GDK_KEY_KP_End:g_date_set_day(&date,g_date_get_days_in_month(m+1,y));break;
    default:return FALSE;
  }
  if((modifiers&GDK_CONTROL_MASK) && days) return FALSE;
  if(days) {
    GDate last;g_date_clear(&last,1);g_date_set_dmy(&last,31,12,9999);
    gint64 julian=(gint64)g_date_get_julian(&date)+days;
    if(julian<1 || julian>g_date_get_julian(&last)) return TRUE;
    g_date_set_julian(&date,(guint32)julian);
  }
  if(months) {
    gint index=(gint)(y-1)*12+(gint)m+months;
    if(index<0 || index>=9999*12) return TRUE;
    if(months<0) g_date_subtract_months(&date,-months);else g_date_add_months(&date,months);
  }
  if(g_date_get_year(&date)!=y || g_date_get_month(&date)-1!=m)
    cwc_agenda_select_date(self,g_date_get_year(&date),g_date_get_month(&date)-1,g_date_get_day(&date));
  else gtk_calendar_select_day(GTK_CALENDAR(calendar),g_date_get_day(&date));
  return TRUE;
}
static gboolean refresh_height(gpointer data) {
  CwcAgenda *self=data;self->height_idle=0;
  if(!self->destroyed && self->height_limit) cwc_agenda_set_max_height(self,self->height_limit);
  return G_SOURCE_REMOVE;
}
static void agenda_style_changed(GtkWidget *widget G_GNUC_UNUSED,CwcAgenda *self) {
  if(self->height_limit && !self->height_idle && !self->destroyed)
    self->height_idle=g_idle_add_full(G_PRIORITY_DEFAULT_IDLE,refresh_height,g_object_ref(self),g_object_unref);
}
static void cwc_agenda_init(CwcAgenda *self) {
  gtk_widget_set_direction(GTK_WIDGET(self),cwc_preferences_language_is_rtl() ? GTK_TEXT_DIR_RTL:GTK_TEXT_DIR_LTR);
  cwc_event_tooltip_watch(GTK_WIDGET(self));
  gtk_orientable_set_orientation(GTK_ORIENTABLE(self), GTK_ORIENTATION_VERTICAL);
  gtk_box_set_spacing(GTK_BOX(self), 8);
  gtk_container_set_border_width(GTK_CONTAINER(self), 12);
  GtkWidget *body=gtk_box_new(GTK_ORIENTATION_VERTICAL,8);
  self->body_scroll=gtk_scrolled_window_new(NULL,NULL);gtk_widget_set_name(self->body_scroll,"agenda-body-scroll");
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(self->body_scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(self->body_scroll),TRUE);
  gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(self->body_scroll),TRUE);
  gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(self->body_scroll),1);
  gtk_container_add(GTK_CONTAINER(self->body_scroll),body);gtk_box_pack_start(GTK_BOX(self),self->body_scroll,TRUE,TRUE,0);
  self->zone = g_time_zone_new_local();
  self->calendar = gtk_calendar_new();
  GtkStyleContext *calendar_style=gtk_widget_get_style_context(self->calendar);
  gtk_style_context_add_class(calendar_style,"cwc-agenda-calendar");
  GtkCssProvider *calendar_css=gtk_css_provider_new();
  /* Day padding participates in GTK's native row sizing, leaving the number
   * above a separate indicator footer at every font size and display scale. */
  gtk_css_provider_load_from_data(calendar_css,"calendar.cwc-agenda-calendar.day-number { padding-bottom: 8px; }",-1,NULL);
  gtk_style_context_add_provider(calendar_style,GTK_STYLE_PROVIDER(calendar_css),GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);g_object_unref(calendar_css);
  gtk_widget_set_name(self->calendar, "agenda-calendar");
  g_signal_connect(self->calendar,"key-press-event",G_CALLBACK(calendar_key),self);
  gtk_calendar_set_display_options(GTK_CALENDAR(self->calendar),gtk_calendar_get_display_options(GTK_CALENDAR(self->calendar)) & ~GTK_CALENDAR_SHOW_DETAILS);
  g_signal_connect_after(self->calendar,"draw",G_CALLBACK(calendar_dots),NULL);
  gtk_box_pack_start(GTK_BOX(body), self->calendar, FALSE, FALSE, 0);
  GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *now = gtk_button_new_with_label(_("Today")), *add = gtk_button_new_with_label(_("New event"));
  g_object_set_data(G_OBJECT(self),"language-today",now);g_object_set_data(G_OBJECT(self),"language-new",add);
  gtk_widget_set_name(now, "agenda-today"); gtk_widget_set_name(add, "agenda-new-event");
  g_signal_connect_swapped(now, "clicked", G_CALLBACK(today), self);
  g_signal_connect_swapped(add, "clicked", G_CALLBACK(new_event), self);
  g_signal_connect_swapped(self->calendar, "day-selected-double-click", G_CALLBACK(new_event), self);
  gtk_box_pack_start(GTK_BOX(toolbar), now, FALSE, FALSE, 0);
  gtk_box_pack_end(GTK_BOX(toolbar), add, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(body), toolbar, FALSE, FALSE, 0);
  self->heading = gtk_label_new(NULL);
  gtk_box_pack_start(GTK_BOX(body), self->heading, FALSE, FALSE, 0);
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_widget_set_size_request(scroll, 340, 160);
  self->list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
  atk_object_set_name(gtk_widget_get_accessible(self->list),_("Daily agenda"));
  gtk_container_add(GTK_CONTAINER(scroll), self->list);
  gtk_box_pack_start(GTK_BOX(body), scroll, TRUE, TRUE, 0);
  self->status = gtk_label_new(NULL);
  gtk_widget_set_name(self->status, "agenda-status");
  atk_object_set_role(gtk_widget_get_accessible(self->status),ATK_ROLE_STATUSBAR);
  gtk_label_set_line_wrap(GTK_LABEL(self->status), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(self->status), 42);
  gtk_box_pack_start(GTK_BOX(body), self->status, FALSE, FALSE, 0);
  GtkWidget *open = self->open = gtk_button_new_with_label(_("Open Calendar"));
  gtk_widget_set_name(open,"agenda-open-calendar");
  g_signal_connect(open,"style-updated",G_CALLBACK(agenda_style_changed),self);
  gtk_style_context_add_class(gtk_widget_get_style_context(open), "suggested-action");
  gtk_widget_set_size_request(open, -1, 42);
  gtk_box_pack_start(GTK_BOX(self), open, FALSE, FALSE, 0);
  g_signal_connect(open, "clicked", G_CALLBACK(open_calendar), self);
  g_signal_connect(self->calendar, "month-changed", G_CALLBACK(month_changed), self);
  g_signal_connect(self->calendar, "day-selected", G_CALLBACK(day_changed), self);
  g_signal_connect_swapped(self, "map", G_CALLBACK(refresh), self);
  self->timer = g_timeout_add_seconds(60, periodic, self);
  self->watch = cwc_pending_watch_new(); g_signal_connect(self->watch, "changed", G_CALLBACK(pending_changed), self);
  g_autofree gchar *sync_directory=g_build_filename(g_get_user_cache_dir(),"clock-with-caldav","dav-sync-v1",NULL);
  self->sync_watch=cwc_pending_watch_new_for_directory(sync_directory);
  g_signal_connect(self->sync_watch,"changed",G_CALLBACK(pending_changed),self);
  self->live=cwc_calendar_watch_new(); g_signal_connect_object(self->live,"changed",G_CALLBACK(live_changed),self,0);
}
GtkWidget *cwc_agenda_new(const gchar *zone) {
  CwcAgenda *self = g_object_new(CWC_TYPE_AGENDA, NULL);
  cwc_agenda_set_timezone(self, zone);
  today(self);
  update_current_day(self);
  return GTK_WIDGET(self);
}
GtkWidget *cwc_agenda_calendar(CwcAgenda *self) { return self->calendar; }
void cwc_agenda_set_timezone(CwcAgenda *self, const gchar *zone) {
  self->local_zone = !zone || !*zone;
  g_clear_pointer(&self->zone, g_time_zone_unref);
#if GLIB_CHECK_VERSION(2, 68, 0)
  self->zone = zone && *zone ? g_time_zone_new_identifier(zone) : g_time_zone_new_local();
  if (!self->zone) self->zone = g_time_zone_new_utc();
#else
  self->zone = zone && *zone ? g_time_zone_new(zone) : g_time_zone_new_local();
#endif
  g_autoptr(GDateTime) now = g_date_time_new_now(self->zone);
  self->today_year = g_date_time_get_year(now);
  self->today_month = g_date_time_get_month(now) - 1;
  self->today_day = g_date_time_get_day_of_month(now);
  if (gtk_widget_get_mapped(GTK_WIDGET(self))) refresh(self);
}

void cwc_agenda_set_max_height(CwcAgenda *self,gint height) {
  self->height_limit=MAX(1,height);
  gint minimum,natural;gtk_widget_get_preferred_height(self->open,&minimum,&natural);
  gint available=MAX(1,height-2*(gint)gtk_container_get_border_width(GTK_CONTAINER(self))-natural-gtk_box_get_spacing(GTK_BOX(self)));
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(self->body_scroll),available);
}

void cwc_agenda_select_date(CwcAgenda *self,guint year,guint month,guint day) {
  g_return_if_fail(year>=1 && year<=9999 && month<12 && g_date_valid_dmy(day,month+1,year));
  select_date(self,year,month,day);
  refresh(self);
}

void cwc_agenda_language_changed(CwcAgenda *self) {
  gtk_widget_set_direction(GTK_WIDGET(self),cwc_preferences_language_is_rtl() ? GTK_TEXT_DIR_RTL:GTK_TEXT_DIR_LTR);
  gtk_button_set_label(GTK_BUTTON(g_object_get_data(G_OBJECT(self),"language-today")),_("Today"));
  gtk_button_set_label(GTK_BUTTON(g_object_get_data(G_OBJECT(self),"language-new")),_("New event"));
  gtk_button_set_label(GTK_BUTTON(self->open),_("Open Calendar"));atk_object_set_name(gtk_widget_get_accessible(self->list),_("Daily agenda"));
  render(self);
}
