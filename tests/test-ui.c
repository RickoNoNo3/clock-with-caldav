/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/date-calendar.h"
#include "screenshot.h"
#include <locale.h>
#include <libintl.h>
#include "app/window.h"
#include "app/agenda.h"
#include <glib/gstdio.h>
static GtkWidget *window;
static GtkWidget *main_window;
static GMainLoop *loop;
static guint stage;
static gchar *output;
static gchar *calendar_uid;
static CwcPending *pending;
static guint capture_timer;
static gboolean timeout(gpointer data G_GNUC_UNUSED) { g_error("UI test timed out"); return G_SOURCE_REMOVE; }
static void loaded(GtkWidget *, gpointer);
static GtkWidget *find_named(GtkWidget *root,const gchar *name) {
  if(!g_strcmp0(gtk_widget_get_name(root),name)) return root;
  if(GTK_IS_CONTAINER(root)) {GList *children=gtk_container_get_children(GTK_CONTAINER(root));GtkWidget *found=NULL;for(GList *it=children;it && !found;it=it->next) found=find_named(it->data,name);g_list_free(children);return found;}return NULL;
}
static void check_toolbar(GtkWidget *window) {
  GtkWidget *bar=find_named(window,"calendar-toolbar");g_assert_true(GTK_IS_BOX(bar));GList *items=gtk_container_get_children(GTK_CONTAINER(bar));g_assert_cmpuint(g_list_length(items),==,9);
  gint row=-1;for(GList *it=items;it;it=it->next) {GtkAllocation a;gtk_widget_get_allocation(it->data,&a);if(row<0) row=a.y;g_assert_cmpint(a.y,==,row);}g_list_free(items);
  GtkWidget *button=find_named(window,"calendar-menu");g_assert_true(GTK_IS_MENU_BUTTON(button));GtkMenu *menu=gtk_menu_button_get_popup(GTK_MENU_BUTTON(button));g_assert_nonnull(menu);items=gtk_container_get_children(GTK_CONTAINER(menu));g_assert_cmpstr(gtk_widget_get_name(items->data),==,"calendar-accounts-open");g_list_free(items);
  g_assert_false(gtk_widget_is_drawable(find_named(window,"calendar-search")));
}
static gboolean capture(gpointer data G_GNUC_UNUSED) {
  capture_timer = 0;
  if(stage<4) check_toolbar(window);
  gint width, height; gtk_window_get_size(GTK_WINDOW(window), &width, &height);
  g_autoptr(GdkPixbuf) pixbuf = cwc_test_pixbuf_from_window(gtk_widget_get_window(window), 0, 0, width, height);
  g_assert_nonnull(pixbuf);
  const gchar *agenda_names[] = {"agenda.png", "agenda-pending.png", "agenda-cleared.png"};
  g_autofree gchar *name = stage < 4 ? g_strdup_printf("view-%u.png", stage) : g_strdup(agenda_names[stage-4]), *path = g_build_filename(output, name, NULL);
  g_autoptr(GError) error = NULL;
  g_assert_true(gdk_pixbuf_save(pixbuf, path, "png", &error, NULL)); g_assert_no_error(error);
  stage++;
  if (stage < 4) cwc_window_set_view(CWC_WINDOW(window), stage);
  else if (stage == 4) {
    main_window = window; window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    GtkWidget *agenda = cwc_agenda_new(NULL);
    GtkWidget *cal = cwc_agenda_calendar(CWC_AGENDA(agenda));
    cwc_date_calendar_mark_day(CWC_DATE_CALENDAR(cal), 12);
    cwc_date_calendar_select_day(CWC_DATE_CALENDAR(cal), 31);
    cwc_date_calendar_select_month(CWC_DATE_CALENDAR(cal), 1, 2027);
    g_assert_false(cwc_date_calendar_get_day_is_marked(CWC_DATE_CALENDAR(cal), 12));
    guint selected_day; cwc_date_calendar_get_date(CWC_DATE_CALENDAR(cal), NULL, NULL, &selected_day);
    g_assert_cmpuint(selected_day, ==, 28);
    cwc_date_calendar_select_month(CWC_DATE_CALENDAR(cal), 10, 2026); cwc_date_calendar_select_day(CWC_DATE_CALENDAR(cal), 19);
    gtk_container_add(GTK_CONTAINER(window), agenda);
    g_signal_connect(agenda, "calendar-loaded", G_CALLBACK(loaded), NULL); gtk_widget_show_all(window);
  } else if (stage == 5) {
    pending = g_new0(CwcPending, 1); pending->calendar_uid = g_strdup(calendar_uid); pending->create = TRUE; pending->scope = E_CAL_OBJ_MOD_ALL;
    g_autoptr(GDateTime) start = g_date_time_new_local(2026, 11, 20, 11, 0, 0), end = g_date_time_add_hours(start, 1);
    pending->draft = cwc_event_build("Offline draft · 离线草稿", start, end, FALSE, &error); g_assert_no_error(error);
    g_assert_true(cwc_outbox_store(NULL, pending, &error)); g_assert_no_error(error);
    GtkWidget *agenda = gtk_bin_get_child(GTK_BIN(window)); cwc_date_calendar_select_day(CWC_DATE_CALENDAR(cwc_agenda_calendar(CWC_AGENDA(agenda))), 20);
  } else if (stage == 6) {
    g_assert_true(cwc_outbox_remove(NULL, pending->id, pending->generation, &error)); g_assert_no_error(error);
  } else { gtk_widget_destroy(window); gtk_widget_destroy(main_window); g_main_loop_quit(loop); }
  return G_SOURCE_REMOVE;
}
static void loaded(GtkWidget *widget, gpointer data G_GNUC_UNUSED) {
  if (stage >= 4 && !CWC_IS_AGENDA(widget)) return;
  if (CWC_IS_AGENDA(widget)) {
    CwcDateCalendar *cal = CWC_DATE_CALENDAR(cwc_agenda_calendar(CWC_AGENDA(widget)));
    g_assert_true(cwc_date_calendar_get_day_is_marked(cal, 19)); g_assert_false(cwc_date_calendar_get_day_is_marked(cal, 18));
    g_assert_true(cwc_date_calendar_get_day_is_marked(cal, 30));
    g_assert_cmpint(cwc_date_calendar_get_day_is_marked(cal, 20), ==, stage == 5);
  }
  if (!capture_timer) capture_timer = g_timeout_add(200, capture, NULL);
}
int main(int argc, char **argv) {
  gtk_init(&argc, &argv);
  if(g_getenv("CWC_TEST_LOCALEDIR")) {g_assert_nonnull(setlocale(LC_ALL,""));bindtextdomain(GETTEXT_PACKAGE,g_getenv("CWC_TEST_LOCALEDIR"));bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");}
  output = g_strdup(argc > 1 ? argv[1] : "test-artifacts"); g_mkdir_with_parents(output, 0755);
  g_autoptr(GError) error = NULL;
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) source = cwc_calendar_create_local(registry, "UI test calendar", NULL, &error); g_assert_no_error(error);
  calendar_uid = e_source_dup_uid(source);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  const gchar *titles[] = {"Research meeting · 讨论", "Overlapping event", "Lunch", "All-day workshop"};
  for (guint i = 0; i < G_N_ELEMENTS(titles); i++) {
    g_autoptr(GDateTime) start = g_date_time_new_local(2026, 11, 19, i == 3 ? 0 : 9 + i, 0, 0);
    g_autoptr(GDateTime) end = i == 3 ? g_date_time_add_days(start, 1) : g_date_time_add_hours(start, 2);
    g_autoptr(ICalComponent) comp = cwc_event_build(titles[i], start, end, i == 3, &error);
    g_assert_true(cwc_calendar_save(client, comp, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  }
  g_autoptr(GDateTime) month_end = g_date_time_new_local(2026, 11, 30, 12, 0, 0), month_end_finish = g_date_time_add_hours(month_end, 1);
  g_autoptr(ICalComponent) month_end_event = cwc_event_build("Month-end meeting", month_end, month_end_finish, FALSE, &error); g_assert_no_error(error);
  g_assert_true(cwc_calendar_save(client, month_end_event, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GtkApplication) app = gtk_application_new("org.xfce.ClockWithCalDAV.UITest", G_APPLICATION_NON_UNIQUE);
  g_assert_true(g_application_register(G_APPLICATION(app), NULL, &error)); g_assert_no_error(error);
  window = cwc_window_new(app); cwc_window_set_date(CWC_WINDOW(window), "2026-11-19"); cwc_window_set_view(CWC_WINDOW(window), 0);
  gtk_widget_show_all(window); g_signal_connect(window, "calendar-loaded", G_CALLBACK(loaded), NULL);
  loop = g_main_loop_new(NULL, FALSE); guint timer = g_timeout_add_seconds(60, timeout, NULL);
  g_main_loop_run(loop); g_source_remove(timer); g_main_loop_unref(loop); g_free(output); g_free(calendar_uid); cwc_pending_free(pending);
  return 0;
}
