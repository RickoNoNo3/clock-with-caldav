/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/proxy.h"
#include "app/window.h"
#include "app/preferences.h"
#include "app/oauth-response.h"
#include "service/reminders.h"
#include "service/authentication.h"
#include "service/synchronization.h"
#include <glib/gi18n-lib.h>
#include <locale.h>
#include <stdio.h>
#include <string.h>
static int command_line(GApplication *app, GApplicationCommandLine *command, gpointer data G_GNUC_UNUSED) {
  GVariantDict *options = g_application_command_line_get_options_dict(command);
  gboolean background = FALSE;
  g_variant_dict_lookup(options, "background", "b", &background);
  gboolean quit = FALSE; g_variant_dict_lookup(options, "quit", "b", &quit);
  if (quit) { g_application_quit(app); return 0; }
  if (background) return 0;
  gboolean preferences=FALSE; g_variant_dict_lookup(options,"preferences","b",&preferences);
  if(preferences) { g_action_group_activate_action(G_ACTION_GROUP(app),"preferences",NULL); return 0; }
  const gchar *date = NULL, *uid = NULL, *calendar = NULL, *rid = NULL, *pending = NULL, *zone_id = NULL;
  gboolean create = FALSE;
  g_variant_dict_lookup(options, "date", "&s", &date);
  g_variant_dict_lookup(options, "event", "&s", &uid);
  g_variant_dict_lookup(options, "pending", "&s", &pending);
  g_variant_dict_lookup(options, "timezone", "&s", &zone_id);
  g_variant_dict_lookup(options, "new-event", "b", &create);
  if ((create && (uid || pending)) || (zone_id && !create)) {
    g_application_command_line_printerr(command, "%s\n", _("Use --new-event with an optional --date and --timezone"));
    return 2;
  }
  g_autoptr(GTimeZone) zone = g_time_zone_new_local();
  if (zone_id) {
    if (g_strcmp0(zone_id, "UTC") && !i_cal_timezone_get_builtin_timezone(zone_id)) {
      g_application_command_line_printerr(command, _("Invalid time zone: %s\n"), zone_id); return 2;
    }
    g_clear_pointer(&zone, g_time_zone_unref);
#if GLIB_CHECK_VERSION(2, 68, 0)
    zone = g_time_zone_new_identifier(zone_id);
#else
    zone = g_time_zone_new(zone_id);
#endif
    if (!zone) { g_application_command_line_printerr(command, _("Invalid time zone: %s\n"), zone_id); return 2; }
  }
  g_autoptr(GDateTime) requested = NULL;
  if (date) {
    gint year, month, day; char trailing;
    if (sscanf(date, "%d-%d-%d%c", &year, &month, &day, &trailing) == 3)
      requested = g_date_time_new(zone, year, month, day, create ? 9 : 0, 0, 0);
    if (!requested) { g_application_command_line_printerr(command, _("Invalid date: %s\n"), date); return 2; }
  } else if (create) {
    g_autoptr(GDateTime) now = g_date_time_new_now(zone);
    requested = g_date_time_new(zone, g_date_time_get_year(now), g_date_time_get_month(now), g_date_time_get_day_of_month(now), 9, 0, 0);
  }
  GtkWindow *window = gtk_application_get_active_window(GTK_APPLICATION(app));
  if (window && !CWC_IS_WINDOW(window)) window = NULL;
  if (!window) {
    for (GList *it = gtk_application_get_windows(GTK_APPLICATION(app)); it; it = it->next)
      if (CWC_IS_WINDOW(it->data)) { window = it->data; break; }
  }
  if (!window) window = GTK_WINDOW(cwc_window_new(GTK_APPLICATION(app)));
  if (date) cwc_window_set_date(CWC_WINDOW(window), date);
  if (create) {
    g_autofree gchar *civil_date = g_date_time_format(requested, "%Y-%m-%d");
    cwc_window_set_date(CWC_WINDOW(window), civil_date);
    cwc_window_create_event(CWC_WINDOW(window), requested);
  }
  if (pending) cwc_window_open_pending(CWC_WINDOW(window), pending);
  if (g_variant_dict_lookup(options, "event", "&s", &uid) && g_variant_dict_lookup(options, "calendar", "&s", &calendar)) {
    g_variant_dict_lookup(options, "rid", "&s", &rid); cwc_window_open_event(CWC_WINDOW(window), calendar, uid, rid);
  }
  gtk_widget_show_all(GTK_WIDGET(window)); gtk_window_present(window); return 0;
}
static void sync_changed(CwcSynchronization *service G_GNUC_UNUSED, GtkApplication *app) {
  for (GList *it = gtk_application_get_windows(app); it; it = it->next) if (CWC_IS_WINDOW(it->data)) cwc_window_reload(CWC_WINDOW(it->data));
}
static void preferences_changed(CwcPreferences *preferences,GApplication *app) {
  if(g_object_get_data(G_OBJECT(app),"stopping")) return;
  const gchar *language=cwc_preferences_language(preferences);
  guint week=cwc_preferences_week_start(preferences)+1;
  if(g_strcmp0(language,g_object_get_data(G_OBJECT(app),"ui-language")) || GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(app),"week-start"))!=week) {
    g_object_set_data(G_OBJECT(app),"week-start",GUINT_TO_POINTER(week));
    gtk_widget_set_default_direction(cwc_preferences_language_is_rtl() ? GTK_TEXT_DIR_RTL:GTK_TEXT_DIR_LTR);
    g_object_set_data_full(G_OBJECT(app),"ui-language",g_strdup(language),g_free);
    for(GList *it=gtk_application_get_windows(GTK_APPLICATION(app));it;it=it->next)
      if(CWC_IS_WINDOW(it->data)) cwc_window_language_changed(CWC_WINDOW(it->data));
  }
  gboolean held=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(app),"background-held"));
  gboolean background=cwc_preferences_background(preferences);
  if(background!=held) {
    g_object_set_data(G_OBJECT(app),"background-held",GINT_TO_POINTER(background));
    if(background) g_application_hold(app); else g_application_release(app);
  }
  ESourceRegistry *registry=g_object_get_data(G_OBJECT(app),"registry");
  CwcReminders *reminders=g_object_get_data(G_OBJECT(app),"reminders");
  if(registry && cwc_preferences_reminders(preferences) && !reminders)
    g_object_set_data_full(G_OBJECT(app),"reminders",cwc_reminders_new(registry),g_object_unref);
  else if(!cwc_preferences_reminders(preferences)) g_object_set_data(G_OBJECT(app),"reminders",NULL);
}
static void preferences_action(GSimpleAction *action G_GNUC_UNUSED,GVariant *parameter G_GNUC_UNUSED,gpointer data) {
  GtkApplication *app=data;
  for(GList *it=gtk_application_get_windows(app);it;it=it->next)
    if(!g_strcmp0(gtk_widget_get_name(it->data),"calendar-preferences")) { gtk_window_present(it->data); return; }
  GtkWidget *window=cwc_preferences_dialog_new(app,g_object_get_data(G_OBJECT(app),"preferences"));
  gtk_widget_show_all(window); gtk_window_present(GTK_WINDOW(window));
}
static void registry_ready(GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data) {
  GApplication *app = data;
  g_autoptr(GError) error = NULL;
  g_autoptr(ESourceRegistry) registry = e_source_registry_new_finish(result, &error);
  if(g_object_get_data(G_OBJECT(app),"stopping")) { g_object_unref(app); return; }
  if (registry) {
    g_object_set_data_full(G_OBJECT(app),"registry",g_object_ref(registry),g_object_unref);
    g_object_set_data_full(G_OBJECT(app), "authentication", cwc_authentication_new(registry), g_object_unref);
    g_object_set_data_full(G_OBJECT(app),"proxy-sync",cwc_proxy_sync_new(registry),g_object_unref);
    CwcSynchronization *sync = cwc_synchronization_new(registry);
    g_signal_connect(sync, "changed", G_CALLBACK(sync_changed), app);
    g_object_set_data_full(G_OBJECT(app), "synchronization", sync, g_object_unref);
    preferences_changed(g_object_get_data(G_OBJECT(app),"preferences"),app);
  }
  else if(!g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) g_warning("Calendar service: %s", error->message);
  g_object_unref(app);
}
static void startup(GApplication *app, gpointer data G_GNUC_UNUSED) {
  CwcPreferences *preferences=g_object_get_data(G_OBJECT(app),"preferences");
  g_signal_connect(preferences,"changed",G_CALLBACK(preferences_changed),app);
  GSimpleAction *action=g_simple_action_new("preferences",NULL);
  g_signal_connect(action,"activate",G_CALLBACK(preferences_action),app);
  g_action_map_add_action(G_ACTION_MAP(app),G_ACTION(action)); g_object_unref(action);
  preferences_changed(preferences,app);
  GCancellable *cancel=g_cancellable_new();
  g_object_set_data_full(G_OBJECT(app),"startup-cancel",cancel,g_object_unref);
  e_source_registry_new(cancel, registry_ready, g_object_ref(app));
}
static void app_shutdown(GApplication *app, gpointer data G_GNUC_UNUSED) {
  g_object_set_data(G_OBJECT(app),"stopping",GINT_TO_POINTER(TRUE));
  CwcPreferences *preferences=g_object_get_data(G_OBJECT(app),"preferences");
  g_signal_handlers_disconnect_by_data(preferences,app);
  g_cancellable_cancel(g_object_get_data(G_OBJECT(app),"startup-cancel"));
  CwcSynchronization *sync = g_object_steal_data(G_OBJECT(app), "synchronization");
  if (sync) { cwc_synchronization_stop(sync); g_object_unref(sync); }
  g_object_set_data(G_OBJECT(app),"reminders",NULL);
  g_object_set_data(G_OBJECT(app),"authentication",NULL);
  g_object_set_data(G_OBJECT(app),"proxy-sync",NULL);
  g_object_set_data(G_OBJECT(app),"registry",NULL);
}
int main(int argc, char **argv) {
  setlocale(LC_ALL, ""); gtk_disable_setlocale(); cwc_preferences_apply_language(); gtk_widget_set_default_direction(cwc_preferences_language_is_rtl() ? GTK_TEXT_DIR_RTL:GTK_TEXT_DIR_LTR); bindtextdomain(GETTEXT_PACKAGE, LOCALEDIR); bind_textdomain_codeset(GETTEXT_PACKAGE, "UTF-8"); textdomain(GETTEXT_PACKAGE);
  if(argc==3 && !strcmp(argv[1],"--oauth-response")) return cwc_oauth_response_forward(argv[2]);
  g_autoptr(GtkApplication) app = gtk_application_new("org.xfce.ClockWithCalDAV", G_APPLICATION_HANDLES_COMMAND_LINE);
  g_autofree gchar *executable=g_find_program_in_path(argv[0]);
  if(!executable) executable=g_build_filename(CWC_BINDIR,"clock-with-caldav",NULL);
  g_object_set_data_full(G_OBJECT(app),"preferences",cwc_preferences_new(executable),g_object_unref);
  g_application_add_main_option(G_APPLICATION(app), "preferences", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_NONE, _("Open background and reminder preferences"), NULL);
  g_application_add_main_option(G_APPLICATION(app), "date", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_STRING, _("Open a date"), "YYYY-MM-DD");
  g_application_add_main_option(G_APPLICATION(app), "new-event", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_NONE, _("Create an event on the selected date"), NULL);
  g_application_add_main_option(G_APPLICATION(app), "timezone", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_STRING, _("Time zone for a new event"), "TZID");
  g_application_add_main_option(G_APPLICATION(app), "event", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_STRING, _("Open an event"), "UID");
  g_application_add_main_option(G_APPLICATION(app), "calendar", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_STRING, _("Calendar identifier"), "UID");
  g_application_add_main_option(G_APPLICATION(app), "rid", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_STRING, _("Recurrence identifier"), "RID");
  g_application_add_main_option(G_APPLICATION(app), "pending", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_STRING, _("Open a pending draft"), "ID");
  g_application_add_main_option(G_APPLICATION(app), "background", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_NONE, _("Run background synchronization and reminders"), NULL);
  g_application_add_main_option(G_APPLICATION(app), "quit", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_NONE, _("Quit the calendar and reminder service"), NULL);
  g_signal_connect(app, "startup", G_CALLBACK(startup), NULL);
  g_signal_connect(app, "shutdown", G_CALLBACK(app_shutdown), NULL);
  g_signal_connect(app, "command-line", G_CALLBACK(command_line), NULL);
  return g_application_run(G_APPLICATION(app), argc, argv);
}
