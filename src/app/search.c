/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/date-calendar.h"
#include "app/search.h"
#include "calendar/search.h"
#include "calendar/pending-watch.h"
#include <glib/gi18n-lib.h>
#include <stdio.h>
typedef enum { SEARCH_EMPTY, SEARCH_LOADING, SEARCH_READY, SEARCH_INVALID, SEARCH_FAILED, SEARCH_CANCELLED, SEARCH_CLOSED } SearchState;
struct _CwcSearchWindow {
  GtkWindow parent;
  GtkWidget *query, *from, *through, *calendars, *list, *status, *errors, *submit, *stop;
  CwcSnapshot *snapshot;
  CwcPendingWatch *watch;
  GCancellable *cancel;
  guint generation, shown;
  SearchState state;
  gboolean destroyed, updating;
};
G_DEFINE_TYPE(CwcSearchWindow, cwc_search_window, GTK_TYPE_WINDOW)
static void search(CwcSearchWindow *);
static void render(CwcSearchWindow *);
static void more(GtkButton *, CwcSearchWindow *);
static void clear_child(GtkWidget *child, gpointer data G_GNUC_UNUSED) { gtk_widget_destroy(child); }
static void busy(CwcSearchWindow *self, gboolean loading) {
  gtk_widget_set_sensitive(self->submit, !loading); gtk_widget_set_sensitive(self->stop, loading); gtk_widget_set_sensitive(self->calendars, !loading);
}
static void cancel(CwcSearchWindow *self) {
  self->generation++;
  if (self->cancel) g_cancellable_cancel(self->cancel);
  g_clear_object(&self->cancel); busy(self, FALSE);
}
static GDateTime *parse_date(const gchar *text) {
  GDate date; if (!cwc_search_date(text, &date)) return NULL;
  return g_date_time_new_local(g_date_get_year(&date), g_date_get_month(&date), g_date_get_day(&date), 0, 0, 0);
}
static void refresh_current(CwcSearchWindow *self) {if(self->state==SEARCH_READY || self->state==SEARCH_LOADING) search(self);}
static void changed(CwcSearchWindow *self) { g_signal_emit_by_name(self, "calendar-changed");refresh_current(self); }
static void open_event(GtkButton *button, CwcSearchWindow *self) {
  CwcEvent *event = g_object_get_data(G_OBJECT(button), "event");
  if (event->pending_id) cwc_editor_open_pending(GTK_WINDOW(self), self->snapshot, event->pending_id, G_CALLBACK(changed), self);
  else cwc_editor_open(GTK_WINDOW(self), self->snapshot, event, NULL, G_CALLBACK(changed), self);
}
static void locate(GtkButton *button, CwcSearchWindow *self) {
  CwcEvent *event = g_object_get_data(G_OBJECT(button), "event"); gint64 start = event->start;
  g_autofree gchar *rid = cwc_component_rid(event->component);
  gtk_widget_hide(GTK_WIDGET(self)); g_signal_emit_by_name(self, "show-event", event->calendar_uid, i_cal_component_get_uid(event->component), rid, start);
}
static GtkWidget *result_row(CwcSearchWindow *self, CwcEvent *event) {
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8), *open = gtk_button_new(), *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_widget_set_name(open, "search-event-open"); gtk_widget_set_hexpand(open, TRUE);
  const gchar *title = i_cal_component_get_summary(event->component) ?: _("Untitled event");
  g_autofree gchar *pending_title = event->pending_id ? g_strdup_printf("%s · %s", event->pending_blocked ? _("Needs review") : _("Pending"), title) : NULL;
  GtkWidget *summary = gtk_label_new(pending_title ?: title); gtk_label_set_xalign(GTK_LABEL(summary), 0); gtk_label_set_line_wrap(GTK_LABEL(summary), TRUE);
  gtk_label_set_line_wrap_mode(GTK_LABEL(summary), PANGO_WRAP_WORD_CHAR);
  atk_object_set_name(gtk_widget_get_accessible(open), pending_title ?: title);
  CwcCalendar *calendar = cwc_snapshot_calendar(self->snapshot, event->calendar_uid);
  g_autoptr(GDateTime) start = g_date_time_new_from_unix_local(event->start), end = g_date_time_new_from_unix_local(event->all_day ? MAX(event->start, event->end-1) : event->end);
  g_autofree gchar *start_text = g_date_time_format(start, event->all_day ? "%x" : "%x %H:%M"), *end_text = g_date_time_format(end, event->all_day ? "%x" : "%x %H:%M");
  g_autofree gchar *detail = g_strdup_printf("%s — %s · %s", start_text, end_text, calendar ? calendar->name : "");
  GtkWidget *label = gtk_label_new(detail); gtk_label_set_xalign(GTK_LABEL(label), 0); gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
  gtk_style_context_add_class(gtk_widget_get_style_context(label), "dim-label");
  gtk_box_pack_start(GTK_BOX(box), summary, FALSE, FALSE, 0); gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0); gtk_container_add(GTK_CONTAINER(open), box);
  GdkRGBA color; if (!calendar || !gdk_rgba_parse(&color, calendar->color ?: "")) gdk_rgba_parse(&color, "#3584e4");
  g_autofree gchar *rgba = gdk_rgba_to_string(&color), *css = g_strdup_printf("button { border-left: 4px solid %s; padding: 8px; }", rgba);
  g_autoptr(GtkCssProvider) provider = gtk_css_provider_new(); gtk_css_provider_load_from_data(provider, css, -1, NULL); gtk_style_context_add_provider(gtk_widget_get_style_context(open), GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  g_object_set_data_full(G_OBJECT(open), "event", cwc_event_copy(event), (GDestroyNotify)cwc_event_free); g_signal_connect(open, "clicked", G_CALLBACK(open_event), self);
  GtkWidget *show = gtk_button_new_with_label(_("Show in calendar")); gtk_widget_set_name(show, "search-event-locate");
  g_object_set_data_full(G_OBJECT(show), "event", cwc_event_copy(event), (GDestroyNotify)cwc_event_free); g_signal_connect(show, "clicked", G_CALLBACK(locate), self);
  gtk_box_pack_start(GTK_BOX(row), open, TRUE, TRUE, 0); gtk_box_pack_start(GTK_BOX(row), show, FALSE, FALSE, 0); return row;
}
static void page(CwcSearchWindow *self) {
  if (!self->snapshot) return;
  guint count = 0, added = 0; const gchar *calendar = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->calendars));
  for (guint i = 0; i < self->snapshot->events->len; i++) {
    CwcEvent *event = self->snapshot->events->pdata[i];
    if ((calendar && *calendar && g_strcmp0(calendar, event->calendar_uid)) || !cwc_event_matches(event, gtk_entry_get_text(GTK_ENTRY(self->query)))) continue;
    if (count++ < self->shown || added >= 50) continue;
    gtk_box_pack_start(GTK_BOX(self->list), result_row(self, event), FALSE, FALSE, 0); added++;
  }
  self->shown += added;
  if (count > self->shown) {
    GtkWidget *button = gtk_button_new_with_label(_("Show more results")); gtk_widget_set_name(button, "event-search-more"); g_signal_connect(button, "clicked", G_CALLBACK(more), self); gtk_box_pack_start(GTK_BOX(self->list), button, FALSE, FALSE, 0);
  }
  g_autofree gchar *status = count > self->shown ? g_strdup_printf(g_dngettext(GETTEXT_PACKAGE, "Showing %u of %u matching event", "Showing %u of %u matching events", count), self->shown, count) : count ? g_strdup_printf(g_dngettext(GETTEXT_PACKAGE, "%u matching event", "%u matching events", count), count) : g_strdup(_("No matching events"));
  gtk_label_set_text(GTK_LABEL(self->status), status); gtk_widget_show_all(self->list);
}
static void more(GtkButton *button, CwcSearchWindow *self) { gtk_widget_destroy(GTK_WIDGET(button)); page(self); }
static void render(CwcSearchWindow *self) {
  gtk_container_foreach(GTK_CONTAINER(self->list), clear_child, NULL); self->shown = 0; page(self);
}

typedef struct { GWeakRef window; guint generation, shown; } Load;
static void loaded(GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data) {
  Load *load = data; g_autoptr(CwcSearchWindow) self = g_weak_ref_get(&load->window); g_autoptr(GError) error = NULL;
  g_autoptr(CwcSnapshot) snapshot = cwc_snapshot_load_finish(result, &error);
  if (self && !self->destroyed && self->generation == load->generation) {
    busy(self, FALSE);
    if (snapshot) {
      self->state=SEARCH_READY;
      self->snapshot = g_steal_pointer(&snapshot); self->updating = TRUE;
      g_autofree gchar *selected = g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->calendars)));
      gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(self->calendars)); gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(self->calendars), "", _("All visible calendars"));
      for (guint i = 0; i < self->snapshot->calendars->len; i++) {
        CwcCalendar *calendar = self->snapshot->calendars->pdata[i]; if (calendar->selected) gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(self->calendars), calendar->uid, calendar->name);
      }
      if (!selected || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(self->calendars), selected)) gtk_combo_box_set_active(GTK_COMBO_BOX(self->calendars), 0);
      self->updating = FALSE;
      g_autofree gchar *status = cwc_snapshot_status(self->snapshot); gtk_label_set_text(GTK_LABEL(self->errors), status); render(self); g_signal_emit_by_name(self, "search-loaded");
    } else if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {self->state=SEARCH_FAILED;gtk_label_set_text(GTK_LABEL(self->status), _("Search failed")); gtk_label_set_text(GTK_LABEL(self->errors), error->message); }
  }
  g_weak_ref_clear(&load->window); g_free(load);
}
static void reset(CwcSearchWindow *self) {
  self->state=SEARCH_EMPTY;
  cancel(self); g_clear_pointer(&self->snapshot, cwc_snapshot_free); gtk_container_foreach(GTK_CONTAINER(self->list), clear_child, NULL); gtk_label_set_text(GTK_LABEL(self->errors), "");
}
static void search(CwcSearchWindow *self) {
  if (self->destroyed) return;
  g_autoptr(GTimeZone) zone = g_time_zone_new_local(); gint64 start, end;
  reset(self);
  if (!cwc_search_bounds(gtk_entry_get_text(GTK_ENTRY(self->from)), gtk_entry_get_text(GTK_ENTRY(self->through)), zone, &start, &end)) {self->state=SEARCH_INVALID;gtk_label_set_text(GTK_LABEL(self->status), _("Choose a valid date range (YYYY-MM-DD)")); return; }
  self->state=SEARCH_LOADING;
  self->cancel = g_cancellable_new(); busy(self, TRUE); gtk_label_set_text(GTK_LABEL(self->status), _("Loading calendars…"));
  Load *load = g_new0(Load, 1); g_weak_ref_init(&load->window, self); load->generation = self->generation;
  cwc_snapshot_load_async(start, end, g_time_zone_get_identifier(zone), self->cancel, loaded, load);
}
static void submit(GtkWidget *button G_GNUC_UNUSED, CwcSearchWindow *self) { search(self); }
static void stop(GtkButton *button G_GNUC_UNUSED, CwcSearchWindow *self) {if(self->state!=SEARCH_LOADING) return;cancel(self);self->state=SEARCH_CANCELLED;gtk_label_set_text(GTK_LABEL(self->status), _("Search cancelled")); }
static void range_changed(GtkEntry *entry G_GNUC_UNUSED, CwcSearchWindow *self) { reset(self); gtk_label_set_text(GTK_LABEL(self->status), _("Press Search to load this date range")); }
static void filter_changed(GtkWidget *widget G_GNUC_UNUSED, CwcSearchWindow *self) { if (!self->updating && self->state==SEARCH_READY) render(self); }
static void picked(CwcDateCalendar *calendar, GtkEntry *entry) {
  guint y, m, d; cwc_date_calendar_get_date(calendar, &y, &m, &d); g_autofree gchar *text = g_strdup_printf("%04u-%02u-%02u", y, m+1, d); gtk_entry_set_text(entry, text);
  GtkWidget *popup = g_object_get_data(G_OBJECT(entry), "popup"); gtk_popover_popdown(GTK_POPOVER(popup));
}
static void choose_picked(GtkButton *button G_GNUC_UNUSED, GtkEntry *entry) { picked(CWC_DATE_CALENDAR(g_object_get_data(G_OBJECT(entry), "picker")), entry); }
static void show_picker(GtkEntry *entry, GtkEntryIconPosition position G_GNUC_UNUSED, GdkEvent *event G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED) {
  GtkWidget *popup = g_object_get_data(G_OBJECT(entry), "popup"), *calendar = g_object_get_data(G_OBJECT(entry), "picker");
  g_autoptr(GDateTime) date = parse_date(gtk_entry_get_text(entry)); if (!date) date = g_date_time_new_now_local();
  cwc_date_calendar_select_month(CWC_DATE_CALENDAR(calendar), g_date_time_get_month(date)-1, g_date_time_get_year(date)); cwc_date_calendar_select_day(CWC_DATE_CALENDAR(calendar), g_date_time_get_day_of_month(date)); gtk_popover_popup(GTK_POPOVER(popup));
}
static GtkWidget *date_entry(CwcSearchWindow *self, GtkGrid *grid, guint row, const gchar *caption, const gchar *name) {
  GtkWidget *label = gtk_label_new(caption), *entry = gtk_entry_new(); gtk_label_set_xalign(GTK_LABEL(label), 0); gtk_label_set_mnemonic_widget(GTK_LABEL(label), entry);
  atk_object_set_name(gtk_widget_get_accessible(entry),caption); gtk_widget_set_name(entry, name); gtk_entry_set_width_chars(GTK_ENTRY(entry), 14); gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "YYYY-MM-DD");
  gtk_entry_set_icon_from_icon_name(GTK_ENTRY(entry), GTK_ENTRY_ICON_SECONDARY, "x-office-calendar-symbolic"); gtk_entry_set_icon_tooltip_text(GTK_ENTRY(entry), GTK_ENTRY_ICON_SECONDARY, _("Choose a date"));
  GtkWidget *popup = gtk_popover_new(entry), *calendar = cwc_date_calendar_new(), *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6), *use = gtk_button_new_with_label(_("Use date"));
  gtk_container_add(GTK_CONTAINER(popup), box); gtk_box_pack_start(GTK_BOX(box), calendar, FALSE, FALSE, 0); gtk_box_pack_start(GTK_BOX(box), use, FALSE, FALSE, 0); gtk_widget_show_all(box);
  g_autofree gchar *choose_name = g_strconcat(name, "-pick", NULL); gtk_widget_set_name(use, choose_name); g_signal_connect(use, "clicked", G_CALLBACK(choose_picked), entry);
  g_object_set_data(G_OBJECT(entry), "popup", popup); g_object_set_data(G_OBJECT(entry), "picker", calendar);
  g_signal_connect(calendar, "day-selected-double-click", G_CALLBACK(picked), entry); g_signal_connect(entry, "icon-press", G_CALLBACK(show_picker), NULL);
  gtk_grid_attach(grid, label, 0, row, 1, 1); gtk_grid_attach(grid, entry, 1, row, 1, 1); g_signal_connect(entry, "activate", G_CALLBACK(submit), self); return entry;
}
static void destroyed(GtkWidget *widget) {
  CwcSearchWindow *self = CWC_SEARCH_WINDOW(widget); if (!self->destroyed) { self->destroyed = TRUE;self->state=SEARCH_CLOSED;cancel(self); g_clear_object(&self->watch); } GTK_WIDGET_CLASS(cwc_search_window_parent_class)->destroy(widget);
}
static void finalize(GObject *object) {
  CwcSearchWindow *self = CWC_SEARCH_WINDOW(object); g_clear_pointer(&self->snapshot, cwc_snapshot_free); g_clear_object(&self->cancel); G_OBJECT_CLASS(cwc_search_window_parent_class)->finalize(object);
}
static gboolean key_press(GtkWidget *widget, GdkEventKey *event) {
  if (event->keyval == GDK_KEY_Escape) { gtk_widget_destroy(widget); return TRUE; }
  return GTK_WIDGET_CLASS(cwc_search_window_parent_class)->key_press_event(widget, event);
}
static void cwc_search_window_class_init(CwcSearchWindowClass *klass) {
  GTK_WIDGET_CLASS(klass)->key_press_event = key_press; GTK_WIDGET_CLASS(klass)->destroy = destroyed; G_OBJECT_CLASS(klass)->finalize = finalize;
  g_signal_new("search-loaded", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  g_signal_new("calendar-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  g_signal_new("show-event", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 4, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_INT64);
}
static void watch_changed(CwcPendingWatch *watch G_GNUC_UNUSED, CwcSearchWindow *self) { refresh_current(self); }
static void cwc_search_window_init(CwcSearchWindow *self) {
  gtk_window_set_title(GTK_WINDOW(self), _("Search events")); gtk_window_set_default_size(GTK_WINDOW(self), 820, 640); gtk_widget_set_name(GTK_WIDGET(self), "event-search-window");
  GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10); gtk_container_set_border_width(GTK_CONTAINER(root), 12); gtk_container_add(GTK_CONTAINER(self), root);
  self->query = gtk_search_entry_new(); atk_object_set_name(gtk_widget_get_accessible(self->query), _("Search text")); gtk_widget_set_name(self->query, "event-search-query"); gtk_entry_set_placeholder_text(GTK_ENTRY(self->query), _("Search title, location and description")); gtk_box_pack_start(GTK_BOX(root), self->query, FALSE, FALSE, 0);
  GtkWidget *options = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12), *dates = gtk_grid_new(); gtk_grid_set_column_spacing(GTK_GRID(dates), 8); gtk_grid_set_row_spacing(GTK_GRID(dates), 6);
  self->from = date_entry(self, GTK_GRID(dates), 0, _("From"), "event-search-from"); self->through = date_entry(self, GTK_GRID(dates), 1, _("Through (inclusive)"), "event-search-through");
  gtk_box_pack_start(GTK_BOX(options), dates, FALSE, FALSE, 0);
  GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6); self->calendars = gtk_combo_box_text_new(); atk_object_set_name(gtk_widget_get_accessible(self->calendars), _("Calendars")); gtk_widget_set_name(self->calendars, "event-search-calendar"); gtk_widget_set_hexpand(self->calendars, TRUE); gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(self->calendars), "", _("All visible calendars")); gtk_combo_box_set_active(GTK_COMBO_BOX(self->calendars), 0);
  gtk_box_pack_start(GTK_BOX(actions), self->calendars, FALSE, FALSE, 0); GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  self->submit = gtk_button_new_with_label(_("Search")); gtk_widget_set_name(self->submit, "event-search-submit"); self->stop = gtk_button_new_with_label(_("Stop")); gtk_widget_set_name(self->stop, "event-search-stop");
  gtk_box_pack_start(GTK_BOX(buttons), self->submit, TRUE, TRUE, 0); gtk_box_pack_start(GTK_BOX(buttons), self->stop, FALSE, FALSE, 0); gtk_box_pack_start(GTK_BOX(actions), buttons, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(options), actions, TRUE, TRUE, 0); gtk_box_pack_start(GTK_BOX(root), options, FALSE, FALSE, 0);
  GtkWidget *zone_hint = gtk_label_new(_("Dates and times use the system time zone.")); gtk_label_set_xalign(GTK_LABEL(zone_hint), 0); gtk_label_set_line_wrap(GTK_LABEL(zone_hint), TRUE); gtk_style_context_add_class(gtk_widget_get_style_context(zone_hint), "dim-label"); gtk_box_pack_start(GTK_BOX(root), zone_hint, FALSE, FALSE, 0);
  self->status = gtk_label_new(NULL); gtk_widget_set_name(self->status, "event-search-status"); gtk_label_set_xalign(GTK_LABEL(self->status), 0); gtk_box_pack_start(GTK_BOX(root), self->status, FALSE, FALSE, 0);
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL); gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  self->list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6); gtk_widget_set_name(self->list, "event-search-results"); gtk_container_add(GTK_CONTAINER(scroll), self->list); gtk_box_pack_start(GTK_BOX(root), scroll, TRUE, TRUE, 0);
  self->errors = gtk_label_new(NULL); gtk_widget_set_name(self->errors, "event-search-error"); gtk_label_set_line_wrap(GTK_LABEL(self->errors), TRUE); gtk_label_set_xalign(GTK_LABEL(self->errors), 0); gtk_box_pack_start(GTK_BOX(root), self->errors, FALSE, FALSE, 0);
  g_signal_connect(self->submit, "clicked", G_CALLBACK(submit), self); g_signal_connect(self->stop, "clicked", G_CALLBACK(stop), self);
  g_signal_connect(self->query, "search-changed", G_CALLBACK(filter_changed), self); g_signal_connect(self->query, "activate", G_CALLBACK(submit), self); g_signal_connect(self->calendars, "changed", G_CALLBACK(filter_changed), self);
  self->watch = cwc_pending_watch_new(); g_signal_connect(self->watch, "changed", G_CALLBACK(watch_changed), self); busy(self, FALSE);
}
static void preferences_changed(GtkWidget *parent G_GNUC_UNUSED, CwcSearchWindow *self) { refresh_current(self); }
GtkWidget *cwc_search_window_new(GtkWindow *parent, GDateTime *date, const gchar *query) {
  CwcSearchWindow *self = g_object_new(CWC_TYPE_SEARCH_WINDOW, NULL);
  gtk_window_set_transient_for(GTK_WINDOW(self), parent); gtk_window_set_destroy_with_parent(GTK_WINDOW(self), TRUE);
  if (parent) {
    gtk_window_set_application(GTK_WINDOW(self), gtk_window_get_application(parent));
    if (g_signal_lookup("accounts-changed", G_OBJECT_TYPE(parent))) g_signal_connect_object(parent, "accounts-changed", G_CALLBACK(preferences_changed), self, 0);
  }
  g_autofree gchar *from = g_strdup_printf("%04d-01-01", g_date_time_get_year(date)), *through = g_strdup_printf("%04d-12-31", g_date_time_get_year(date));
  gtk_entry_set_text(GTK_ENTRY(self->from), from); gtk_entry_set_text(GTK_ENTRY(self->through), through); gtk_entry_set_text(GTK_ENTRY(self->query), query ?: "");
  g_signal_connect(self->from, "changed", G_CALLBACK(range_changed), self); g_signal_connect(self->through, "changed", G_CALLBACK(range_changed), self); search(self); return GTK_WIDGET(self);
}

void cwc_search_window_refresh(CwcSearchWindow *self, const gchar *query) {
  if (query && *query) gtk_entry_set_text(GTK_ENTRY(self->query), query);
  search(self);
}
