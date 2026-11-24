/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "calendar/search.h"
static GTimeZone *zone(const gchar *id) {
#if GLIB_CHECK_VERSION(2, 68, 0)
  GTimeZone *result = g_time_zone_new_identifier(id);
#else
  GTimeZone *result = g_time_zone_new(id);
#endif
  g_assert_nonnull(result); return result;
}
static void boundaries(void) {
  const struct { const gchar *zone, *date; gint hours; } cases[] = {
    {"UTC", "2026-12-31", 24}, {"America/New_York", "2026-03-08", 23}, {"America/New_York", "2026-11-01", 25},
    {"America/Sao_Paulo", "2018-11-04", 23}, {"America/Havana", "2018-11-04", 25}, {"Pacific/Kwajalein", "1969-09-30", 47}, {"Pacific/Apia", "1892-07-04", 48}
  };
  for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
    g_autoptr(GTimeZone) z = zone(cases[i].zone); gint64 start, end;
    g_assert_true(cwc_search_bounds(cases[i].date, cases[i].date, z, &start, &end)); g_assert_cmpint(end-start, ==, cases[i].hours*3600);
    g_autoptr(GDateTime) utc = g_date_time_new_from_unix_utc(end), local = g_date_time_to_timezone(utc, z); g_assert_cmpint(g_date_time_get_hour(local), ==, 0);
  }
  g_autoptr(GTimeZone) apia = zone("Pacific/Apia"); gint64 start, end;
  g_assert_true(cwc_search_bounds("2011-12-29", "2011-12-30", apia, &start, &end)); g_assert_cmpint(end-start, ==, 86400);
  g_autoptr(GTimeZone) fixed = g_time_zone_new_offset(19800);
  g_assert_true(cwc_search_bounds("2026-07-01", "2026-07-01", fixed, &start, &end));
  g_autoptr(GDateTime) utc = g_date_time_new_from_unix_utc(start); g_assert_cmpint(g_date_time_get_day_of_month(utc), ==, 30); g_assert_cmpint(g_date_time_get_hour(utc), ==, 18); g_assert_cmpint(g_date_time_get_minute(utc), ==, 30);
}
static void invalid(void) {
  g_autoptr(GTimeZone) z = g_time_zone_new_utc(); gint64 start, end;
  const gchar *bad[] = {NULL, "", "2026-2-01", "2026-02-29", "2026-13-01", "0000-01-01", "2026-01-01x"};
  for (guint i = 0; i < G_N_ELEMENTS(bad); i++) g_assert_false(cwc_search_bounds(bad[i], "2026-12-31", z, &start, &end));
  g_assert_false(cwc_search_bounds("2027-01-01", "2026-12-31", z, &start, &end));
  g_assert_false(cwc_search_bounds("9999-12-31", "9999-12-31", z, &start, &end));
  g_assert_true(cwc_search_bounds("2026-12-31", "2027-01-01", z, &start, &end)); g_assert_cmpint(end-start, ==, 2*86400);
}
static void text(void) {
  g_autoptr(ICalComponent) component = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:search-text\r\nSUMMARY:Résumé Straße\r\nLOCATION:上海 Room ALPHA\r\nDESCRIPTION:Shared project notes\r\nEND:VEVENT\r\n");
  CwcEvent event = {.component=component};
  g_assert_true(cwc_event_matches(&event, "RE\314\201SUME\314\201")); g_assert_true(cwc_event_matches(&event, "STRASSE")); g_assert_true(cwc_event_matches(&event, "alpha")); g_assert_true(cwc_event_matches(&event, "project")); g_assert_true(cwc_event_matches(&event, "上海")); g_assert_true(cwc_event_matches(&event, "")); g_assert_false(cwc_event_matches(&event, "missing"));
  i_cal_component_set_summary(component, "ＦＯＯ"); g_assert_true(cwc_event_matches(&event, "foo"));
  i_cal_component_set_summary(component, "𝙁𝙊𝙊"); g_assert_true(cwc_event_matches(&event, "foo"));
}
int main(int argc, char **argv) { g_test_init(&argc, &argv, NULL); g_test_add_func("/search/range-timezones-and-dst", boundaries); g_test_add_func("/search/range-validation", invalid); g_test_add_func("/search/unicode-and-fields", text); return g_test_run(); }
