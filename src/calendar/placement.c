/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/placement.h"
#include <glib/gi18n-lib.h>
static ICalComponent *invalid(GError **error) {
  g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Choose an end after the start")); return NULL;
}
static gint days_between(ICalTime *a, ICalTime *b) {
  GDate da, db; g_date_clear(&da, 1); g_date_clear(&db, 1);
  g_date_set_dmy(&da, i_cal_time_get_day(a), i_cal_time_get_month(a), i_cal_time_get_year(a));
  g_date_set_dmy(&db, i_cal_time_get_day(b), i_cal_time_get_month(b), i_cal_time_get_year(b));
  return g_date_get_julian(&db) - g_date_get_julian(&da);
}
static void put(ICalComponent *comp, ICalPropertyKind kind, ICalTime *time) {
  g_autoptr(ICalProperty) old = i_cal_component_get_first_property(comp, kind);
  g_autoptr(ICalParameter) original_zone = old ? i_cal_property_get_first_parameter(old, I_CAL_TZID_PARAMETER) : NULL;
  g_autofree gchar *tzid = original_zone ? g_strdup(i_cal_parameter_get_tzid(original_zone)) : NULL;
  g_autoptr(ICalProperty) property = old ? cwc_property_clone(old) :
    kind == I_CAL_DTSTART_PROPERTY ? i_cal_property_new_dtstart(time) : i_cal_property_new_dtend(time);
  if (kind == I_CAL_DTSTART_PROPERTY) i_cal_property_set_dtstart(property, time); else i_cal_property_set_dtend(property, time);
  if (i_cal_time_is_date(time) || i_cal_time_is_utc(time)) i_cal_property_remove_parameter_by_kind(property, I_CAL_TZID_PARAMETER);
  else if (tzid) {
    g_autoptr(ICalParameter) replacement = i_cal_parameter_new_tzid(tzid);
    i_cal_property_remove_parameter_by_kind(property, I_CAL_TZID_PARAMETER); i_cal_property_add_parameter(property, replacement);
  }
  else if (!old && kind == I_CAL_DTEND_PROPERTY) {
    g_autoptr(ICalProperty) start = i_cal_component_get_first_property(comp, I_CAL_DTSTART_PROPERTY);
    g_autoptr(ICalParameter) tz = start ? i_cal_property_get_first_parameter(start, I_CAL_TZID_PARAMETER) : NULL;
    if (tz) i_cal_property_add_parameter(property, tz);
  }
  cwc_component_remove_properties(comp, kind); i_cal_component_add_property(comp, property);
}
static ICalTimezone *zone(const CwcEvent *event, ICalPropertyKind kind) {
  ICalTimezone *cached = kind == I_CAL_DTSTART_PROPERTY ? event->start_zone : event->end_zone;
  if (cached) return cached;
  g_autoptr(ICalProperty) property = i_cal_component_get_first_property(event->component, kind);
  if (!property && kind == I_CAL_DTEND_PROPERTY) property = i_cal_component_get_first_property(event->component, I_CAL_DTSTART_PROPERTY);
  g_autoptr(ICalParameter) tz = property ? i_cal_property_get_first_parameter(property, I_CAL_TZID_PARAMETER) : NULL;
  g_autoptr(ICalTime) time = kind == I_CAL_DTSTART_PROPERTY ? i_cal_component_get_dtstart(event->component) : i_cal_component_get_dtend(event->component);
  if (time && i_cal_time_is_utc(time)) return i_cal_timezone_get_utc_timezone();
  return cwc_display_timezone(tz ? i_cal_parameter_get_tzid(tz) : NULL);
}
static ICalTime *at(const CwcEvent *event, ICalPropertyKind kind, gint64 value) {
  g_autoptr(ICalProperty) property=i_cal_component_get_first_property(event->component,kind);
  if(!property && kind==I_CAL_DTEND_PROPERTY) property=i_cal_component_get_first_property(event->component,I_CAL_DTSTART_PROPERTY);
  g_autoptr(ICalParameter) tz=property ? i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER):NULL;
  g_autoptr(ICalTime) original=property ? (i_cal_property_isa(property)==I_CAL_DTSTART_PROPERTY ? i_cal_property_get_dtstart(property):i_cal_property_get_dtend(property)):NULL;
  if(!tz && original && i_cal_time_is_utc(original)) return i_cal_time_new_from_timet_with_zone(value,FALSE,i_cal_timezone_get_utc_timezone());
  return cwc_time_from_unix(value,FALSE,zone(event,kind));
}
ICalComponent *cwc_event_place(const CwcEvent *event, GDateTime *target, CwcPlacement mode, GError **error) {
  g_return_val_if_fail(event && target, NULL);
  g_autoptr(ICalComponent) comp = cwc_component_clone(event->component);
  if (event->all_day) {
    g_autoptr(ICalTime) start = i_cal_component_get_dtstart(comp), end = i_cal_component_get_dtend(comp);
    gint duration = end && !i_cal_time_is_null_time(end) ? MAX(1, days_between(start, end)) : 1;
    g_autofree gchar *date = g_date_time_format(target, "%Y%m%d"); g_autoptr(ICalTime) to = i_cal_time_new_from_string(date);
    if (mode == CWC_PLACE_END) { i_cal_time_adjust(to, 1, 0, 0, 0); put(comp, I_CAL_DTEND_PROPERTY, to); }
    else if (mode == CWC_PLACE_START) put(comp, I_CAL_DTSTART_PROPERTY, to);
    else { put(comp, I_CAL_DTSTART_PROPERTY, to); i_cal_time_adjust(to, duration, 0, 0, 0); put(comp, I_CAL_DTEND_PROPERTY, to); }
  } else {
    gint64 start = event->start, end = event->end, value = g_date_time_to_unix(target);
    if (mode == CWC_PLACE_DATE) {
      g_autoptr(GDateTime) original = g_date_time_new_from_unix_utc(event->start), local = g_date_time_to_timezone(original, g_date_time_get_timezone(target));
      g_autoptr(GDateTime) moved = g_date_time_new(g_date_time_get_timezone(target), g_date_time_get_year(target), g_date_time_get_month(target), g_date_time_get_day_of_month(target),
        g_date_time_get_hour(local), g_date_time_get_minute(local), g_date_time_get_second(local));
      if (!moved) return invalid(error);
      value = g_date_time_to_unix(moved);
    }
    if (mode == CWC_PLACE_END) end = value;
    else if (mode == CWC_PLACE_START) start = value;
    else { start = value; end = value + MAX(0, event->end - event->start); }
    if (end <= start && (mode == CWC_PLACE_START || mode == CWC_PLACE_END)) return invalid(error);
    g_autoptr(ICalTime) st = at(event, I_CAL_DTSTART_PROPERTY, start), en = at(event, I_CAL_DTEND_PROPERTY, end);
    put(comp, I_CAL_DTSTART_PROPERTY, st); put(comp, I_CAL_DTEND_PROPERTY, en);
  }
  cwc_component_remove_properties(comp, I_CAL_DURATION_PROPERTY);
  if (!cwc_component_validate_with_zones(comp,event->start_zone,event->end_zone,error)) return NULL;
  return g_steal_pointer(&comp);
}
