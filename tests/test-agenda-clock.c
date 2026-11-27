/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "app/date-calendar.h"
#include "app/agenda.h"
#include <string.h>

static const gchar *local_id = "UTC";
static GDateTime *instant;
static GSourceFunc periodic;
static gpointer periodic_data;
static guint loaded;

/* Only this executable controls the widget's local zone and wall time. */
GTimeZone *__wrap_g_time_zone_new_local(void) { return g_time_zone_new(local_id); }
GDateTime *__wrap_g_date_time_new_now(GTimeZone *zone) { return g_date_time_to_timezone(instant, zone); }
extern guint __real_g_timeout_add_seconds(guint, GSourceFunc, gpointer);
guint __wrap_g_timeout_add_seconds(guint seconds, GSourceFunc callback, gpointer data) {
  if (seconds == 60) { periodic = callback; periodic_data = data; }
  return __real_g_timeout_add_seconds(seconds, callback, data);
}
static void at(const gchar *iso) {
  g_clear_pointer(&instant, g_date_time_unref);
  instant = g_date_time_new_from_iso8601(iso, NULL);
  g_assert_nonnull(instant);
}
static void pump(void) { while (g_main_context_iteration(NULL, FALSE)); }
static void on_loaded(GtkWidget *widget G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED) { loaded++; }
static void wait_loaded(guint before) {
  gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  while (loaded <= before && g_get_monotonic_time() < deadline) { pump(); g_usleep(1000); }
  g_assert_cmpuint(loaded, >, before);
}
static void tick(void) {
  guint before = loaded;
  g_assert_nonnull(periodic);
  g_assert_true(periodic(periodic_data));
  wait_loaded(before);
}
static void date(GtkWidget *agenda, guint y, guint m, guint d) {
  guint actual_y, actual_m, actual_d;
  cwc_date_calendar_get_date(CWC_DATE_CALENDAR(cwc_agenda_calendar(CWC_AGENDA(agenda))), &actual_y, &actual_m, &actual_d);
  g_assert_cmpuint(actual_y, ==, y); g_assert_cmpuint(actual_m + 1, ==, m); g_assert_cmpuint(actual_d, ==, d);
}
static GtkWidget *named(GtkWidget *root, const gchar *name) {
  if (!g_strcmp0(gtk_widget_get_name(root), name)) return root;
  if (!GTK_IS_CONTAINER(root)) return NULL;
  GList *children = gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found = NULL;
  for (GList *it = children; it && !found; it = it->next) found = named(it->data, name);
  g_list_free(children); return found;
}
static gboolean text(GtkWidget *root, const gchar *value) {
  if (GTK_IS_LABEL(root) && strstr(gtk_label_get_text(GTK_LABEL(root)), value)) return TRUE;
  if (!GTK_IS_CONTAINER(root)) return FALSE;
  GList *children = gtk_container_get_children(GTK_CONTAINER(root)); gboolean found = FALSE;
  for (GList *it = children; it && !found; it = it->next) found = text(it->data, value);
  g_list_free(children); return found;
}
static void select_day(GtkWidget *agenda, guint day) {
  cwc_date_calendar_select_day(CWC_DATE_CALENDAR(cwc_agenda_calendar(CWC_AGENDA(agenda))), day);
  pump();
}
static void finalized(gpointer data, GObject *object G_GNUC_UNUSED) { *(gboolean *)data = TRUE; }
static void runtime(void) {
  g_autoptr(GError) error = NULL;
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) source = cwc_calendar_create_local(registry, "Clock boundary calendar", NULL, &error); g_assert_no_error(error);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  g_autoptr(GDateTime) start = g_date_time_new_utc(2026, 3, 2, 0, 15, 0), end = g_date_time_add_hours(start, 1);
  g_autoptr(ICalComponent) component = cwc_event_build("Boundary appointment", start, end, FALSE, &error); g_assert_no_error(error);
  g_assert_true(cwc_calendar_save(client, component, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  at("2026-03-01T23:30:00Z"); local_id = "UTC";
  GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL), *agenda = cwc_agenda_new(NULL);
  gboolean gone = FALSE; g_object_weak_ref(G_OBJECT(agenda), finalized, &gone);
  gtk_container_add(GTK_CONTAINER(window), agenda);
  g_signal_connect(agenda, "calendar-loaded", G_CALLBACK(on_loaded), NULL);
  guint before = loaded; gtk_widget_show_all(window); wait_loaded(before);
  CwcDateCalendar *cal = CWC_DATE_CALENDAR(cwc_agenda_calendar(CWC_AGENDA(agenda)));
  date(agenda, 2026, 3, 1); g_assert_true(cwc_date_calendar_get_day_is_marked(cal, 2)); g_assert_false(text(agenda, "Boundary appointment"));
  local_id = "America/New_York"; tick(); date(agenda, 2026, 3, 1);
  g_assert_true(text(agenda, "Boundary appointment")); g_assert_true(text(agenda, "19:15:00"));
  g_assert_true(cwc_date_calendar_get_day_is_marked(cal, 1)); g_assert_false(cwc_date_calendar_get_day_is_marked(cal, 2));
  local_id = "Asia/Tokyo"; tick(); date(agenda, 2026, 3, 2);
  g_assert_true(text(agenda, "09:15:00")); g_assert_true(cwc_date_calendar_get_day_is_marked(cal, 2)); g_assert_false(cwc_date_calendar_get_day_is_marked(cal, 1));
  select_day(agenda, 7); local_id = "UTC"; tick(); date(agenda, 2026, 3, 7); g_assert_false(text(agenda, "Boundary appointment"));
  before = loaded; cwc_agenda_set_timezone(CWC_AGENDA(agenda), "UTC"); wait_loaded(before);
  select_day(agenda, 2); g_assert_true(text(agenda, "00:15:00"));
  local_id = "Asia/Tokyo"; tick(); date(agenda, 2026, 3, 2); g_assert_true(text(agenda, "00:15:00"));
  before = loaded; cwc_agenda_set_timezone(CWC_AGENDA(agenda), ""); wait_loaded(before); g_assert_true(text(agenda, "09:15:00"));
  at("2026-03-31T23:59:00Z"); tick(); date(agenda, 2026, 4, 1); g_assert_false(text(agenda, "Boundary appointment"));
  g_assert_false(cwc_date_calendar_get_day_is_marked(cal, 2));
  at("2026-02-28T15:05:00Z"); tick(); date(agenda, 2026, 3, 1); g_assert_true(cwc_date_calendar_get_day_is_marked(cal, 2));
  select_day(agenda, 7); at("2026-05-01T00:00:00Z"); tick(); date(agenda, 2026, 3, 7);
  gtk_widget_hide(window); local_id = "Pacific/Kiritimati"; at("2026-12-31T12:30:00Z");
  before = loaded; gtk_widget_show(window); wait_loaded(before); date(agenda, 2026, 3, 7);
  gtk_button_clicked(GTK_BUTTON(named(agenda, "agenda-today"))); tick(); date(agenda, 2027, 1, 1);
  before = loaded; cwc_agenda_set_timezone(CWC_AGENDA(agenda), "UTC"); wait_loaded(before); date(agenda, 2027, 1, 1);
  gtk_button_clicked(GTK_BUTTON(named(agenda, "agenda-today"))); tick(); date(agenda, 2026, 12, 31);
  /* A new query can finish after the widget has been released. */
  g_assert_true(periodic(periodic_data)); gtk_widget_destroy(window); pump(); g_assert_true(gone);
  g_autoptr(ESource) registered = e_source_registry_ref_source(registry, e_source_get_uid(source));
  g_assert_nonnull(registered);
  gboolean removed = e_source_remove_sync(registered, NULL, &error);
  g_assert_no_error(error); g_assert_true(removed);
  g_test_message("Local-zone refresh, date boundaries, browsing, explicit zone, remap, Today and query cancellation verified");
}
static void civil_dates(void) {
  g_autoptr(GError) error=NULL;
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_local(registry,"Civil dates",NULL,&error);g_assert_no_error(error);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);
  const gchar *resources[]={
    "BEGIN:VEVENT\r\nUID:civil-skipped\r\nSUMMARY:Skipped date appointment\r\nDTSTART;VALUE=DATE:20111230\r\nDTEND;VALUE=DATE:20111231\r\nEND:VEVENT\r\n",
    "BEGIN:VEVENT\r\nUID:civil-following\r\nSUMMARY:Following date appointment\r\nDTSTART;VALUE=DATE:20111231\r\nDTEND;VALUE=DATE:20120101\r\nEND:VEVENT\r\n",
    "BEGIN:VEVENT\r\nUID:civil-midnight\r\nSUMMARY:After midnight appointment\r\nDTSTART:20181105T021500Z\r\nDTEND:20181105T024500Z\r\nEND:VEVENT\r\n"};
  for(guint i=0;i<G_N_ELEMENTS(resources);i++) {
    g_autoptr(ICalComponent) component=i_cal_component_new_from_string(resources[i]);
    g_assert_true(cwc_calendar_save(client,component,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  }
  at("2011-12-29T12:00:00Z");local_id="Pacific/Apia";
  GtkWidget *window=gtk_window_new(GTK_WINDOW_TOPLEVEL),*agenda=cwc_agenda_new("Pacific/Apia");
  gtk_container_add(GTK_CONTAINER(window),agenda);g_signal_connect(agenda,"calendar-loaded",G_CALLBACK(on_loaded),NULL);
  guint before=loaded;gtk_widget_show_all(window);wait_loaded(before);
  CwcDateCalendar *cal=CWC_DATE_CALENDAR(cwc_agenda_calendar(CWC_AGENDA(agenda)));
  select_day(agenda,30);date(agenda,2011,12,30);
  g_assert_true(cwc_date_calendar_get_day_is_marked(cal,30));g_assert_true(text(agenda,"Skipped date appointment"));g_assert_false(text(agenda,"Following date appointment"));
  select_day(agenda,31);g_assert_false(text(agenda,"Skipped date appointment"));g_assert_true(text(agenda,"Following date appointment"));
  before=loaded;cwc_agenda_set_timezone(CWC_AGENDA(agenda),"UTC");wait_loaded(before);select_day(agenda,30);g_assert_true(text(agenda,"Skipped date appointment"));
  at("2018-11-04T12:00:00Z");before=loaded;cwc_date_calendar_select_month(cal,10,2018);wait_loaded(before);
  before=loaded;cwc_agenda_set_timezone(CWC_AGENDA(agenda),"America/Sao_Paulo");wait_loaded(before);
  select_day(agenda,4);g_assert_false(text(agenda,"After midnight appointment"));g_assert_false(cwc_date_calendar_get_day_is_marked(cal,4));
  select_day(agenda,5);g_assert_true(text(agenda,"After midnight appointment"));g_assert_true(cwc_date_calendar_get_day_is_marked(cal,5));
  gtk_widget_destroy(window);pump();
  g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(source));g_assert_nonnull(registered);
  g_assert_true(e_source_remove_sync(registered,NULL,&error));g_assert_no_error(error);
}
int main(int argc, char **argv) {
  gtk_test_init(&argc, &argv, NULL);
  g_test_add_func("/agenda-clock/runtime", runtime);
  g_test_add_func("/agenda-clock/civil-dates",civil_dates);
  gint status = g_test_run(); g_clear_pointer(&instant, g_date_time_unref); return status;
}
