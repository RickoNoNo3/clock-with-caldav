/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "app/date-calendar.h"
#include "screenshot.h"
#include "app/search.h"
#include "app/window.h"
#include "calendar/search.h"
#include "backends/source-settings.h"
#include <glib/gstdio.h>
#include <libintl.h>
#include <locale.h>
#define T(text) g_dgettext("clock-with-caldav", text)
static guint loads, changes;
static void pump(void) { while (g_main_context_iteration(NULL, FALSE)); }
static void pause_ms(guint ms) { gint64 end = g_get_monotonic_time() + ms*1000; while (g_get_monotonic_time() < end) { pump(); g_usleep(1000); } }
static GtkWidget *named(GtkWidget *root, const gchar *name) {
  if(GTK_IS_MENU_BUTTON(root)) {GtkWidget *menu=GTK_WIDGET(gtk_menu_button_get_popup(GTK_MENU_BUTTON(root)));GtkWidget *item=menu ? named(menu,name):NULL;if(item) return item;}

  if (!g_strcmp0(gtk_widget_get_name(root), name)) return root;
  if (GTK_IS_CONTAINER(root)) { GList *children = gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found = NULL; for (GList *it = children; it && !found; it = it->next) found = named(it->data, name); g_list_free(children); return found; }
  return NULL;
}
static GtkWidget *widget(GtkWidget *root, const gchar *name) { GtkWidget *found = named(root, name); g_assert_nonnull(found); return found; }
static void set(GtkWidget *root, const gchar *name, const gchar *text) { gtk_entry_set_text(GTK_ENTRY(widget(root, name)), text); }
static void loaded(GtkWidget *widget G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED) { loads++; }
static void changed(GtkWidget *widget G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED) { changes++; }
static guint count(GtkWidget *search) { GList *rows = gtk_container_get_children(GTK_CONTAINER(widget(search, "event-search-results"))); guint result = 0; for (GList *it = rows; it; it = it->next) if (named(it->data, "search-event-open")) result++; g_list_free(rows); return result; }
static void wait_load(guint before) { gint64 end = g_get_monotonic_time() + 15*G_TIME_SPAN_SECOND; while (loads <= before && g_get_monotonic_time() < end) { pump(); g_usleep(1000); } g_assert_cmpuint(loads, >, before); }
static void wait_count(GtkWidget *search, guint expected) {
  pause_ms(250); gint64 end = g_get_monotonic_time() + 5*G_TIME_SPAN_SECOND;
  while (count(search) != expected && g_get_monotonic_time() < end) { pump(); g_usleep(1000); }
  g_assert_cmpuint(count(search), ==, expected);
}
static void submit(GtkWidget *search) { guint before = loads; gtk_button_clicked(GTK_BUTTON(widget(search, "event-search-submit"))); wait_load(before); }
static GtkWidget *event_action(GtkWidget *search, const gchar *title, const gchar *action) {
  GList *rows = gtk_container_get_children(GTK_CONTAINER(widget(search, "event-search-results"))); GtkWidget *found = NULL;
  for (GList *it = rows; it && !found; it = it->next) {
    GtkWidget *button = named(it->data, action); CwcEvent *event = button ? g_object_get_data(G_OBJECT(button), "event") : NULL;
    if (event && !g_strcmp0(i_cal_component_get_summary(event->component), title)) found = button;
  }
  g_list_free(rows); g_assert_nonnull(found); return found;
}
static GtkWidget *editor(void) {
  GList *windows = gtk_window_list_toplevels(); GtkWidget *found = NULL;
  for (GList *it = windows; it && !found; it = it->next) if (named(it->data, "event-title")) found = it->data;
  g_list_free(windows); g_assert_nonnull(found); return found;
}
static void save_event(ECalClient *client, const gchar *title, gint year, gint month, gint day, gboolean all_day, guint repeat) {
  g_autoptr(GDateTime) start = g_date_time_new_local(year, month, day, all_day ? 0 : 10, 0, 0), end = all_day ? g_date_time_add_days(start, 1) : g_date_time_add_hours(start, 1);
  g_autoptr(GError) error = NULL; g_autoptr(ICalComponent) event = cwc_event_build(title, start, end, all_day, &error); g_assert_no_error(error);
  i_cal_component_set_location(event, "Room ALPHA"); i_cal_component_set_description(event, "Description needle 中文");
  if (repeat) { g_autofree gchar *text = g_strdup_printf("RRULE:FREQ=DAILY;COUNT=%u", repeat); g_autoptr(ICalProperty) rule = i_cal_property_new_from_string(text); i_cal_component_add_property(event, rule); }
  g_assert_true(cwc_calendar_save(client, event, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
}
static void main_loaded(GtkWidget *widget G_GNUC_UNUSED, guint *counter) { (*counter)++; }
static void wait_main(guint *counter, guint before) {
  gint64 end = g_get_monotonic_time() + 10*G_TIME_SPAN_SECOND; while (*counter <= before && g_get_monotonic_time() < end) { pump(); g_usleep(1000); } g_assert_cmpuint(*counter, >, before); pause_ms(200);
}
static void backend_count(ECalClient *client, const gchar *title, guint expected) {
  GSList *list = NULL; g_autoptr(GError) error = NULL; g_assert_true(e_cal_client_get_object_list_sync(client, "#t", &list, NULL, &error)); g_assert_no_error(error);
  guint count = 0; for (GSList *it = list; it; it = it->next) if (!g_strcmp0(i_cal_component_get_summary(it->data), title)) count++;
  g_slist_free_full(list, g_object_unref); g_assert_cmpuint(count, ==, expected);
}
static GtkWidget *window_containing(const gchar *name) {
  GList *windows = gtk_window_list_toplevels(); GtkWidget *found = NULL;
  for (GList *it = windows; it && !found; it = it->next) if (named(it->data, name)) found = it->data;
  g_list_free(windows); g_assert_nonnull(found); return found;
}
static void visibility(GtkWidget *main, GtkWidget *search, ESource *source, gboolean visible) {
  gtk_menu_item_activate(GTK_MENU_ITEM(widget(main, "calendar-accounts-open"))); GtkWidget *accounts = window_containing("accounts-list");
  gint64 end = g_get_monotonic_time() + 10*G_TIME_SPAN_SECOND; while ((!gtk_widget_get_sensitive(accounts) || !gtk_widget_get_sensitive(widget(accounts,"accounts-controls"))) && g_get_monotonic_time() < end) { pump(); g_usleep(1000); }
  GtkListBox *list = GTK_LIST_BOX(widget(accounts, "accounts-list")); GList *rows = gtk_container_get_children(GTK_CONTAINER(list)); GtkListBoxRow *selected = NULL;
  for (GList *it = rows; it; it = it->next) if (e_source_equal(source, g_object_get_data(G_OBJECT(it->data), "source"))) selected = it->data;
  g_list_free(rows); g_assert_nonnull(selected); gtk_list_box_select_row(list, selected);
  gtk_button_clicked(GTK_BUTTON(widget(accounts, "accounts-settings"))); pump(); GtkWidget *properties = window_containing("source-selected"); g_object_ref(properties);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(properties, "source-selected")), visible); guint before = loads; gtk_dialog_response(GTK_DIALOG(properties), GTK_RESPONSE_ACCEPT); wait_load(before);
  g_assert_false(gtk_widget_get_visible(properties)); g_object_unref(properties); gtk_widget_destroy(accounts); wait_count(search, visible ? 3 : 2);
}
static gboolean confirm(gpointer data G_GNUC_UNUSED) {
  GList *windows = gtk_window_list_toplevels(); gboolean found = FALSE;
  for (GList *it = windows; it; it = it->next) if (GTK_IS_MESSAGE_DIALOG(it->data)) { gtk_dialog_response(GTK_DIALOG(it->data), GTK_RESPONSE_OK); found = TRUE; break; }
  g_list_free(windows); return found ? G_SOURCE_REMOVE : G_SOURCE_CONTINUE;
}
static void wait_changed(guint before) { gint64 end = g_get_monotonic_time() + 15*G_TIME_SPAN_SECOND; while (changes <= before && g_get_monotonic_time() < end) { pump(); g_usleep(1000); } g_assert_cmpuint(changes, >, before); }
static void workflow(void) {
  g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  const gchar *url = g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) work = url ? cwc_calendar_create_dav(registry, "Search work", url, g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error) : cwc_calendar_create_local(registry, "Search work", NULL, &error), home = cwc_calendar_create_local(registry, "Search home", NULL, &error), hidden = cwc_calendar_create_local(registry, "Hidden calendar", NULL, &error); g_assert_no_error(error);
  pause_ms(100); g_autoptr(ESource) registered_hidden = e_source_registry_ref_source(registry, e_source_get_uid(hidden)); g_assert_nonnull(registered_hidden);
  ESourceSelectable *selection = e_source_get_extension(registered_hidden, E_SOURCE_EXTENSION_CALENDAR); e_source_selectable_set_selected(selection, FALSE); gboolean written = e_source_write_sync(registered_hidden, NULL, &error); g_assert_no_error(error); g_assert_true(written);
  g_autoptr(ECalClient) a = cwc_calendar_connect(work, NULL, &error), b = cwc_calendar_connect(home, NULL, &error), c = cwc_calendar_connect(hidden, NULL, &error); g_assert_no_error(error);
  save_event(a, "Résumé meeting", 2026, 1, 20, FALSE, 2); save_event(b, "Straße holiday", 2026, 12, 31, TRUE, FALSE); save_event(a, "Next year", 2027, 1, 1, FALSE, FALSE); save_event(c, "Hidden secret", 2026, 6, 1, FALSE, FALSE);
  g_autoptr(GtkApplication) app = gtk_application_new("org.xfce.ClockWithCalDAV.SearchTest", G_APPLICATION_NON_UNIQUE); g_assert_true(g_application_register(G_APPLICATION(app), NULL, &error)); g_assert_no_error(error);
  GtkWidget *main = cwc_window_new(app); guint main_loads = 0; g_signal_connect(main, "calendar-loaded", G_CALLBACK(main_loaded), &main_loads); g_object_ref(main); cwc_window_set_date(CWC_WINDOW(main), "2026-11-19"); gtk_widget_show_all(main); pause_ms(250);
  GtkToggleButton *toggle=GTK_TOGGLE_BUTTON(widget(main,"calendar-search-toggle"));
  g_assert_false(gtk_widget_is_drawable(widget(main,"calendar-search")));
  gtk_button_clicked(GTK_BUTTON(toggle)); pause_ms(250);
  g_assert_true(gtk_toggle_button_get_active(toggle)); g_assert_true(gtk_widget_is_drawable(widget(main,"calendar-search")));
  set(main,"calendar-search","temporary filter"); gtk_button_clicked(GTK_BUTTON(toggle)); pause_ms(250);
  g_assert_false(gtk_toggle_button_get_active(toggle));g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(main,"calendar-search"))),==,"");
  gtk_button_clicked(GTK_BUTTON(toggle));pause_ms(250);set(main,"calendar-search","Résumé");
  gtk_menu_item_activate(GTK_MENU_ITEM(widget(main, "search-range-open")));
  GList *windows = gtk_window_list_toplevels(); GtkWidget *search = NULL;
  for (GList *it = windows; it; it = it->next) if (CWC_IS_SEARCH_WINDOW(it->data)) search = it->data;
  g_list_free(windows); g_assert_nonnull(search); g_object_ref(search); g_signal_connect(search, "search-loaded", G_CALLBACK(loaded), NULL); g_signal_connect(search, "calendar-changed", G_CALLBACK(changed), NULL);
  wait_load(0); wait_count(search, 2); g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(search, "event-search-query"))), ==, "Résumé"); set(search, "event-search-query", ""); wait_count(search, 3);
  guint reopened = loads; gtk_menu_item_activate(GTK_MENU_ITEM(widget(main, "search-range-open"))); wait_load(reopened); wait_count(search, 2);
  GList *opened = gtk_window_list_toplevels(); guint search_windows = 0; for (GList *it = opened; it; it = it->next) if (CWC_IS_SEARCH_WINDOW(it->data)) search_windows++; g_list_free(opened); g_assert_cmpuint(search_windows, ==, 1);
  set(search, "event-search-query", ""); wait_count(search, 3);
  visibility(main, search, home, FALSE); visibility(main, search, home, TRUE);
  set(search, "event-search-query", "RE\314\201SUME\314\201"); wait_count(search, 2);
  set(search, "event-search-query", "alpha"); wait_count(search, 3);
  set(search, "event-search-query", "中文"); wait_count(search, 3);
  set(search, "event-search-query", "STRASSE"); wait_count(search, 1);
  set(search, "event-search-query", "");
  g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget(search, "event-search-calendar")), e_source_get_uid(work))); wait_count(search, 2);
  g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget(search, "event-search-calendar")), e_source_get_uid(home))); wait_count(search, 1);
  g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget(search, "event-search-calendar")), "")); wait_count(search, 3);
  GList *results = gtk_container_get_children(GTK_CONTAINER(widget(search, "event-search-results"))); GtkWidget *second_instance = NULL;
  for (GList *it = results; it; it = it->next) {
    GtkWidget *button = named(it->data, "search-event-locate"); CwcEvent *event = button ? g_object_get_data(G_OBJECT(button), "event") : NULL;
    g_autoptr(GDateTime) start = event ? g_date_time_new_from_unix_local(event->start) : NULL;
    if (start && g_date_time_get_month(start) == 1 && g_date_time_get_day_of_month(start) == 21) second_instance = button;
  }
  g_list_free(results); g_assert_nonnull(second_instance);
  g_autofree gchar *expected_rid = cwc_component_rid(((CwcEvent *)g_object_get_data(G_OBJECT(second_instance), "event"))->component); g_assert_nonnull(expected_rid);
  guint main_before = main_loads; gtk_button_clicked(GTK_BUTTON(second_instance)); wait_main(&main_loads, main_before);
  GtkWidget *instance_focus = widget(main, "calendar-focused-event"); g_assert_true(gtk_window_get_focus(GTK_WINDOW(main)) == instance_focus);
  g_autofree gchar *located_rid = cwc_component_rid(((CwcEvent *)g_object_get_data(G_OBJECT(instance_focus), "event"))->component); g_assert_cmpstr(located_rid, ==, expected_rid);
  reopened = loads; gtk_menu_item_activate(GTK_MENU_ITEM(widget(main, "search-range-open"))); wait_load(reopened); wait_count(search, 3);
  GtkWidget *from_entry = widget(search, "event-search-from"); g_signal_emit_by_name(from_entry, "icon-press", GTK_ENTRY_ICON_SECONDARY, NULL);
  GtkWidget *picker = g_object_get_data(G_OBJECT(from_entry), "picker"), *popup = g_object_get_data(G_OBJECT(from_entry), "popup");
  cwc_date_calendar_select_month(CWC_DATE_CALENDAR(picker), 1, 2028); cwc_date_calendar_select_day(CWC_DATE_CALENDAR(picker), 29); gtk_button_clicked(GTK_BUTTON(widget(popup, "event-search-from-pick")));
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(from_entry)), ==, "2028-02-29");
  const gchar *invalid[] = {"2026-02-29", "2026-00-01", "2026-13-01", "2026-12-32", "2026-2-01", "invalid"};
  for (guint i = 0; i < G_N_ELEMENTS(invalid); i++) { set(search, "event-search-from", invalid[i]); g_assert_cmpuint(count(search), ==, 0); gtk_button_clicked(GTK_BUTTON(widget(search, "event-search-submit"))); g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(search, "event-search-status"))), ==, T("Choose a valid date range (YYYY-MM-DD)")); }
  set(search, "event-search-from", "2027-01-02"); gtk_button_clicked(GTK_BUTTON(widget(search, "event-search-submit"))); g_assert_cmpuint(count(search), ==, 0);
  set(search, "event-search-from", "2026-01-01"); set(search, "event-search-through", "2026-12-30"); submit(search); wait_count(search, 2);
  set(search, "event-search-through", "2026-12-31"); submit(search); wait_count(search, 3);
  set(search, "event-search-through", "2027-01-01"); submit(search); wait_count(search, 4);
  const gchar *artifacts = g_getenv("CWC_TEST_ARTIFACTS");
  if (artifacts) { gtk_window_present(GTK_WINDOW(search)); pause_ms(150); gint w, h; gtk_window_get_size(GTK_WINDOW(search), &w, &h); g_autoptr(GdkPixbuf) image = cwc_test_pixbuf_from_window(gtk_widget_get_window(search), 0, 0, w, h); g_autofree gchar *path = g_build_filename(artifacts, g_getenv("CWC_TEST_LOCALEDIR") ? "search-results-zh.png" : "search-results.png", NULL); g_assert_true(gdk_pixbuf_save(image, path, "png", &error, NULL)); g_assert_no_error(error); }
  gtk_button_clicked(GTK_BUTTON(event_action(search, "Next year", "search-event-open"))); GtkWidget *dialog = editor(); g_object_ref(dialog); set(dialog, "event-title", "Edited search result"); guint before = changes; gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT); wait_changed(before); g_object_unref(dialog); wait_count(search, 4); backend_count(a, "Edited search result", 1);
  gtk_button_clicked(GTK_BUTTON(event_action(search, "Edited search result", "search-event-locate"))); pause_ms(400); g_assert_false(gtk_widget_get_visible(search));
  GtkWidget *timeline = widget(main, "calendar-timeline"); g_assert_nonnull(timeline);
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(main, "calendar-search"))), ==, "");
  g_assert_cmpfloat(gtk_adjustment_get_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline))), >=, 500);
  g_assert_cmpfloat(gtk_adjustment_get_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline))), <=, 600);
  GtkWidget *focused = widget(main, "calendar-focused-event"); g_assert_true(gtk_window_get_focus(GTK_WINDOW(main)) == focused);
  CwcEvent *selected_event = g_object_get_data(G_OBJECT(focused), "event"); g_assert_cmpstr(i_cal_component_get_summary(selected_event->component), ==, "Edited search result");
  if (artifacts) { pause_ms(100); gint width, height; gtk_window_get_size(GTK_WINDOW(main), &width, &height); g_autoptr(GdkPixbuf) image = cwc_test_pixbuf_from_window(gtk_widget_get_window(main), 0, 0, width, height); g_autofree gchar *path = g_build_filename(artifacts, g_getenv("CWC_TEST_LOCALEDIR") ? "search-location-zh.png" : "search-location.png", NULL); g_assert_true(gdk_pixbuf_save(image, path, "png", &error, NULL)); g_assert_no_error(error); } gtk_widget_show_all(search);
  gtk_button_clicked(GTK_BUTTON(event_action(search, "Edited search result", "search-event-open"))); dialog = editor(); g_object_ref(dialog); before = changes; g_timeout_add(20, confirm, NULL); gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_REJECT); wait_changed(before); g_object_unref(dialog); wait_count(search, 3); backend_count(a, "Edited search result", 0);
  save_event(a, "Stale search item", 2027, 1, 1, FALSE, 0); submit(search); wait_count(search, 4);
  GtkWidget *stale = event_action(search, "Stale search item", "search-event-locate"); CwcEvent *stale_event = g_object_get_data(G_OBJECT(stale), "event");
  g_assert_true(cwc_calendar_remove(a, stale_event->component, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  main_before = main_loads; gtk_button_clicked(GTK_BUTTON(stale)); wait_main(&main_loads, main_before);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(main, "calendar-status"))), ==, T("Refresh search results to locate this event."));
  main_before=main_loads; cwc_window_reload(CWC_WINDOW(main)); wait_main(&main_loads,main_before);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(main, "calendar-status"))), ==, T("Refresh search results to locate this event."));
  reopened = loads; gtk_menu_item_activate(GTK_MENU_ITEM(widget(main, "search-range-open"))); wait_load(reopened); wait_count(search, 3);
  g_autoptr(CwcPending) pending = g_new0(CwcPending, 1); pending->calendar_uid = g_strdup(e_source_get_uid(work)); pending->create = TRUE; pending->scope = E_CAL_OBJ_MOD_ALL;
  g_autoptr(GDateTime) start = g_date_time_new_local(2027, 1, 1, 15, 0, 0), end = g_date_time_add_hours(start, 1); pending->draft = cwc_event_build("Pending search draft", start, end, FALSE, &error); g_assert_no_error(error); g_assert_true(cwc_outbox_store(NULL, pending, &error)); g_assert_no_error(error); wait_count(search, 4);
  gtk_button_clicked(GTK_BUTTON(event_action(search, "Pending search draft", "search-event-open"))); dialog = editor(); g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(widget(dialog, "event-title"))), ==, "Pending search draft"); gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
  save_event(a, "Many search results", 2026, 2, 1, FALSE, 120); set(search, "event-search-query", "Many search results"); submit(search); wait_count(search, 50);
  g_autofree gchar *page_status = g_strdup_printf(g_dngettext("clock-with-caldav", "Showing %u of %u matching event", "Showing %u of %u matching events", 120), 50u, 120u);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(search, "event-search-status"))), ==, page_status);
  gtk_button_clicked(GTK_BUTTON(widget(search, "event-search-more"))); wait_count(search, 100); gtk_button_clicked(GTK_BUTTON(widget(search, "event-search-more"))); wait_count(search, 120);
  g_assert_null(named(search, "event-search-more"));
  if (url) {
    g_autoptr(ESource) readonly = cwc_calendar_create_dav(registry, "Read-only search", url, "readonly", "calendar-test-password", NULL, &error); g_assert_no_error(error);
    g_autoptr(ECalClient) ro = cwc_calendar_connect(readonly, NULL, &error); g_assert_no_error(error);
    gint64 ready_by = g_get_monotonic_time() + 10*G_TIME_SPAN_SECOND;
    while (!e_client_is_readonly(E_CLIENT(ro)) && g_get_monotonic_time() < ready_by) { pump(); g_usleep(1000); }
    g_assert_true(e_client_is_readonly(E_CLIENT(ro)));
    submit(search); g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget(search, "event-search-calendar")), e_source_get_uid(readonly))); wait_count(search, 50);
    GtkWidget *open = event_action(search, "Many search results", "search-event-open"); CwcEvent *result = g_object_get_data(G_OBJECT(open), "event"); g_assert_cmpstr(result->calendar_uid, ==, e_source_get_uid(readonly));
    gtk_button_clicked(GTK_BUTTON(open)); dialog = editor(); pause_ms(200);
    g_assert_true(gtk_widget_get_sensitive(widget(dialog, "event-pages")));
    g_assert_false(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT))); g_assert_false(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_REJECT))); gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
  }
  g_autoptr(GDateTime) key_date = g_date_time_new_local(2026, 1, 1, 0, 0, 0);
  GtkWidget *escape = cwc_search_window_new(GTK_WINDOW(main), key_date, ""); g_object_ref(escape); gtk_widget_show_all(escape); pause_ms(100);
  g_assert_true(gdk_test_simulate_key(gtk_widget_get_window(escape), -1, -1, GDK_KEY_Escape, 0, GDK_KEY_PRESS));
  gint64 closed_by = g_get_monotonic_time() + 2*G_TIME_SPAN_SECOND; while (gtk_widget_get_visible(escape) && g_get_monotonic_time() < closed_by) { pump(); g_usleep(1000); }
  g_assert_false(gtk_widget_get_visible(escape)); g_object_unref(escape);
  before = loads; set(search, "event-search-from", "2026-01-01"); gtk_button_clicked(GTK_BUTTON(widget(search, "event-search-submit"))); gtk_button_clicked(GTK_BUTTON(widget(search, "event-search-stop"))); pause_ms(200); g_assert_cmpuint(loads, ==, before); g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(search, "event-search-status"))), ==, T("Search cancelled"));
  g_signal_emit_by_name(main,"accounts-changed");set(search,"event-search-query","cancelled search remains cancelled");pause_ms(200);
  g_assert_cmpuint(loads,==,before);g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(search,"event-search-status"))),==,T("Search cancelled"));
  gtk_button_clicked(GTK_BUTTON(widget(search, "event-search-submit"))); gtk_widget_destroy(main); g_object_unref(main); pause_ms(200); g_assert_false(gtk_widget_get_visible(search)); g_object_unref(search);
  g_autoptr(CwcPending) stored = cwc_outbox_read(NULL, pending->id, &error); g_assert_no_error(error); g_assert_true(cwc_outbox_remove(NULL, stored->id, stored->generation, &error)); g_assert_no_error(error);
}
int main(int argc, char **argv) {
  gtk_test_init(&argc, &argv, NULL);
  cwc_test_prepare_ui_environment();
  const gchar *directory = g_getenv("CWC_TEST_LOCALEDIR");
  if (directory) {
    g_assert_nonnull(setlocale(LC_ALL, "")); bindtextdomain("clock-with-caldav", directory); bind_textdomain_codeset("clock-with-caldav", "UTF-8");
    g_assert_cmpstr(T("Search events"), ==, "搜索日程");
  }
  g_test_add_func("/search/range-filter-edit-locate-and-lifetime", workflow); return g_test_run(); }
