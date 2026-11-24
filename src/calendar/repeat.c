/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/repeat.h"
#include <glib/gi18n-lib.h>
#include <stdio.h>
static const gchar *weekdays[] = {"MO", "TU", "WE", "TH", "FR", "SA", "SU"};
static gint weekday(const gchar *text) { for (guint i = 0; i < 7; i++) if (!g_strcmp0(text, weekdays[i])) return i; return -1; }
static gint day_of_week(ICalTime *time) { return (i_cal_time_day_of_week(time) + 5) % 7; }
static gint month_length(ICalTime *time) { return g_date_get_days_in_month(i_cal_time_get_month(time), i_cal_time_get_year(time)); }
void cwc_repeat_default(ICalComponent *component, CwcRepeat *spec) {
  memset(spec, 0, sizeof(*spec)); spec->interval = 1; spec->count = 10;
  g_autoptr(ICalTime) start = i_cal_component_get_dtstart(component);
  spec->weekdays = start && i_cal_time_is_valid_time(start) ? 1u << day_of_week(start) : 1;
}
static gboolean number(const gchar *text, gint max, gint *value) {
  gchar *end = NULL; if (!text || !g_ascii_isdigit(*text)) return FALSE;
  guint64 parsed = g_ascii_strtoull(text, &end, 10); if (!parsed || *end || parsed > (guint)max) return FALSE;
  *value = parsed; return TRUE;
}
static ICalTimezone *start_zone(ICalComponent *component, ICalTimezone *cached) {
  g_autofree gchar *name = cwc_component_timezone(component);
  if (!g_strcmp0(name, "UTC")) return i_cal_timezone_get_utc_timezone();
  ICalTimezone *zone = i_cal_timezone_get_builtin_timezone(name);
  if (!zone) zone = i_cal_timezone_get_builtin_timezone_from_tzid(name);
  return zone ?: cached;
}
static gboolean until_date(ICalComponent *component, ICalTimezone *cached, const gchar *value, gchar date[11]) {
  g_autoptr(ICalTime) until = i_cal_time_new_from_string(value), start = i_cal_component_get_dtstart(component);
  if (!until || !i_cal_time_is_valid_time(until) || i_cal_time_is_null_time(until) || !start) return FALSE;
  if (i_cal_time_is_date(until) != i_cal_time_is_date(start)) return FALSE;
  g_autofree gchar *name = cwc_component_timezone(component);
  if (!i_cal_time_is_date(until)) {
    if (!g_strcmp0(name, "floating")) { if (i_cal_time_is_utc(until)) return FALSE; }
    else {
      ICalTimezone *zone = start_zone(component, cached); if (!zone || !i_cal_time_is_utc(until)) return FALSE;
      gint daylight = 0; gint64 value = cwc_time_as_unix(until, i_cal_timezone_get_utc_timezone());
      gint offset = i_cal_timezone_get_utc_offset_of_utc_time(zone, until, &daylight);
      g_clear_object(&until); until = i_cal_time_new_from_timet_with_zone(value + offset, FALSE, i_cal_timezone_get_utc_timezone());
    }
    gint until_second = i_cal_time_get_hour(until)*3600 + i_cal_time_get_minute(until)*60 + i_cal_time_get_second(until);
    gint start_second = i_cal_time_get_hour(start)*3600 + i_cal_time_get_minute(start)*60 + i_cal_time_get_second(start);
    if (until_second < start_second) i_cal_time_adjust(until, -1, 0, 0, 0);
  }
  g_snprintf(date, 11, "%04d-%02d-%02d", i_cal_time_get_year(until), i_cal_time_get_month(until), i_cal_time_get_day(until)); return TRUE;
}
gboolean cwc_repeat_read(ICalComponent *component, ICalTimezone *cached, CwcRepeat *spec) {
  cwc_repeat_default(component, spec); gint rules = i_cal_component_count_properties(component, I_CAL_RRULE_PROPERTY);
  if (!rules) return TRUE;
  if (rules != 1) return FALSE;
  g_autoptr(ICalTime) start = i_cal_component_get_dtstart(component); if (!start || !i_cal_time_is_valid_time(start)) return FALSE;
  g_autoptr(ICalProperty) property = i_cal_component_get_first_property(component, I_CAL_RRULE_PROPERTY);
  g_autofree gchar *text = i_cal_property_get_value_as_string(property);
  g_auto(GStrv) parts = g_strsplit(text, ";", -1); g_autoptr(GHashTable) fields = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  const gchar *allowed[] = {"FREQ", "INTERVAL", "COUNT", "UNTIL", "BYDAY", "BYMONTHDAY", "BYMONTH", "WKST"};
  for (guint i = 0; parts[i]; i++) {
    g_auto(GStrv) pair = g_strsplit(parts[i], "=", 2); if (!pair[0] || !pair[1] || g_hash_table_contains(fields, pair[0])) return FALSE;
    gboolean known = FALSE; for (guint j = 0; j < G_N_ELEMENTS(allowed); j++) known |= !g_strcmp0(pair[0], allowed[j]);
    if (!known) return FALSE;
    g_hash_table_insert(fields, g_strdup(pair[0]), g_strdup(pair[1]));
  }
#define FIELD(name) ((const gchar *)g_hash_table_lookup(fields, name))
  const gchar *frequencies[] = {"", "DAILY", "WEEKLY", "MONTHLY", "YEARLY"};
  for (guint i = 1; i < G_N_ELEMENTS(frequencies); i++) if (!g_strcmp0(FIELD("FREQ"), frequencies[i])) spec->frequency = i;
  if (!spec->frequency) return FALSE;
  if (FIELD("INTERVAL") && !number(FIELD("INTERVAL"), G_MAXSHORT, &spec->interval)) return FALSE;
  if (FIELD("WKST")) { spec->week_start = weekday(FIELD("WKST")); if (spec->week_start < 0) return FALSE; }
  if (FIELD("COUNT")) { if (FIELD("UNTIL") || !number(FIELD("COUNT"), G_MAXINT, &spec->count)) return FALSE; spec->end = CWC_REPEAT_COUNT; }
  if (FIELD("UNTIL")) { if (!until_date(component, cached, FIELD("UNTIL"), spec->until)) return FALSE; spec->end = CWC_REPEAT_UNTIL; }
  const gchar *byday = FIELD("BYDAY"), *bymonthday = FIELD("BYMONTHDAY"), *bymonth = FIELD("BYMONTH");
  gint date = i_cal_time_get_day(start), month = i_cal_time_get_month(start), week = day_of_week(start);
  if (spec->frequency == CWC_REPEAT_DAILY) { if (byday || bymonthday || bymonth) return FALSE; }
  else if (spec->frequency == CWC_REPEAT_WEEKLY) {
    if (bymonthday || bymonth) return FALSE;
    if (byday) {
      spec->weekdays = 0; g_auto(GStrv) days = g_strsplit(byday, ",", -1);
      for (guint i = 0; days[i]; i++) { gint d = weekday(days[i]); if (d < 0) return FALSE; spec->weekdays |= 1u << d; }
    }
    if (!(spec->weekdays & (1u << week))) return FALSE;
  } else if (spec->frequency == CWC_REPEAT_MONTHLY) {
    if (bymonth || (byday && bymonthday)) return FALSE;
    if (bymonthday) {
      gint selected; if (!g_strcmp0(bymonthday, "-1") && date == month_length(start)) spec->monthly = CWC_REPEAT_MONTH_LAST_DAY;
      else if (!number(bymonthday, 31, &selected) || selected != date) return FALSE;
    }
    if (byday) {
      g_autofree gchar *nth = g_strdup_printf("%d%s", (date-1)/7+1, weekdays[week]), *last = g_strconcat("-1", weekdays[week], NULL);
      if (!g_strcmp0(byday, nth)) spec->monthly = CWC_REPEAT_MONTH_WEEKDAY;
      else if (!g_strcmp0(byday, last) && date + 7 > month_length(start)) spec->monthly = CWC_REPEAT_MONTH_LAST_WEEKDAY;
      else return FALSE;
    }
  } else {
    gint selected;
    if (byday || (bymonth && (!number(bymonth, 12, &selected) || selected != month)) ||
      (bymonthday && (!number(bymonthday, 31, &selected) || selected != date))) return FALSE;
  }
#undef FIELD
  return TRUE;
}
gboolean cwc_repeat_set_rule(ICalComponent *component, const gchar *text, GError **error) {
  if (!text || !*text) { cwc_component_remove_properties(component, I_CAL_RRULE_PROPERTY); return TRUE; }
  ICalRecurrence *rule = i_cal_recurrence_new_from_string(text);
  if (!rule || i_cal_recurrence_get_freq(rule) == I_CAL_NO_RECURRENCE || i_cal_recurrence_get_interval(rule) < 1) {
    g_clear_object(&rule); g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Enter a valid iCalendar recurrence rule")); return FALSE;
  }
  g_autoptr(ICalProperty) property = i_cal_property_new_rrule(rule), old = i_cal_component_get_first_property(component, I_CAL_RRULE_PROPERTY); g_object_unref(rule);
  ICalParameter *parameter = old ? i_cal_property_get_first_parameter(old, I_CAL_ANY_PARAMETER) : NULL;
  while (parameter) {
    const gchar *name = i_cal_parameter_isa(parameter) == I_CAL_X_PARAMETER ? i_cal_parameter_get_xname(parameter) : NULL;
    if (!name || g_ascii_strcasecmp(name, E_CAL_EVOLUTION_ENDDATE_PARAMETER)) { g_autoptr(ICalParameter) copy = i_cal_parameter_clone(parameter); i_cal_property_add_parameter(property, copy); }
    g_object_unref(parameter); parameter = i_cal_property_get_next_parameter(old, I_CAL_ANY_PARAMETER);
  }
  cwc_component_remove_properties(component, I_CAL_RRULE_PROPERTY); i_cal_component_add_property(component, property); return TRUE;
}
static gboolean equal(const CwcRepeat *a, const CwcRepeat *b) {
  if (a->frequency != b->frequency) return FALSE;
  if (a->frequency == CWC_REPEAT_NONE) return TRUE;
  return a->interval == b->interval && a->week_start == b->week_start && a->end == b->end &&
    (a->frequency != CWC_REPEAT_WEEKLY || a->weekdays == b->weekdays) && (a->frequency != CWC_REPEAT_MONTHLY || a->monthly == b->monthly) &&
    (a->end != CWC_REPEAT_COUNT || a->count == b->count) && (a->end != CWC_REPEAT_UNTIL || !g_strcmp0(a->until, b->until));
}
static gchar *invalid_until(GError **error) {
  g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Enter a valid inclusive end date on or after the event start (YYYY-MM-DD)")); return NULL;
}
static gchar *until_value(ICalComponent *component, ICalTimezone *cached, const gchar *date, GError **error) {
  gint y, m, d; char extra;
  if (!date || strlen(date) != 10 || sscanf(date, "%4d-%2d-%2d%c", &y, &m, &d, &extra) != 3 || y < 1 || y > 9999 || !g_date_valid_dmy(d, m, y)) return invalid_until(error);
  for (guint i = 0; i < 10; i++) if ((i == 4 || i == 7) ? date[i] != '-' : !g_ascii_isdigit(date[i])) return invalid_until(error);
  g_autoptr(ICalTime) start = i_cal_component_get_dtstart(component);
  gint first = i_cal_time_get_year(start)*10000 + i_cal_time_get_month(start)*100 + i_cal_time_get_day(start);
  if (y*10000 + m*100 + d < first) return invalid_until(error);
  if (i_cal_time_is_date(start)) return g_strdup_printf("%04d%02d%02d", y, m, d);
  g_autofree gchar *name = cwc_component_timezone(component), *wall = g_strdup_printf("%04d%02d%02dT235959", y, m, d);
  if (!g_strcmp0(name, "floating")) return g_steal_pointer(&wall);
  ICalTimezone *zone = start_zone(component, cached);
  if (!zone) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, _("Use the iCalendar page to set an end date for this time zone")); return NULL; }
  g_autoptr(ICalTime) local = i_cal_time_new_from_string(wall), utc = i_cal_time_new_from_timet_with_zone(cwc_time_as_unix(local, zone), FALSE, i_cal_timezone_get_utc_timezone());
  return i_cal_time_as_ical_string(utc);
}
ICalComponent *cwc_repeat_apply(ICalComponent *component, ICalTimezone *cached, const CwcRepeat *spec, GError **error) {
  if (!cwc_component_validate(component, error)) return NULL;
  g_autoptr(ICalComponent) result = cwc_component_clone(component);
  CwcRepeat original;
  if (spec->frequency == CWC_REPEAT_CUSTOM || (cwc_repeat_read(component, cached, &original) && equal(&original, spec))) return g_steal_pointer(&result);
  if (spec->frequency == CWC_REPEAT_NONE) { cwc_component_remove_properties(result, I_CAL_RRULE_PROPERTY); return g_steal_pointer(&result); }
  if (spec->frequency < CWC_REPEAT_DAILY || spec->frequency > CWC_REPEAT_YEARLY || spec->interval < 1 || spec->interval > G_MAXSHORT || spec->week_start < 0 || spec->week_start > 6 || spec->end < CWC_REPEAT_FOREVER || spec->end > CWC_REPEAT_UNTIL || (spec->end == CWC_REPEAT_COUNT && spec->count < 1)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Check the recurrence interval and end condition")); return NULL;
  }
  g_autoptr(ICalTime) start = i_cal_component_get_dtstart(component); if (!start || !i_cal_time_is_valid_time(start)) return NULL;
  const gchar *frequencies[] = {"", "DAILY", "WEEKLY", "MONTHLY", "YEARLY"};
  g_autoptr(GString) rule = g_string_new(NULL); g_string_append_printf(rule, "FREQ=%s;INTERVAL=%d;WKST=%s", frequencies[spec->frequency], spec->interval, weekdays[spec->week_start]);
  gint date = i_cal_time_get_day(start), week = day_of_week(start);
  if (spec->frequency == CWC_REPEAT_WEEKLY) {
    if (!(spec->weekdays & (1u << week)) || (spec->weekdays & ~127u)) { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Include the weekday of the event start")); return NULL; }
    g_string_append(rule, ";BYDAY="); gboolean first = TRUE;
    for (guint i = 0; i < 7; i++) if (spec->weekdays & (1u << i)) { g_string_append_printf(rule, "%s%s", first ? "" : ",", weekdays[i]); first = FALSE; }
  } else if (spec->frequency == CWC_REPEAT_MONTHLY) {
    if (spec->monthly == CWC_REPEAT_MONTH_DATE) g_string_append_printf(rule, ";BYMONTHDAY=%d", date);
    else if (spec->monthly == CWC_REPEAT_MONTH_WEEKDAY) g_string_append_printf(rule, ";BYDAY=%d%s", (date-1)/7+1, weekdays[week]);
    else if (spec->monthly == CWC_REPEAT_MONTH_LAST_WEEKDAY && date+7 > month_length(start)) g_string_append_printf(rule, ";BYDAY=-1%s", weekdays[week]);
    else if (spec->monthly == CWC_REPEAT_MONTH_LAST_DAY && date == month_length(start)) g_string_append(rule, ";BYMONTHDAY=-1");
    else { g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("The event start must match the selected last-day pattern")); return NULL; }
  } else if (spec->frequency == CWC_REPEAT_YEARLY) g_string_append_printf(rule, ";BYMONTH=%d;BYMONTHDAY=%d", i_cal_time_get_month(start), date);
  if (spec->end == CWC_REPEAT_COUNT) g_string_append_printf(rule, ";COUNT=%d", spec->count);
  else if (spec->end == CWC_REPEAT_UNTIL) { g_autofree gchar *value = until_value(component, cached, spec->until, error); if (!value) return NULL; g_string_append_printf(rule, ";UNTIL=%s", value); }
  if (!cwc_repeat_set_rule(result, rule->str, error)) return NULL;
  return g_steal_pointer(&result);
}
