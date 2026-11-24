/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/eds.h"
#include "service/reminders.h"
#include "calendar/alarm.h"
static GMainLoop *loop;
static CwcReminders *manager;
static ESourceRegistry *registry;
static const gchar *notification_log;
static guint state;
static gint64 received_at;
static gboolean check(gpointer data G_GNUC_UNUSED) {
  g_autofree gchar *text = NULL;
  if (!g_file_get_contents(notification_log, &text, NULL, NULL)) return G_SOURCE_CONTINUE;
  g_assert_nonnull(strstr(text, "CWC reminder fixture"));
  g_assert_nonnull(strstr(text, "\"ok\"")); g_assert_null(strstr(text, "snooze"));
  g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
  g_assert_cmpuint(g_strv_length(lines), <=, 3);
  gint64 now = g_get_monotonic_time();
  if (!state) { state = 1; received_at = now; }
  else if (state == 1 && now - received_at > G_USEC_PER_SEC) {
    g_clear_object(&manager); manager = cwc_reminders_new(registry); state = 2;
  } else if (state == 2 && now - received_at > 5*G_USEC_PER_SEC) { g_assert_cmpuint(g_strv_length(lines), ==, 3); g_main_loop_quit(loop); return G_SOURCE_REMOVE; }
  return G_SOURCE_CONTINUE;
}
static gboolean timeout(gpointer data G_GNUC_UNUSED) { g_error("Reminder delivery timed out"); return G_SOURCE_REMOVE; }
int main(int argc, char **argv) {
  g_test_init(&argc, &argv, NULL); g_assert_cmpint(argc, >=, 2); notification_log = argv[1];
  g_autoptr(GError) error = NULL;
  registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) source = cwc_calendar_create_local(registry, "CWC reminder test", NULL, &error); g_assert_no_error(error);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  manager = cwc_reminders_new(registry);
  g_autoptr(GDateTime) now = g_date_time_new_now_utc(), start = g_date_time_add_seconds(now, 5), end = g_date_time_add_hours(start, 1);
  g_autoptr(ICalComponent) comp = cwc_event_build("CWC reminder fixture", start, end, FALSE, &error); g_assert_no_error(error);
  CwcAlarm relative = {.anchor=CWC_ALARM_START, .description="Relative fixture"};
  g_autoptr(ICalComponent) alarm = cwc_alarm_write(NULL, &relative, &error); g_assert_no_error(error);
  i_cal_component_add_component(comp, alarm);
  g_autoptr(GDateTime) second = g_date_time_add_seconds(start, 2); g_autofree gchar *utc = g_date_time_format(second, "%Y-%m-%d %H:%M:%S");
  CwcAlarm absolute = {.anchor=CWC_ALARM_ABSOLUTE, .absolute=utc, .description="Absolute fixture"};
  g_autoptr(ICalComponent) another = cwc_alarm_write(NULL, &absolute, &error); g_assert_no_error(error); i_cal_component_add_component(comp, another);
  g_assert_true(cwc_calendar_save(client, comp, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  loop = g_main_loop_new(NULL, FALSE); guint timeout_id = g_timeout_add_seconds(20, timeout, NULL); g_timeout_add(100, check, NULL);
  g_main_loop_run(loop); g_source_remove(timeout_id); g_main_loop_unref(loop);
  g_clear_object(&manager); g_object_unref(registry); return 0;
}
