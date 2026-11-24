/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "calendar/search.h"
#include <string.h>
#include <stdio.h>
static gchar *normalize(const gchar *text) {
  g_autofree gchar *compatible = g_utf8_normalize(text, -1, G_NORMALIZE_ALL_COMPOSE);
  g_autofree gchar *folded = compatible ? g_utf8_casefold(compatible, -1) : NULL;
  return folded ? g_utf8_normalize(folded, -1, G_NORMALIZE_ALL_COMPOSE) : NULL;
}
gboolean cwc_event_matches(const CwcEvent *event, const gchar *text) {
  if (!text || !*text) return TRUE;
  g_autofree gchar *query = normalize(text);
  g_autofree gchar *body = g_strdup_printf("%s\n%s\n%s", i_cal_component_get_summary(event->component) ?: "",
    i_cal_component_get_location(event->component) ?: "", i_cal_component_get_description(event->component) ?: "");
  g_autofree gchar *folded = normalize(body);
  return query && folded && strstr(folded, query) != NULL;
}

gboolean cwc_search_date(const gchar *text, GDate *date) {
  if (!text || !date || strlen(text) != 10 || text[4] != '-' || text[7] != '-') return FALSE;
  for (guint i = 0; i < 10; i++) if (i != 4 && i != 7 && !g_ascii_isdigit(text[i])) return FALSE;
  gint year, month, day;
  if (sscanf(text, "%4d-%2d-%2d", &year, &month, &day) != 3 || year < 1 || year > 9999 || !g_date_valid_dmy(day, month, year)) return FALSE;
  g_date_clear(date, 1); g_date_set_dmy(date, day, month, year); return TRUE;
}
static gint64 day_boundary(GTimeZone *zone, const GDate *date) {
  g_autoptr(GDateTime) wall = g_date_time_new_utc(g_date_get_year(date), g_date_get_month(date), g_date_get_day(date), 0, 0, 0);
  gint64 local = g_date_time_to_unix(wall), first = G_MAXINT64;
  const GTimeType types[] = {G_TIME_TYPE_STANDARD, G_TIME_TYPE_DAYLIGHT};
  for (guint i = 0; i < G_N_ELEMENTS(types); i++) {
    gint64 adjusted = local; gint interval = g_time_zone_adjust_time(zone, types[i], &adjusted); if (interval < 0) continue;
    /* Gaps advance to the first valid local time. Folds use the earlier UTC
     * occurrence, including transitions between two standard-time offsets. */
    gint64 candidate = adjusted - g_time_zone_get_offset(zone, interval);
    first = MIN(first, candidate);
    if (interval > 0) {
      candidate = local - g_time_zone_get_offset(zone, interval-1);
      gint actual = g_time_zone_find_interval(zone, G_TIME_TYPE_UNIVERSAL, candidate);
      if (actual >= 0 && candidate + g_time_zone_get_offset(zone, actual) == local) first = MIN(first, candidate);
    }
  }
  return first;
}
gboolean cwc_search_bounds(const gchar *from_text, const gchar *through_text, GTimeZone *zone, gint64 *start, gint64 *end) {
  GDate from, through;
  if (!zone || !start || !end || !cwc_search_date(from_text, &from) || !cwc_search_date(through_text, &through) || g_date_compare(&from, &through) > 0) return FALSE;
  g_date_add_days(&through, 1); if (g_date_get_year(&through) > 9999) return FALSE;
  gint64 first = day_boundary(zone, &from), after = day_boundary(zone, &through);
  g_autoptr(GDateTime) minimum = g_date_time_new_utc(1, 1, 1, 0, 0, 0), maximum = g_date_time_new_utc(9999, 12, 31, 23, 59, 59);
  if (first == G_MAXINT64 || after == G_MAXINT64 || first >= after || first < g_date_time_to_unix(minimum) || after > g_date_time_to_unix(maximum)) return FALSE;
  *start = first; *end = after; return TRUE;
}
