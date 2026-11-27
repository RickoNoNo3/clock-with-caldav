/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/alarm.h"
#include <glib/gi18n-lib.h>
#include <stdio.h>
void cwc_alarm_free(CwcAlarm *alarm) { if (alarm) { g_free(alarm->absolute); g_free(alarm->description); g_free(alarm); } }
ICalComponent *cwc_alarm_default(gboolean all_day,guint timed_minutes,guint all_day_minutes) {
  CwcAlarm alarm={.anchor=CWC_ALARM_START,.offset=all_day ? (gint)all_day_minutes*60:-(gint)timed_minutes*60,.description=_("Calendar reminder")};
  return cwc_alarm_write(NULL,&alarm,NULL);
}
static gboolean invalid(GError **error) {
  g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("Check the reminder trigger, description and repeat interval")); return FALSE;
}
CwcAlarm *cwc_alarm_read(ICalComponent *component, GError **error) {
  if (!component || i_cal_component_isa(component) != I_CAL_VALARM_COMPONENT || i_cal_component_count_errors(component)) { invalid(error); return NULL; }
  g_autoptr(ICalProperty) action = i_cal_component_get_first_property(component, I_CAL_ACTION_PROPERTY);
  g_autoptr(ICalProperty) property = i_cal_component_get_first_property(component, I_CAL_TRIGGER_PROPERTY);
  if (!action || i_cal_property_get_action(action) != I_CAL_ACTION_DISPLAY || !property ||
      i_cal_component_count_properties(component, I_CAL_ACTION_PROPERTY) != 1 || i_cal_component_count_properties(component, I_CAL_TRIGGER_PROPERTY) != 1) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, _("Edit this reminder in the iCalendar page")); return NULL;
  }
  ICalTrigger *trigger = i_cal_property_get_trigger(property);
  if (!trigger || i_cal_trigger_is_bad_trigger(trigger)) { g_clear_object(&trigger); invalid(error); return NULL; }
  CwcAlarm *alarm = g_new0(CwcAlarm, 1); g_autoptr(ICalTime) time = i_cal_trigger_get_time(trigger);
  if (time && !i_cal_time_is_null_time(time)) {
    if (!i_cal_time_is_utc(time) || i_cal_time_is_date(time)) { g_object_unref(trigger); cwc_alarm_free(alarm); invalid(error); return NULL; }
    alarm->anchor = CWC_ALARM_ABSOLUTE;
    alarm->absolute = g_strdup_printf("%04d-%02d-%02d %02d:%02d:%02d", i_cal_time_get_year(time), i_cal_time_get_month(time), i_cal_time_get_day(time), i_cal_time_get_hour(time), i_cal_time_get_minute(time), i_cal_time_get_second(time));
  } else {
    ICalDuration *duration = i_cal_trigger_get_duration(trigger);
    alarm->offset = cwc_ical_duration_seconds(duration); g_object_unref(duration);
    g_autoptr(ICalParameter) related = i_cal_property_get_first_parameter(property, I_CAL_RELATED_PARAMETER);
    alarm->anchor = related && i_cal_parameter_get_related(related) == I_CAL_RELATED_END ? CWC_ALARM_END : CWC_ALARM_START;
  }
  g_object_unref(trigger);
  g_autoptr(ICalProperty) repeat = i_cal_component_get_first_property(component, I_CAL_REPEAT_PROPERTY), interval = i_cal_component_get_first_property(component, I_CAL_DURATION_PROPERTY);
  alarm->repeat = repeat ? i_cal_property_get_repeat(repeat) : 0;
  if (interval) { ICalDuration *duration = i_cal_property_get_duration(interval); alarm->interval = cwc_ical_duration_seconds(duration); g_object_unref(duration); }
  if ((repeat != NULL) != (interval != NULL) || (repeat && (alarm->repeat < 1 || alarm->interval < 1))) { cwc_alarm_free(alarm); invalid(error); return NULL; }
  alarm->description = g_strdup(i_cal_component_get_description(component) ?: "");
  return alarm;
}
static gchar *absolute_value(const gchar *text, GError **error) {
  gint y, m, d, h, min, sec; char extra;
  if (!text || strlen(text) != 19 || sscanf(text, "%4d-%2d-%2d %2d:%2d:%2d%c", &y, &m, &d, &h, &min, &sec, &extra) != 6 ||
      y < 1 || y > 9999 || !g_date_valid_dmy(d, m, y) || h < 0 || h > 23 || min < 0 || min > 59 || sec < 0 || sec > 59) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Enter the UTC reminder time as YYYY-MM-DD HH:MM:SS")); return NULL;
  }
  for (guint i = 0; i < 19; i++) {
    gchar expected = i == 4 || i == 7 ? '-' : i == 10 ? ' ' : i == 13 || i == 16 ? ':' : 0;
    if (expected ? text[i] != expected : !g_ascii_isdigit(text[i])) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Enter the UTC reminder time as YYYY-MM-DD HH:MM:SS")); return NULL;
    }
  }
  return g_strdup_printf("%04d%02d%02dT%02d%02d%02dZ", y, m, d, h, min, sec);
}
static void preserve_parameters(ICalProperty *target, ICalProperty *source) {
  ICalParameter *parameter = source ? i_cal_property_get_first_parameter(source, I_CAL_ANY_PARAMETER) : NULL;
  while (parameter) {
    ICalParameterKind kind = i_cal_parameter_isa(parameter);
    if (kind != I_CAL_VALUE_PARAMETER && kind != I_CAL_RELATED_PARAMETER && kind != I_CAL_TZID_PARAMETER) {
      g_autoptr(ICalParameter) copy = i_cal_parameter_clone(parameter); i_cal_property_add_parameter(target, copy);
    }
    g_object_unref(parameter); parameter = i_cal_property_get_next_parameter(source, I_CAL_ANY_PARAMETER);
  }
}
ICalComponent *cwc_alarm_write(ICalComponent *base, const CwcAlarm *alarm, GError **error) {
  if (!alarm || alarm->anchor > CWC_ALARM_ABSOLUTE || alarm->anchor < CWC_ALARM_START || !alarm->description || !*alarm->description || alarm->repeat < 0 || (alarm->repeat && alarm->interval < 1)) { invalid(error); return NULL; }
  g_autoptr(CwcAlarm) original = base ? cwc_alarm_read(base, error) : NULL; if (base && !original) return NULL;
  g_autoptr(ICalComponent) component = base ? cwc_component_clone(base) : i_cal_component_new(I_CAL_VALARM_COMPONENT);
  if (!base) {
    g_autofree gchar *uid = g_uuid_string_random(); i_cal_component_set_uid(component, uid);
    g_autoptr(ICalProperty) action = i_cal_property_new_action(I_CAL_ACTION_DISPLAY); i_cal_component_add_property(component, action);
  }
  if (!original || original->anchor != alarm->anchor || (alarm->anchor == CWC_ALARM_ABSOLUTE ? g_strcmp0(original->absolute, alarm->absolute) : original->offset != alarm->offset)) {
    g_autofree gchar *line = NULL;
    if (alarm->anchor == CWC_ALARM_ABSOLUTE) {
      g_autofree gchar *value = absolute_value(alarm->absolute, error); if (!value) return NULL;
      line = g_strconcat("TRIGGER;VALUE=DATE-TIME:", value, NULL);
    } else {
      ICalDuration *duration = cwc_ical_duration_new_seconds(alarm->offset); g_autofree gchar *value = i_cal_duration_as_ical_string(duration); g_object_unref(duration);
      line = g_strdup_printf("TRIGGER;RELATED=%s:%s", alarm->anchor == CWC_ALARM_END ? "END" : "START", value);
    }
    g_autoptr(ICalProperty) property = i_cal_property_new_from_string(line), old = i_cal_component_get_first_property(component, I_CAL_TRIGGER_PROPERTY);
    preserve_parameters(property, old); cwc_component_remove_properties(component, I_CAL_TRIGGER_PROPERTY); i_cal_component_add_property(component, property);
  }
  if (!original || original->repeat != alarm->repeat || (alarm->repeat && original->interval != alarm->interval)) {
    cwc_component_remove_properties(component, I_CAL_REPEAT_PROPERTY); cwc_component_remove_properties(component, I_CAL_DURATION_PROPERTY);
    if (alarm->repeat) {
      g_autoptr(ICalProperty) count = i_cal_property_new_repeat(alarm->repeat); i_cal_component_add_property(component, count);
      ICalDuration *duration = cwc_ical_duration_new_seconds(alarm->interval); g_autoptr(ICalProperty) property = i_cal_property_new_duration(duration); g_object_unref(duration); i_cal_component_add_property(component, property);
    }
  }
  if (!original || g_strcmp0(original->description, alarm->description)) {
    g_autoptr(ICalProperty) old = i_cal_component_get_first_property(component, I_CAL_DESCRIPTION_PROPERTY);
    g_autoptr(ICalProperty) property = old ? cwc_property_clone(old) : i_cal_property_new_description(alarm->description);
    i_cal_property_set_description(property, alarm->description); cwc_component_remove_properties(component, I_CAL_DESCRIPTION_PROPERTY); i_cal_component_add_property(component, property);
  }
  return g_steal_pointer(&component);
}
