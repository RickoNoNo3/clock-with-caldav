/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/eds.h"
#include <stdio.h>
static void check_created(ESourceRegistry *registry, const gchar *date) {
  g_autoptr(GError) error = NULL;
  g_autofree gchar *text = g_strconcat(date, "T00:00:00Z", NULL);
  g_autoptr(GDateTime) start = g_date_time_new_from_iso8601(text, NULL), end = start ? g_date_time_add_days(start, 1) : NULL;
  g_assert_nonnull(start); g_assert_nonnull(end);
  guint found = 0;
  GList *sources = e_source_registry_list_sources(registry, E_SOURCE_EXTENSION_CALENDAR);
  for (GList *it = sources; it; it = it->next) {
    if (!e_source_registry_check_enabled(registry, it->data)) continue;
    g_autoptr(ECalClient) client = cwc_calendar_connect(it->data, NULL, &error); g_assert_no_error(error);
    g_autoptr(GPtrArray) events = cwc_calendar_query(client, g_date_time_to_unix(start), g_date_time_to_unix(end), NULL, &error); g_assert_no_error(error);
    for (guint i = 0; i < events->len; i++) {
      CwcEvent *event = events->pdata[i];
      if (g_strcmp0(i_cal_component_get_summary(event->component), "panel quick create")) continue;
      found++;
      g_autoptr(GDateTime) expected_start = g_date_time_add_hours(start, 9), expected_end = g_date_time_add_hours(start, 10);
      g_assert_cmpint(event->start, ==, g_date_time_to_unix(expected_start));
      g_assert_cmpint(event->end, ==, g_date_time_to_unix(expected_end));
      g_autofree gchar *zone = cwc_component_timezone(event->component); g_assert_cmpstr(zone, ==, "UTC");
    }
  }
  g_list_free_full(sources, g_object_unref);
  g_assert_cmpuint(found, ==, 1);
  printf("CWC_PANEL_CREATED_VERIFIED=%s\n", date);
}
int main(int argc, char **argv) {
  g_assert_cmpstr(g_getenv("CWC_TEST_ISOLATED"), ==, "1");
  g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  if (argc == 3 && !g_strcmp0(argv[1], "--check-created")) { check_created(registry, argv[2]); return 0; }
  g_autoptr(ESource) source = cwc_calendar_create_local(registry, "Panel integration", NULL, &error); g_assert_no_error(error);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  g_autoptr(GDateTime) now = g_date_time_new_now_utc(), start = g_date_time_new_utc(g_date_time_get_year(now), g_date_time_get_month(now), g_date_time_get_day_of_month(now), 12, 0, 0), end = g_date_time_add_hours(start, 1);
  g_autoptr(ICalComponent) component = cwc_event_build("Panel integration fixture", start, end, FALSE, &error); g_assert_no_error(error);
  g_assert_true(cwc_calendar_save(client, component, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  g_autofree gchar *date = g_date_time_format(start, "%Y-%m-%d"); printf("CWC_PANEL_FIXTURE=%s\n", date); return 0;
}
